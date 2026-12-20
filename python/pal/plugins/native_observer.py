"""Process-isolated community plugin proxies (observers and tool providers)."""
from __future__ import annotations

import asyncio
from collections import OrderedDict, deque
from collections.abc import Callable
from dataclasses import dataclass
from functools import partial
import json
import logging
import os
from pathlib import Path
import select
import selectors
import socket
import subprocess
import sys
import threading
import time
import tomllib
from typing import Any

from pal.core.core_events import RUNTIME_SNAPSHOT
from pal.foundation.sidecar import python_subprocess_env
from pal.shared.native_observations import Subscription, subscribe_core_events

_log = logging.getLogger(__name__)
_PREPARE_TIMEOUT_SECONDS = 20.0
_CLOSE_TIMEOUT_SECONDS = 10.0
_EMOTION_LIST_TIMEOUT_SECONDS = 3.0
_EMOTION_SEND_TIMEOUT_SECONDS = 5.0
_TOOL_INVOKE_TIMEOUT_SECONDS = 120.0
_DELIVERY_SETTLE_TIMEOUT_SECONDS = 10.0
_EVENT_QUEUE_LIMIT = 256


@dataclass(frozen=True)
class _RemoteEmotionReceiver:
    name: str
    emotions: frozenset[str]
    send: Callable[[str], None]


class _IsolatedWorkerTransport:
    """Shared anonymous-socketpair process transport for isolated community workers."""

    def __init__(self, label: str) -> None:
        self._label = label
        self.worker_pid: int | None = None
        self._process: subprocess.Popen[bytes] | None = None
        self._sock: socket.socket | None = None
        self._wake_r: socket.socket | None = None
        self._wake_w: socket.socket | None = None
        self._io_thread: threading.Thread | None = None
        self._lock = threading.Lock()
        self._control_queue: deque[bytes] = deque()
        self._event_queue: deque[bytes] = deque()
        # A tool worker runs one handler at a time. Keep the backlog here,
        # where expiry can still prove that an invocation was never sent.
        self._queued_tools: OrderedDict[int, tuple[int, bytes]] = OrderedDict()
        self._active_tool: int | None = None
        self._latest_snapshot_wire: bytes | None = None
        self._alive = False
        self._stopping = False
        self._next_req_id = 1
        self._pending_rpcs: dict[int, tuple[threading.Event, list[dict[str, Any]]]] = {}

    def _read_handshake(self, sock: socket.socket, timeout: float) -> dict[str, Any]:
        deadline = time.monotonic() + timeout
        buf = bytearray()
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"worker {self._label} start timed out")
            readable, _, _ = select.select([sock], [], [], remaining)
            if not readable:
                raise TimeoutError(f"worker {self._label} start timed out")
            chunk = sock.recv(65536)
            if not chunk:
                raise RuntimeError(f"worker {self._label} exited during start")
            buf.extend(chunk)
            newline = buf.find(b"\n")
            if newline >= 0:
                raw = bytes(buf[:newline])
                return json.loads(raw.decode("utf-8"))

    def _spawn_and_handshake(self, cmd_args: list[str]) -> dict[str, Any]:
        parent_sock, child_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            cmd = [
                sys.executable,
                "-m",
                "pal.plugins.native_observer_worker",
                "--fd",
                str(child_sock.fileno()),
                *cmd_args,
            ]
            proc = subprocess.Popen(
                cmd,
                stdin=subprocess.DEVNULL,
                pass_fds=(child_sock.fileno(),),
                close_fds=True,
                start_new_session=True,
                env=python_subprocess_env(),
            )
        except BaseException:
            parent_sock.close()
            child_sock.close()
            raise
        child_sock.close()
        self._process = proc
        self._sock = parent_sock
        self.worker_pid = proc.pid

        try:
            reply = self._read_handshake(parent_sock, _PREPARE_TIMEOUT_SECONDS)
        except BaseException:
            self._terminate_immediately()
            raise

        if not isinstance(reply, dict) or reply.get("op") != "prepared":
            self._terminate_immediately()
            raise RuntimeError(f"worker {self._label} sent invalid handshake")

        if isinstance(reply.get("pid"), int):
            self.worker_pid = reply["pid"]

        if not reply.get("ok"):
            if reply.get("has_cleanup"):
                self._start_io()
            else:
                self._terminate_immediately()
            raise RuntimeError(str(reply.get("error") or f"worker {self._label} start failed"))

        return reply

    def _start_io(self) -> None:
        if self._sock is None or self._io_thread is not None:
            return
        self._sock.setblocking(False)
        wake_r, wake_w = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        wake_r.setblocking(False)
        wake_w.setblocking(False)
        self._wake_r = wake_r
        self._wake_w = wake_w
        with self._lock:
            self._alive = True
            self._stopping = False
        thread = threading.Thread(
            target=self._io_loop,
            name=f"community-io-{self._label}",
            daemon=True,
        )
        self._io_thread = thread
        thread.start()

    def _wake(self) -> None:
        wake_w = self._wake_w
        if wake_w is None:
            return
        try:
            wake_w.send(b"\x01")
        except OSError:
            pass

    def _enqueue_control(self, payload: dict[str, Any]) -> bool:
        wire = (json.dumps(payload, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
        with self._lock:
            if not self._alive:
                return False
            self._control_queue.append(wire)
        self._wake()
        return True

    def _enqueue_event(self, topic: str, event: dict[str, Any], state: dict[str, Any] | None) -> None:
        wire = (json.dumps(
            {"op": "event", "topic": topic, "event": event, "state": state},
            ensure_ascii=False,
            separators=(",", ":"),
        ) + "\n").encode("utf-8")
        with self._lock:
            if not self._alive:
                return
            if topic == RUNTIME_SNAPSHOT:
                self._latest_snapshot_wire = wire
            if len(self._event_queue) >= _EVENT_QUEUE_LIMIT:
                self._event_queue.clear()
                if topic != RUNTIME_SNAPSHOT and self._latest_snapshot_wire is not None:
                    self._event_queue.append(self._latest_snapshot_wire)
            self._event_queue.append(wire)
        self._wake()

    def _pop_outbound(self) -> bytes | None:
        with self._lock:
            if self._control_queue:
                return self._control_queue.popleft()
            while self._active_tool is None and self._queued_tools:
                req_id, (deadline, wire) = self._queued_tools.popitem(last=False)
                if time.monotonic_ns() < deadline:
                    self._active_tool = req_id
                    return wire
                done, holder = self._pending_rpcs.pop(req_id)
                holder.append({"ok": False, "error": "Tool deadline expired before dispatch", "not_started": True})
                done.set()
            if self._event_queue:
                return self._event_queue.popleft()
            return None

    def _fail_all_rpcs(self, reason: str) -> None:
        with self._lock:
            self._alive = False
            for req_id, (done, holder) in self._pending_rpcs.items():
                holder.append({"ok": False, "error": reason, "not_started": req_id in self._queued_tools})
                done.set()
            self._pending_rpcs.clear()
            self._queued_tools.clear()
            self._active_tool = None
            self._control_queue.clear()
            self._event_queue.clear()

    def _io_loop(self) -> None:
        sock = self._sock
        wake_r = self._wake_r
        if sock is None or wake_r is None:
            return
        sel = selectors.DefaultSelector()
        inbuf = bytearray()
        outbuf = bytearray()
        try:
            sel.register(wake_r, selectors.EVENT_READ, "wake")
            sel.register(sock, selectors.EVENT_READ, "sock")
            current_events = selectors.EVENT_READ
            while True:
                if not outbuf:
                    nxt = self._pop_outbound()
                    if nxt is not None:
                        outbuf.extend(nxt)
                want_events = selectors.EVENT_READ | (selectors.EVENT_WRITE if outbuf else 0)
                if want_events != current_events:
                    sel.modify(sock, want_events, "sock")
                    current_events = want_events
                with self._lock:
                    if self._stopping and not outbuf and not self._control_queue and not self._event_queue:
                        break
                events = sel.select(timeout=0.5)
                for key, mask in events:
                    if key.data == "wake":
                        try:
                            wake_r.recv(4096)
                        except OSError:
                            pass
                        continue
                    if mask & selectors.EVENT_WRITE:
                        try:
                            sent = sock.send(outbuf)
                            if sent <= 0:
                                raise ConnectionResetError("worker socket closed")
                            del outbuf[:sent]
                        except BlockingIOError:
                            pass
                        except OSError:
                            self._fail_all_rpcs(f"worker {self._label} disconnected")
                            return
                    if mask & selectors.EVENT_READ:
                        try:
                            chunk = sock.recv(65536)
                        except BlockingIOError:
                            chunk = None
                        except OSError:
                            self._fail_all_rpcs(f"worker {self._label} disconnected")
                            return
                        if chunk == b"":
                            self._fail_all_rpcs(f"worker {self._label} exited")
                            return
                        if chunk:
                            inbuf.extend(chunk)
                            while True:
                                nl = inbuf.find(b"\n")
                                if nl < 0:
                                    break
                                raw = bytes(inbuf[:nl])
                                del inbuf[:nl + 1]
                                self._dispatch_inbound(raw)
        except Exception as error:
            _log.error("Worker %s I/O loop failed (%s)", self._label, type(error).__name__)
            self._fail_all_rpcs(f"worker {self._label} I/O failed")
        finally:
            try:
                sel.close()
            except Exception:
                pass
            self._fail_all_rpcs(f"worker {self._label} closed")
            self._close_sockets()
            self._reap_nonblocking()

    def _dispatch_inbound(self, raw: bytes) -> None:
        try:
            frame = json.loads(raw.decode("utf-8"))
        except Exception:
            return
        if not isinstance(frame, dict) or frame.get("op") != "reply":
            return
        req_id = frame.get("id")
        if type(req_id) is not int:
            return
        # Negative IDs are cleanup receipts for abandoned tool outcomes.
        if req_id < 0:
            if not frame.get("ok"):
                _log.error("Worker %s late delivery abort failed", self._label)
            return
        with self._lock:
            if req_id in self._queued_tools:
                return  # An unsent request cannot have a reply.
            active = req_id == self._active_tool
            if active:
                self._active_tool = None
            waiter = self._pending_rpcs.pop(req_id, None)
            if waiter is not None:
                done, holder = waiter
                holder.append(frame)
                done.set()
                return
        # The timeout won. No caller can take custody of this delivery.
        if active and isinstance(frame.get("outcome"), dict):
            token = frame["outcome"].get("delivery_token")
            if isinstance(token, str) and token:
                if not self._enqueue_control({"op": "delivery_settle", "id": -req_id,
                                              "token": token, "action": "abort"}):
                    _log.error("Worker %s late delivery abort unavailable", self._label)

    def _rpc(self, payload: dict[str, Any], *, timeout: float) -> dict[str, Any]:
        done = threading.Event()
        holder: list[dict[str, Any]] = []
        tool = payload["op"] == "tool_invoke"
        deadline = payload["deadline_ns"] if tool else time.monotonic_ns() + int(timeout * 1e9)
        with self._lock:
            if not self._alive or self._stopping:
                return {"ok": False, "error": f"worker {self._label} unavailable", "not_started": True}
            req_id = self._next_req_id
            self._next_req_id += 1
            wire = (json.dumps({**payload, "id": req_id}, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
            if tool and time.monotonic_ns() >= deadline:
                return {"ok": False, "error": "Tool deadline expired before dispatch", "not_started": True}
            self._pending_rpcs[req_id] = (done, holder)
            if tool:
                self._queued_tools[req_id] = (deadline, wire)
            else:
                self._control_queue.append(wire)
        self._wake()
        if not done.wait(timeout=max(0, deadline - time.monotonic_ns()) / 1e9):
            with self._lock:
                # Reply publication and timeout removal share this lock.
                if self._pending_rpcs.pop(req_id, None) is not None:
                    unsent = self._queued_tools.pop(req_id, None) is not None
                    return {"ok": False, "error": f"worker {self._label} RPC timed out", "not_started": unsent}
        return holder[0]

    def _close_sockets(self) -> None:
        sock, self._sock = self._sock, None
        wake_r, self._wake_r = self._wake_r, None
        wake_w, self._wake_w = self._wake_w, None
        for handle in (sock, wake_r, wake_w):
            if handle is not None:
                try:
                    handle.close()
                except OSError:
                    pass

    def _reap_nonblocking(self) -> None:
        proc = self._process
        if proc is not None and proc.poll() is not None:
            self._process = None

    def _terminate_immediately(self) -> None:
        self._close_sockets()
        proc = self._process
        self._process = None
        if proc is None:
            return
        if proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                try:
                    proc.kill()
                    proc.wait(timeout=2.0)
                except Exception:
                    pass
            except Exception:
                pass

    def _close_worker_sync(self) -> bool:
        ok = True
        with self._lock:
            alive = self._alive
        if alive:
            reply = self._rpc({"op": "close"}, timeout=_CLOSE_TIMEOUT_SECONDS)
            if not reply.get("ok"):
                ok = False
                _log.error("Worker %s cleanup failed (%s)", self._label, reply.get("error") or "unknown")
        with self._lock:
            self._stopping = True
        self._wake()
        thread = self._io_thread
        self._io_thread = None
        if thread is not None:
            thread.join(timeout=2.0)
        self._close_sockets()
        proc = self._process
        self._process = None
        if proc is not None:
            try:
                proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                try:
                    proc.terminate()
                    proc.wait(timeout=1.5)
                except subprocess.TimeoutExpired:
                    try:
                        proc.kill()
                        proc.wait(timeout=1.5)
                    except Exception:
                        pass
                except Exception:
                    pass
            except Exception:
                pass
        return ok


class ObservationScope(_IsolatedWorkerTransport):
    """Process-isolated proxy for a single community raii.v1 observer bundle."""

    def __init__(self, root: Path, plugin_id: str, entrypoint: str, version: str, dependencies: tuple[str, ...]):
        super().__init__(plugin_id)
        self.runtime_root = root
        self.plugin_id = plugin_id
        self.entrypoint = entrypoint
        self.version = version
        self.dependencies = dependencies
        self._link: Subscription | None = None
        self._ready = False
        self.receivers: Callable[[], list[_RemoteEmotionReceiver]] | None = None
        self._latest_state: dict[str, Any] | None = None

    @property
    def published(self) -> bool:
        return self._ready

    def _validate_manifest(self) -> list[str]:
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
                or ports not in ([], ["emotion:emotion"]) or (ports and "emotion" not in self.dependencies)):
            raise ValueError("observer declaration mismatch")
        return list(ports)

    def prepare(self) -> None:
        ports = self._validate_manifest()
        reply = self._spawn_and_handshake([
            "--mode", "observer",
            "--runtime-root", str(self.runtime_root),
            "--plugin-id", self.plugin_id,
            "--entrypoint", self.entrypoint,
            "--version", self.version,
            "--dependencies", json.dumps(list(self.dependencies)),
            "--emotion-port", "1" if ports else "0",
        ])
        if reply.get("has_renderer"):
            if not ports:
                self._terminate_immediately()
                raise ValueError("undeclared renderer")
            self.receivers = self._remote_receivers
        self._start_io()

    def _remote_receivers(self) -> list[_RemoteEmotionReceiver]:
        if not self._ready:
            return []
        reply = self._rpc({"op": "emotion_list"}, timeout=_EMOTION_LIST_TIMEOUT_SECONDS)
        if not reply.get("ok"):
            raise RuntimeError(str(reply.get("error") or f"observer {self.plugin_id} renderer unavailable"))
        rows = reply.get("receivers") or []
        return [
            _RemoteEmotionReceiver(
                name=str(row["name"]),
                emotions=frozenset(str(v) for v in row.get("emotions", ())),
                send=partial(self._remote_send, str(row["name"])),
            )
            for row in rows
        ]

    def _remote_send(self, receiver_name: str, emotion: str) -> None:
        reply = self._rpc(
            {"op": "emotion_send", "receiver": receiver_name, "emotion": emotion},
            timeout=_EMOTION_SEND_TIMEOUT_SECONDS,
        )
        if not reply.get("ok"):
            raise RuntimeError(str(reply.get("error") or f"observer {self.plugin_id} emotion send failed"))

    def publish(self, loop: asyncio.AbstractEventLoop) -> None:
        self._ready = True
        self._enqueue_control({"op": "publish"})
        if self._link is None:
            self._link = subscribe_core_events(
                self.runtime_root,
                self._forward,
                loop=loop,
                state_handler=self._record_state,
            )

    def _record_state(self, state: dict[str, Any]) -> None:
        self._latest_state = state

    def _forward(self, topic: str, event: dict[str, Any]) -> None:
        if not self._ready:
            return
        state = event if topic == RUNTIME_SNAPSHOT else self._latest_state
        self._enqueue_event(topic, event, state)

    def close_sync(self) -> bool:
        if self._link is not None:
            self._link.close()
            self._link = None
        self._ready = False
        return self._close_worker_sync()

    async def __call__(self) -> None:
        if self._link is not None:
            self._link.close()
            self._link = None
        self._ready = False
        ok = await asyncio.to_thread(self._close_worker_sync)
        if not ok:
            raise RuntimeError("observer cleanup incomplete")


class IsolatedToolProvider(_IsolatedWorkerTransport):
    """Process-isolated proxy for a community PAL_TOOL_FACET_API=2 tool module."""

    def __init__(self, root: Path, module_name: str) -> None:
        super().__init__(module_name)
        self.runtime_root = root
        self.module_name = module_name
        self.declared_tools: list[dict[str, Any]] = []
        self.search_records: dict[str, dict[str, Any]] = {}
        self.developer_guides: list[dict[str, Any]] = []

    def prepare(self) -> None:
        reply = self._spawn_and_handshake([
            "--mode", "tool",
            "--runtime-root", str(self.runtime_root),
            "--module", self.module_name,
        ])
        self.declared_tools = list(reply.get("tools") or [])
        self.search_records = dict(reply.get("search_records") or {})
        self.developer_guides = list(reply.get("developer_guides") or [])
        self._start_io()

    async def invoke_tool(
        self, alias: str, parsed_args: dict[str, Any], ctx: dict[str, Any], scope_val: str | None,
    ) -> dict[str, Any]:
        deadline = time.monotonic_ns() + int(_TOOL_INVOKE_TIMEOUT_SECONDS * 1e9)
        return await asyncio.to_thread(
            self._rpc,
            {"op": "tool_invoke", "alias": alias, "args": parsed_args, "ctx": ctx,
             "turn_scope": scope_val, "deadline_ns": deadline},
            timeout=_TOOL_INVOKE_TIMEOUT_SECONDS,
        )

    async def settle_delivery(self, token: str, action: str) -> bool:
        reply = await asyncio.to_thread(
            self._rpc,
            {"op": "delivery_settle", "token": token, "action": action},
            timeout=_DELIVERY_SETTLE_TIMEOUT_SECONDS,
        )
        return bool(reply.get("ok"))

    def close_sync(self) -> bool:
        return self._close_worker_sync()

    async def __call__(self) -> None:
        ok = await asyncio.to_thread(self._close_worker_sync)
        if not ok:
            raise RuntimeError(f"isolated tool provider {self.module_name} cleanup incomplete")
