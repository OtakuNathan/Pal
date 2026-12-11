"""Drive one Bunshin role as a `pal-native` child process.

The role is the ordinary common resident: the same C++ Turn, Tool and Memory
owners as the Pal resident, started on a private runtime root and reached over
its configured channel socket. This module is the Manager side of that
channel. It submits the invocation as the first user message, hands the
resident's frames back, and turns them into the worker events the Manager
already consumes, so no second role event protocol exists. It holds no turn,
tool or model logic and imports no native extension.
"""
from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
import json
import os
from pathlib import Path
import select
import signal
import socket
import subprocess
import time
from typing import Any, cast

from pal.foundation.persistence import utc_now
from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync


# A turn is over when the resident says so; anything else is a frame to pass on.
TERMINAL_FRAMES = frozenset({"llm_done", "done", "error"})
# The control messages today's worker answers; only cancel has a path here.
CANCEL_MESSAGES = frozenset({"cancel", "cancel_requested"})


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


def role_events(frames: list[dict[str, Any]], identity: RoleIdentity) -> list[dict[str, Any]]:
    """The worker events for the frames of one finished turn.

    A channel carries what a person would see: reply text and how the turn
    ended. Tool rounds are the resident's own and are not on the channel, so a
    native role reports no per-round telemetry. A frame after the terminal one,
    or of a kind nothing knows, is refused rather than dropped.
    """
    events: list[dict[str, Any]] = []
    reply: list[str] = []
    for frame in frames:
        kind = str(frame.get("type") or "")
        if events and events[-1]["event_kind"] == "terminal":
            raise ValueError(f"frame after the terminal one: {kind}")
        if kind == "text_delta":
            text = str(frame.get("text") or "")
            reply.append(text)
            events.append(_event(identity, "progress", {"phase": "reply_text", "text": text}))
        elif kind in {"llm_done", "done"}:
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
    argv.append("--enable-tools")
    return NativeRoleCommand(argv=tuple(argv), socket_path=socket_path)


class NativeRoleProcess:
    """One running role: start, submit one invocation, read frames, stop."""

    def __init__(self, command: NativeRoleCommand, *, environment: dict[str, str] | None = None) -> None:
        self._command = command
        self._environment = environment
        self._process: subprocess.Popen[str] | None = None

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
        """Submit one invocation and return every frame up to the terminal one."""
        frames: list[dict[str, Any]] = []
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
            connection.settimeout(timeout_seconds)
            connection.connect(str(self._command.socket_path))
            with connection.makefile("rb") as stream:
                connection.sendall(pack_sidecar_message({
                    "type": "user_message", "request_id": request_id, "text": text, "attachments": [],
                }))
                while True:
                    frame = read_sidecar_message_sync(stream)
                    frames.append(frame)
                    if frame.get("type") in TERMINAL_FRAMES:
                        return frames

    def control(self, message: Mapping[str, object]) -> bool:
        """Deliver one control message the way the worker owner does.

        Cancel stops the resident through its own stop path, the one an
        operator's SIGINT takes. Nothing else has a path yet and is refused.
        """
        if str(message.get("type") or "") not in CANCEL_MESSAGES:
            raise RuntimeError(f"the role resident has no path for control {message.get('type')!r}")
        process = self._process
        if process is None or process.poll() is not None:
            return False
        process.send_signal(signal.SIGINT)
        return True

    def close(self, *, timeout_seconds: float = 30.0) -> tuple[int, str]:
        """Stop the resident the way an operator does and return its exit status with stderr."""
        process = self._process
        if process is None:
            return 0, ""
        self._process = None
        if process.poll() is None:
            process.send_signal(signal.SIGINT)
        try:
            _stdout, stderr = process.communicate(timeout=timeout_seconds)
        except subprocess.TimeoutExpired:
            process.kill()
            _stdout, stderr = process.communicate()
            raise RuntimeError("the role resident did not stop on SIGINT") from None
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

