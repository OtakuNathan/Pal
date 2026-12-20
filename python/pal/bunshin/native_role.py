"""Drive one Bunshin role as a `pal-native` child process.

The role is the ordinary common resident: the same C++ Turn, Tool and Memory
owners as the Pal resident, started on a private runtime root and reached over
its configured channel socket. This module is the Manager side of that
channel. It submits the invocation as the first user message, hands the
resident's frames back, and turns them into the worker events the Manager
already consumes, so no second role event protocol exists. A cancel is the
interrupt a person types on that channel: the resident stops its turn at its
own safe boundary and stays up. This module holds no turn, tool or model
logic and imports no native extension.
"""
from __future__ import annotations

import asyncio
from collections.abc import AsyncIterator, Callable, Iterator, Mapping
from dataclasses import dataclass
import json
import os
from pathlib import Path
import select
import signal
import socket
import subprocess
import threading
import time
from typing import Any, cast

from pal.foundation.persistence import utc_now
from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync


# A tool round closes its visible text but keeps the same turn and connection.
TERMINAL_FRAMES = frozenset({"llm_done", "done", "error"})
# The control messages today's worker answers; only cancel has a path here.
CANCEL_MESSAGES = frozenset({"cancel", "cancel_requested"})
# What a person types to stop the turn, and the resident's two answers to it.
INTERRUPT_TEXT = "/interrupt"
INTERRUPT_ADMITTED = "Interrupt requested"
INTERRUPT_IDLE = "No active turn"
# What a person types to leave the dialogue: the resident's own clean close.
QUIT_TEXT = "/quit"
# How the resident closes a turn stopped that way: the abort, then the end.
INTERRUPTED = "interrupted"


@dataclass(frozen=True)
class RoleIdentity:
    """The binding a role's events carry, as the worker reporter writes them."""

    bunshin_id: str
    run_id: str
    invocation_id: str
    workflow_id: str = ""
    bunshin_profile: str = ""


def _event(identity: RoleIdentity, event_kind: str, payload: dict[str, Any]) -> dict[str, Any]:
    return {
        "type": "event", "event_kind": event_kind, "bunshin_id": identity.bunshin_id, "run_id": identity.run_id,
        "invocation_id": identity.invocation_id, "workflow_id": identity.workflow_id, "bunshin_profile": identity.bunshin_profile,
        "payload": payload, "created_at": utc_now(),
    }


def _interrupted_payload(cancel: Mapping[str, object] | None) -> dict[str, Any]:
    """The terminal of a stopped turn, in the worker's own cancel shape."""
    payload: dict[str, Any] = {
        "status": "killed", "summary": "the role resident's turn was interrupted", "reason": INTERRUPTED,
        "task_lessons": [], "system_lessons": [],
    }
    if cancel is None:
        return payload
    payload["summary"] = str(cancel.get("summary") or cancel.get("reason") or "bunshin cancellation requested")
    payload["reason"] = str(cancel.get("reason") or "cooperative_cancel_requested")
    payload["cooperative_cancel"] = True
    for key in ("workflow_id", "invocation_id", "unit_id", "repair_bill_ref"):
        value = str(cancel.get(key) or "").strip()
        if value:
            payload[key] = value
    return payload


def _tool_round_end(frame: Mapping[str, Any]) -> bool:
    return frame.get("type") == "llm_done" and frame.get("finish_reason") == "tool_calls"


def role_events(
    frames: list[dict[str, Any]], identity: RoleIdentity, *, cancel: Mapping[str, object] | None = None,
) -> list[dict[str, Any]]:
    """The worker events for the frames of one finished turn.

    A channel carries what a person would see: reply text and how the turn
    ended. Intermediate messages are progress only. The summary belongs to the
    final message. A stopped turn ends with the
    resident's interrupted closure and is reported as the worker's cooperative
    cancel; ``cancel`` is the payload of the control message the bridge
    delivered, when it delivered one. A frame after the terminal one, or of a
    kind or ending nothing knows, is refused rather than dropped.
    """
    events: list[dict[str, Any]] = []
    reply: list[str] = []
    closure = False
    for position, frame in enumerate(frames):
        if closure:
            closure = False
            continue
        kind = str(frame.get("type") or "")
        if events and events[-1]["event_kind"] == "terminal":
            raise ValueError(f"frame after the terminal one: {kind}")
        if kind == "tool_echo":
            # Presentation belongs to the channel. Never turn echo payloads
            # into role progress, task summaries or terminal evidence.
            continue
        if kind == "text_delta":
            text = str(frame.get("text") or "")
            reply.append(text)
            events.append(_event(identity, "progress", {"phase": "reply_text", "text": text}))
        elif kind == "llm_error" and position + 1 < len(frames) and _is_interrupted_closure(frames[position : position + 2]):
            events.append(_event(identity, "terminal", _interrupted_payload(cancel)))
            closure = True
        elif _tool_round_end(frame):
            reply.clear()
        elif kind in {"llm_done", "done"}:
            if frame.get("finish_reason", "stop") != "stop":
                raise ValueError(f"unknown role channel ending: {frame.get('finish_reason')!r}")
            text = "".join(reply)
            events.append(_event(identity, "terminal", {
                "status": "completed", "summary": text, "user_feedback": text, "task_lessons": [], "system_lessons": [],
            }))
        elif kind == "error":
            events.append(_event(identity, "terminal", {
                "status": "failed", "summary": str(frame.get("error_text") or "the role resident failed"),
                "error_kind": "resident_failure", "retry_directive": "reconcile_first", "task_lessons": [], "system_lessons": [],
            }))
        else:
            raise ValueError(f"unknown role channel frame: {kind}")
    return events


def _is_interrupted_closure(pair: list[dict[str, Any]]) -> bool:
    abort, end = pair
    return (
        str(abort.get("error_text") or "") == INTERRUPTED and str(end.get("type") or "") == "llm_done"
        and end.get("finish_reason") == INTERRUPTED
    )


@dataclass(frozen=True)
class NativeRoleCommand:
    """One launch line of the resident that runs a role."""

    argv: tuple[str, ...]
    socket_path: Path


def role_command(binary: Path, runtime_root: Path, *, python: Path, language_paths: tuple[Path, ...], socket_path: Path) -> NativeRoleCommand:
    """The launch line of the common resident, on a role's private root.

    The role root carries its own endpoint configuration, its channel
    endpoint bound to ``socket_path`` and, when it has Python tool providers,
    ``config/native_tool_providers.json``.
    """
    argv = [str(binary), "dialogue-configured-socket", "--runtime-root", str(runtime_root), "--installed-language-python", str(python)]
    for path in language_paths:
        argv.extend(("--installed-language-path", str(path)))
    if binary.parent.name != "bin" and (binary.parent / "_pal_sidecar.so").is_file():
        argv.extend(("--installed-language-path", str(binary.parent)))
    argv.append("--enable-tools")
    return NativeRoleCommand(argv=tuple(argv), socket_path=socket_path)


@dataclass(frozen=True)
class RoleChannel:
    """The Manager's side of a role's channel: one connection of its own per message.

    The socket is the one the resident bound in its root. Whoever started that
    resident, this is how it is talked to; a resident the Manager owns as a
    worker process is driven through here as much as one started by hand.
    """

    socket_path: Path

    def turn(self, text: str, *, request_id: str, timeout_seconds: float) -> list[dict[str, Any]]:
        """Send one message and return every frame up to the terminal one."""
        return list(self.frames(text, request_id=request_id, timeout_seconds=timeout_seconds))

    def frames(self, text: str, *, request_id: str, timeout_seconds: float) -> Iterator[dict[str, Any]]:
        """Send one message and yield its frames as they come, the terminal one last."""
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
            connection.settimeout(timeout_seconds)
            connection.connect(str(self.socket_path))
            with connection.makefile("rb") as stream:
                connection.sendall(pack_sidecar_message({
                    "type": "user_message", "request_id": request_id, "text": text, "attachments": [],
                }))
                while True:
                    frame = read_sidecar_message_sync(stream)
                    yield frame
                    if frame.get("type") in TERMINAL_FRAMES and not _tool_round_end(frame):
                        return

    def interrupt(
        self, *, inflight: Callable[[], bool], timeout_seconds: float = 30.0,
        send: Callable[..., list[dict[str, Any]]] | None = None,
    ) -> bool:
        """Deliver the interrupt a person types, from a connection of its own.

        The resident admits it, stops the turn at its safe boundary once the
        provider's terminal has joined, and stays up. True when it was
        admitted; False when there was no turn to stop: no resident to ask,
        or none that this caller is still reading. ``send`` is the message
        route to take, for a bridge that keeps count of its own messages.
        """
        deliver = self.turn if send is None else send
        deadline = time.monotonic() + timeout_seconds
        while True:
            try:
                frames = deliver(INTERRUPT_TEXT, request_id=f"interrupt-{time.monotonic_ns()}", timeout_seconds=timeout_seconds)
            except (OSError, EOFError):
                # No resident to ask: nothing is listening, or it left mid-answer.
                return False
            refused = [str(frame.get("error_text") or "") for frame in frames if frame.get("type") == "error"]
            if refused:
                raise RuntimeError(f"the role resident refused the interrupt: {refused[0]}")
            reply = "".join(str(frame.get("text") or "") for frame in frames if frame.get("type") == "text_delta")
            if INTERRUPT_ADMITTED in reply:
                return True
            if INTERRUPT_IDLE not in reply:
                raise RuntimeError(f"the role resident answered the interrupt with {reply.strip()!r}")
            # A turn this caller is still reading can be a step from the resident's
            # lane. An idle answer is final only once that turn has landed.
            if not inflight() or time.monotonic() >= deadline:
                return False
            time.sleep(0.1)


class NativeRoleProcess:
    """One running role: start, submit one invocation, read frames, stop."""

    def __init__(self, command: NativeRoleCommand, *, environment: dict[str, str] | None = None) -> None:
        self._command = command
        self._environment = environment
        self._process: subprocess.Popen[str] | None = None
        self._channel = RoleChannel(command.socket_path)
        # The turns this bridge is still reading, and the ordinal of a control's own route.
        self._lock = threading.Lock()
        self._inflight: set[str] = set()
        self._controls = 0

    def start(self, *, timeout_seconds: float = 30.0) -> dict[str, Any]:
        """Start the resident and return its ready event."""
        process = subprocess.Popen(
            self._command.argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            env=self._environment if self._environment is not None else os.environ.copy(),
        )
        self._process = process
        assert process.stdout is not None
        deadline = time.monotonic() + timeout_seconds
        while True:
            remaining = deadline - time.monotonic()
            ready, _, _ = select.select([process.stdout], [], [], max(0.0, remaining))
            if not ready:
                self._abort("the role resident did not report ready")
            line = process.stdout.readline()
            if not line:
                self._abort(f"the role resident exited before ready (rc={process.poll()})")
            event = cast(dict[str, Any], json.loads(line))
            if event.get("event") == "ready":
                return event
            if event.get("event") == "error":
                self._abort(f"the role resident refused to start: {event}")

    def submit(self, text: str, *, request_id: str, timeout_seconds: float = 120.0) -> list[dict[str, Any]]:
        """Submit one invocation and return every frame up to the terminal one.

        One turn at a time: a cancel stops the turn in flight, so a second
        turn queued behind it would be a turn that cancel was not for.
        """
        with self._lock:
            if self._inflight:
                raise RuntimeError(f"the role resident already has a turn in flight: {sorted(self._inflight)[0]}")
            self._inflight.add(request_id)
        try:
            return self._turn(text, request_id=request_id, timeout_seconds=timeout_seconds)
        finally:
            with self._lock:
                self._inflight.discard(request_id)

    def _turn(self, text: str, *, request_id: str, timeout_seconds: float) -> list[dict[str, Any]]:
        """Send one message on a connection of its own and read it to the terminal frame."""
        return self._channel.turn(text, request_id=request_id, timeout_seconds=timeout_seconds)

    def control(self, message: Mapping[str, object], *, timeout_seconds: float = 30.0) -> bool:
        """Deliver one control message the way the worker owner does.

        Cancel is the interrupt a person types on the same channel: the resident
        admits it, stops its turn at its safe boundary once the provider's
        terminal has joined, and stays up for the next turn. True when it was
        admitted, False when there was no turn to stop or no resident to ask.
        Nothing else has a path yet and is refused by name.
        """
        kind = str(message.get("type") or "")
        if kind not in CANCEL_MESSAGES:
            raise RuntimeError(f"the role resident has no path for control {kind!r}")
        process = self._process
        if process is None or process.poll() is not None:
            return False

        def reading() -> bool:
            process = self._process
            with self._lock:
                return bool(self._inflight) and process is not None and process.poll() is None

        return self._channel.interrupt(inflight=reading, timeout_seconds=timeout_seconds, send=self._turn)

    def close(self, *, timeout_seconds: float = 30.0) -> tuple[int, str]:
        """Stop the resident the way a person leaves a dialogue, and return its exit status with stderr.

        ``/quit`` on the channel is the resident's own clean close, and the
        one that reaches it under a sandbox owning its process: a signal to
        the sandbox need not come out the other side. A resident still up
        after it, or beyond its channel, gets the operator's SIGINT.
        """
        process = self._process
        if process is None:
            return 0, ""
        self._process = None
        if process.poll() is None:
            try:
                with self._lock:
                    self._controls += 1
                    request_id = f"quit-{self._controls}"
                self._turn(QUIT_TEXT, request_id=request_id, timeout_seconds=timeout_seconds)
            except (OSError, EOFError, ValueError):
                # No channel to leave by: the signal below is what remains.
                pass
        try:
            _stdout, stderr = process.communicate(timeout=timeout_seconds)
        except subprocess.TimeoutExpired:
            process.send_signal(signal.SIGINT)
            try:
                _stdout, stderr = process.communicate(timeout=timeout_seconds)
            except subprocess.TimeoutExpired:
                process.kill()
                _stdout, stderr = process.communicate()
                raise RuntimeError("the role resident did not stop on /quit or SIGINT") from None
        return process.returncode, stderr

    def _abort(self, message: str) -> None:
        process = self._process
        self._process = None
        detail = ""
        if process is not None:
            if process.poll() is None:
                process.kill()
            _stdout, stderr = process.communicate()
            detail = stderr.strip()
        raise RuntimeError(f"{message}{': ' + detail if detail else ''}")



_TURN_OVER = object()


async def stream_role_events(
    channel: RoleChannel, text: str, *, request_id: str, identity: RoleIdentity, timeout_seconds: float = 7200.0,
    complete: Callable[[list[dict[str, Any]]], list[dict[str, Any]]] | None = None,
) -> AsyncIterator[dict[str, Any]]:
    """The worker events of one turn as its frames arrive, for a resident started elsewhere.

    The channel is read on a thread: a frame waits on the resident, not on this
    event loop. Reply text goes out as it comes; the turn's ending is
    `role_events` over the whole turn, the one mapping there is, through
    ``complete`` when the ending needs what only its caller knows. A consumer
    that stops early leaves its reader on the connection until the resident
    closes it: a turn is stopped with the interrupt, never by walking away.
    """
    loop = asyncio.get_running_loop()
    frames: list[dict[str, Any]] = []
    shown = 0
    source = channel.frames(text, request_id=request_id, timeout_seconds=timeout_seconds)
    while True:
        arrived = await loop.run_in_executor(None, next, source, _TURN_OVER)
        if arrived is _TURN_OVER:
            break
        frame = cast(dict[str, Any], arrived)
        frames.append(frame)
        if str(frame.get("type") or "") == "text_delta":
            for event in role_events([frame], identity):
                shown += 1
                yield event
    events = role_events(frames, identity) if complete is None else complete(frames)
    # What was not shown as it came is the ending, in the mapping's own order; nothing shown twice.
    if sum(event["event_kind"] == "progress" for event in events) != shown:
        raise ValueError("the turn's reply was not shown as it came")
    for event in events:
        if event["event_kind"] != "progress":
            yield event


class NativeRoleDriver:
    """Drives one attempt of a resident the Manager owns elsewhere.

    Submits the invocation, hands the turn's events out as they arrive, takes
    the Manager's cancel to the channel as the interrupt a person types, and
    leaves the dialogue by its own `/quit`. It holds no turn, tool or model
    logic: the events are `role_events`, the cancel is the channel's.
    """

    def __init__(self, channel: RoleChannel, identity: RoleIdentity) -> None:
        self._channel = channel
        self._identity = identity
        # The turn this driver is still reading, and the cancel it delivered during it.
        self._reading: set[str] = set()
        self._cancel: Mapping[str, object] | None = None

    async def events(self, text: str, *, request_id: str, timeout_seconds: float = 7200.0) -> AsyncIterator[dict[str, Any]]:
        """The worker events of one turn. One turn at a time: a cancel stops the turn in flight."""
        if self._reading:
            raise RuntimeError(f"the role resident already has a turn in flight: {sorted(self._reading)[0]}")
        self._reading.add(request_id)
        self._cancel = None
        try:
            async for event in stream_role_events(
                self._channel, text, request_id=request_id, identity=self._identity, timeout_seconds=timeout_seconds,
                complete=lambda frames: role_events(frames, self._identity, cancel=self._cancel),
            ):
                yield event
        finally:
            self._reading.discard(request_id)

    async def cancel(self, message: Mapping[str, object]) -> bool:
        """The route of the Manager's control messages: cancel, and nothing else yet."""
        kind = str(message.get("type") or "")
        if kind not in CANCEL_MESSAGES:
            raise RuntimeError(f"the role resident has no path for control {kind!r}")
        # Named before it is asked for: the turn it stops can close before the interrupt's own answer is read here.
        previous, self._cancel = self._cancel, message
        loop = asyncio.get_running_loop()
        admitted = await loop.run_in_executor(None, lambda: self._channel.interrupt(inflight=lambda: bool(self._reading)))
        if not admitted:
            self._cancel = previous
        return admitted

    async def close(self, *, timeout_seconds: float = 30.0) -> str:
        """Report a missing or refused close so the process owner can reap the role."""
        request_id = f"quit-{time.monotonic_ns()}"
        try:
            async with asyncio.timeout(timeout_seconds):
                frames = await asyncio.get_running_loop().run_in_executor(
                    None, lambda: self._channel.turn(QUIT_TEXT, request_id=request_id, timeout_seconds=timeout_seconds),
                )
        except (OSError, EOFError, ValueError) as exc:
            return f"role /quit receipt unavailable ({type(exc).__name__})"
        if not frames or frames[-1].get("request_id") != request_id or frames[-1].get("type") != "done":
            return "role /quit was not acknowledged"
        if frames[-1].get("finish_reason") != "stop":
            return "role /quit returned an unexpected ending"
        return ""
