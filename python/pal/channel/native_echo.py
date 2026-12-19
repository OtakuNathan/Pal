"""One-way, per-mount tool presentations, independent of reply credits."""

from __future__ import annotations

import asyncio
from collections import deque
from collections.abc import Callable
import logging
import socket
from typing import Any, Protocol, runtime_checkable

import msgpack

from pal.shared.agent_io import ResponseHandle

logger = logging.getLogger(__name__)


@runtime_checkable
class EchoTarget(Protocol):
    async def render_tool_echo(self, handle: ResponseHandle, frame: dict[str, Any]) -> None: ...


@runtime_checkable
class ActivityTarget(EchoTarget, Protocol):
    supports_tool_activity: bool


class EchoMailbox:
    """Only the provider loop reads, resolves and renders these detached frames.

    The native writer borrows the sending fd from open through close. It
    doesn't own a Python object and never waits for this task or for the GIL.
    """

    FIELDS = frozenset(("type", "round", "tool_name", "ok", "elapsed_ms", "tag", "payload", "route_token"))
    MAX_FRAME = 32768
    CAPACITY = 32

    def __init__(self, resolve: Callable[[int], ResponseHandle | None], target: EchoTarget) -> None:
        self._resolve = resolve
        self._target = target
        self.activity = isinstance(target, ActivityTarget) and target.supports_tool_activity is True
        self._loop = asyncio.get_running_loop()
        self._pending: deque[tuple[int, ResponseHandle, dict[str, Any]]] = deque()
        self._task: asyncio.Task[None] | None = None
        self._reader, self._writer = socket.socketpair(type=socket.SOCK_DGRAM)
        try:
            self._writer.setblocking(False)
            self._reader.setblocking(False)
            self._writer.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, self.MAX_FRAME * 2)
            self._loop.add_reader(self._reader, self.drain)
        except BaseException:
            self._reader.close()
            self._writer.close()
            raise

    @property
    def pending(self) -> bool:
        return bool(self._pending)

    def fileno(self) -> int:
        return self._writer.fileno()

    def drain(self) -> None:
        # Also called before consuming the next content batch. A render may
        # finish after that content. No presentation holds a terminal ACK.
        for _ in range(self.CAPACITY):
            try:
                packet = self._reader.recv(self.MAX_FRAME + 1)
            except BlockingIOError:
                break
            except OSError as error:
                logger.error("Echo mailbox read failed (%s)", type(error).__name__)
                self._loop.remove_reader(self._reader)
                break
            try:
                if len(packet) > self.MAX_FRAME:
                    raise ValueError("oversized")
                frame = msgpack.unpackb(packet, raw=False)
                if not isinstance(frame, dict):
                    raise ValueError("invalid frame")
                fields = self.FIELDS
                started = False
                if "activity" in frame:
                    info = frame["activity"]
                    if (not self.activity or not isinstance(info, dict)
                            or info.get("phase") not in ("started", "finished")
                            or type(info.get("id")) is not int or info["id"] < 1):
                        raise ValueError("invalid tool activity")
                    started = info["phase"] == "started"
                    if started and (type(info.get("arguments")) is not str
                                    or type(info.get("arguments_truncated")) is not bool):
                        raise ValueError("invalid activity preview")
                    fields = fields | {"activity"}
                if (frame.keys() != fields or frame["type"] != "tool_echo"
                        or type(frame["route_token"]) is not int or frame["route_token"] < 1
                        or type(frame["round"]) is not int or frame["round"] < 1
                        or type(frame["tool_name"]) is not str or not 1 <= len(frame["tool_name"]) <= 256
                        or (frame["ok"] is not None if started else type(frame["ok"]) is not bool)
                        or type(frame["elapsed_ms"]) is not int or frame["elapsed_ms"] < 0
                        or type(frame["tag"]) is not str or not isinstance(frame["payload"], dict)):
                    raise ValueError("invalid frame")
            except (ValueError, TypeError, msgpack.UnpackException):
                logger.warning("Invalid tool echo frame")
                continue
            token = frame.pop("route_token")
            try:
                handle = self._resolve(token)
            except Exception as error:
                logger.warning("Tool echo route capture failed (%s)", type(error).__name__)
                continue
            if handle is None:
                logger.warning("Expired tool echo route")
                continue
            if len(self._pending) >= self.CAPACITY:
                # Prefer the latest state of this presentation under pressure.
                # Never evict another turn or allow a stale update after a clear.
                for index, (queued, _, earlier) in enumerate(self._pending):
                    if (queued == token and earlier.get("activity", {}).get("id") == frame.get("activity", {}).get("id")
                            and earlier["tag"] == frame["tag"]
                            and (frame["tag"] or earlier["tool_name"] == frame["tool_name"])):
                        del self._pending[index]
                        logger.warning("Replaced an older tool echo in a full mailbox")
                        break
                else:
                    logger.warning("Tool echo queue full")
                    continue
            self._pending.append((token, handle, frame))
        if self._pending and self._task is None:
            self._task = self._loop.create_task(self._render(), name="pal-channel-echo")

    async def _render(self) -> None:
        try:
            while self._pending:
                _, handle, frame = self._pending.popleft()
                try:
                    async with asyncio.timeout(15):
                        await self._target.render_tool_echo(handle, frame)
                except Exception as error:
                    logger.warning("Tool echo render failed (%s)", type(error).__name__)
        finally:
            self._task = None

    async def stop(self) -> None:
        self._loop.remove_reader(self._reader)
        self._pending.clear()
        task = self._task
        if task is not None:
            task.cancel()
            try:
                await task
            except asyncio.CancelledError:
                pass

    def close(self) -> None:
        # Only after the native slot retired and the provider loop joined.
        self._writer.close()
        self._reader.close()
