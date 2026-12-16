"""Process-isolated runner for a single community observation plugin.

Runs in its own Python interpreter connected to the resident over an anonymous
AF_UNIX socketpair passed via ``--fd``. Community plugin modules are imported
and executed strictly inside this child process so plugin exceptions, blocking
I/O, memory leaks, or crashes can never propagate into ``pal-native``.
"""
from __future__ import annotations

import argparse
import asyncio
import ctypes
import inspect
import json
import logging
import os
from pathlib import Path
import signal
import socket
import sys
import tomllib
from typing import Any

from pal.core.core_events import CoreEventBus, RUNTIME_SNAPSHOT
from pal.core.module_registry import ModuleHandle
from pal.foundation.diagnostics import exception_reason
from pal.plugins.contracts import PluginBuildContext
from pal.plugins.lifecycle import Cleanup, EventSubscriptions
from pal.plugins.native_imports import observer_imports

_log = logging.getLogger(__name__)
_PR_SET_PDEATHSIG = 1


def _arm_parent_death_signal() -> None:
    """Ask Linux to SIGTERM this worker if its parent process dies abruptly."""
    if sys.platform != "linux":
        return
    try:
        libc = ctypes.CDLL("libc.so.6")
        libc.prctl(_PR_SET_PDEATHSIG, signal.SIGTERM)
    except Exception:
        return


class _WorkerScope(EventSubscriptions):
    """In-worker implementation of the raii.v1 observer scope contract."""

    def __init__(self, root: Path, plugin_id: str, entrypoint: str, version: str,
                 dependencies: tuple[str, ...], emotion_port: bool) -> None:
        self.runtime_root = root
        self.plugin_id = plugin_id
        self.entrypoint = entrypoint
        self.version = version
        self.dependencies = dependencies
        self.emotion_port = emotion_port
        self.context = self.core_context = self
        self.core_event_bus = self.turn_event_bus = CoreEventBus()
        self.port_registry: dict[str, Any] = {}
        self.handle: ModuleHandle | None = None
        self._cleanups: list[Cleanup] = []
        self._core_subscriptions: list[Any] = []
        self._ready = False
        self._instance: Any = None
        self.receivers: Any = None

    @property
    def published(self) -> bool:
        return self._ready

    def register_module(self, handle: ModuleHandle) -> None:
        if self.handle is not None and self.handle is not handle:
            raise ValueError("observer already registered")
        self.handle = handle

    def register(self, scope: Any, *, name: str, emotions: Any, receivers: Any) -> None:
        if scope is not self or name != self.plugin_id or self.receivers is not None or not callable(receivers):
            raise ValueError("invalid observer renderer")
        self.receivers = receivers

    def defer(self, cleanup: Cleanup) -> Cleanup:
        if not callable(cleanup):
            raise TypeError("observer cleanup must be callable")
        self._cleanups.append(cleanup)
        return cleanup

    def has_cleanup(self) -> bool:
        if self._cleanups or self._core_subscriptions:
            return True
        if isinstance(self.handle, ModuleHandle):
            return bool(self.handle.shutdown_async or self.handle.shutdown_sync)
        return False

    def prepare(self) -> None:
        if "PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN" in os.environ:
            raise ValueError("observer requires the resident host")
        directory = self.runtime_root / "plugins" / "community" / self.plugin_id
        manifest = directory / "plugin.toml"
        if (directory.resolve(strict=True) != directory or manifest.is_symlink()
                or any(path.is_symlink() for path in directory.glob("*.py"))):
            raise ValueError("invalid observer directory")
        with manifest.open("rb") as stream:
            record = tomllib.load(stream)
        ports = record.get("requires_ports", [])
        if (record.get("plugin_id") != self.plugin_id or record.get("module_id") != self.plugin_id
                or record.get("entrypoint") != self.entrypoint or record.get("version") != self.version
                or record.get("lifecycle_protocol") != "raii.v1"
                or record.get("requires_plugins", []) != list(self.dependencies)
                or ports not in ([], ["emotion:emotion"]) or (ports and "emotion" not in self.dependencies)
                or bool(ports) != self.emotion_port):
            raise ValueError("observer declaration mismatch")
        if ports:
            self.port_registry["emotion:emotion"] = self
        with observer_imports(directory, self.entrypoint) as module:
            self._instance = module.build_plugin(context=PluginBuildContext(self.runtime_root, plugin_dir=directory))
            if self._instance.plugin_id != self.plugin_id or self._instance.version != self.version:
                raise ValueError("observer identity mismatch")
            result = self._instance.start(self)
            if inspect.iscoroutine(result):
                result.close()
                raise TypeError("observer start must complete registration synchronously")
            if result is not None:
                self.register_module(result)
            if self.handle is not None and (not isinstance(self.handle, ModuleHandle)
                                            or self.handle.module_id != self.plugin_id or not self.handle.detachable):
                raise ValueError("invalid observer module")
            if self.receivers is not None and not ports:
                raise ValueError("undeclared renderer")

    def receive(self, topic: str, event: dict[str, Any], state: dict[str, Any] | None) -> None:
        if topic == RUNTIME_SNAPSHOT:
            self.core_event_bus.restore_snapshot(event)
        elif state is not None:
            self.core_event_bus.restore_snapshot(state)
        if not self._ready:
            if topic == RUNTIME_SNAPSHOT:
                self.core_event_bus.emit(topic, event)
            self._ready = True
            self.publish_core_subscriptions()
            if topic == RUNTIME_SNAPSHOT:
                return
        if topic == RUNTIME_SNAPSHOT:
            for mailbox in self._core_subscriptions:
                mailbox.resync()
        self.core_event_bus.emit(topic, event)

    async def close(self) -> tuple[bool, str]:
        self._ready = False
        for mailbox in self._core_subscriptions:
            mailbox.close()
        failures = []
        shutdown = None
        if isinstance(self.handle, ModuleHandle):
            shutdown = self.handle.shutdown_async or self.handle.shutdown_sync
        for cleanup in [*reversed(self._cleanups), *([shutdown] if shutdown else [])]:
            try:
                value = cleanup()
                if inspect.isawaitable(value):
                    await value
            except (Exception, asyncio.CancelledError) as error:
                failures.append(cleanup)
                _log.error("Observer %s cleanup failed (%s)", self.plugin_id, type(error).__name__)
        self._cleanups = list(reversed(failures))
        self.handle = None
        self._instance = None
        if failures:
            return False, "observer cleanup incomplete"
        return True, ""


def _write_frame(writer: asyncio.StreamWriter, payload: dict[str, Any]) -> None:
    line = (json.dumps(payload, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
    writer.write(line)


async def _run_worker(args: argparse.Namespace) -> int:
    _arm_parent_death_signal()
    sock = socket.fromfd(args.fd, socket.AF_UNIX, socket.SOCK_STREAM)
    os.close(args.fd)
    sock.setblocking(False)
    reader, writer = await asyncio.open_unix_connection(sock=sock, limit=4 * 1024 * 1024)

    scope = _WorkerScope(
        Path(args.runtime_root),
        args.plugin_id,
        args.entrypoint,
        args.version,
        tuple(json.loads(args.dependencies)),
        bool(args.emotion_port),
    )
    published = False
    cached_receivers: dict[str, Any] = {}
    closed = False

    try:
        try:
            scope.prepare()
        except Exception as error:
            has_cleanup = scope.has_cleanup()
            _write_frame(writer, {
                "op": "prepared",
                "ok": False,
                "error": exception_reason(error),
                "error_type": type(error).__name__,
                "has_cleanup": has_cleanup,
                "pid": os.getpid(),
            })
            await writer.drain()
            if not has_cleanup:
                return 0
            # Stay alive until parent requests rollback cleanup (or closes fd).
        else:
            _write_frame(writer, {
                "op": "prepared",
                "ok": True,
                "has_renderer": scope.receivers is not None,
                "pid": os.getpid(),
            })
            await writer.drain()

        while True:
            raw = await reader.readline()
            if not raw:
                break
            try:
                frame = json.loads(raw.decode("utf-8"))
            except Exception as error:
                _log.error("Observer %s received malformed frame (%s)", args.plugin_id, type(error).__name__)
                continue
            op = frame.get("op")
            if op == "publish":
                published = True
            elif op == "event":
                if not published:
                    continue
                topic = frame.get("topic")
                event = frame.get("event")
                state = frame.get("state")
                if isinstance(topic, str) and isinstance(event, dict):
                    try:
                        scope.receive(topic, event, state if isinstance(state, dict) else None)
                    except Exception as error:
                        _log.error("Observer %s event delivery failed (%s)", args.plugin_id, type(error).__name__)
            elif op == "emotion_list":
                req_id = frame.get("id")
                try:
                    if not published or scope.receivers is None:
                        rows = []
                        cached_receivers = {}
                    else:
                        items = await asyncio.to_thread(scope.receivers)
                        cached_receivers = {}
                        rows = []
                        for item in items:
                            name = str(item.name)
                            emotions = sorted(str(value) for value in item.emotions)
                            cached_receivers[name] = item
                            rows.append({"name": name, "emotions": emotions})
                    _write_frame(writer, {"op": "reply", "id": req_id, "ok": True, "receivers": rows})
                except Exception as error:
                    _write_frame(writer, {"op": "reply", "id": req_id, "ok": False, "error": exception_reason(error)})
                await writer.drain()
            elif op == "emotion_send":
                req_id = frame.get("id")
                receiver_name = str(frame.get("receiver") or "")
                emotion = str(frame.get("emotion") or "")
                try:
                    receiver = cached_receivers.get(receiver_name)
                    if receiver is None and scope.receivers is not None:
                        for item in await asyncio.to_thread(scope.receivers):
                            if str(item.name) == receiver_name:
                                receiver = item
                                break
                    if receiver is None:
                        raise RuntimeError(f"emotion receiver unavailable: {receiver_name}")
                    await asyncio.to_thread(receiver.send, emotion)
                    _write_frame(writer, {"op": "reply", "id": req_id, "ok": True})
                except Exception as error:
                    _write_frame(writer, {"op": "reply", "id": req_id, "ok": False, "error": exception_reason(error)})
                await writer.drain()
            elif op == "close":
                req_id = frame.get("id")
                ok, err = await scope.close()
                closed = True
                _write_frame(writer, {"op": "reply", "id": req_id, "ok": ok, "error": err})
                await writer.drain()
                break
    finally:
        if not closed:
            try:
                await scope.close()
            except Exception as error:
                _log.error("Observer %s final cleanup failed (%s)", args.plugin_id, type(error).__name__)
        writer.close()
        try:
            await writer.wait_closed()
        except Exception:
            pass
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Isolated Pal community observer worker.")
    parser.add_argument("--fd", type=int, required=True)
    parser.add_argument("--runtime-root", required=True)
    parser.add_argument("--plugin-id", required=True)
    parser.add_argument("--entrypoint", required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--dependencies", required=True)
    parser.add_argument("--emotion-port", type=int, default=0)
    args = parser.parse_args(argv)
    signal.signal(signal.SIGINT, signal.SIG_IGN)
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    try:
        return asyncio.run(_run_worker(args))
    except KeyboardInterrupt:
        return 0
    except Exception as error:
        _log.error("Observer %s worker crashed (%s)", args.plugin_id, type(error).__name__)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
