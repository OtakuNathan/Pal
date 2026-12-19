"""Process-isolated runner for community observation and tool plugins.

Runs in its own Python interpreter connected to the resident over an anonymous
AF_UNIX socketpair passed via ``--fd``. Supports two modes under one unified
protocol and lifecycle:

- ``observer``: community ``raii.v1`` observer bundles (events + optional
  ``emotion:emotion`` renderer).
- ``tool``: community ``PAL_TOOL_FACET_API = 2`` tool provider modules
  (tool descriptors, invocation, and delivery custody).
"""
from __future__ import annotations

import argparse
import asyncio
import importlib
import inspect
import json
import logging
import os
from pathlib import Path
import signal
import socket
import time
import tomllib
from typing import Any
import uuid

from pal.core.core_events import CoreEventBus, RUNTIME_SNAPSHOT
from pal.core.module_registry import ModuleHandle
from pal.foundation.diagnostics import exception_reason
from pal.plugins.contracts import PluginBuildContext
from pal.plugins.lifecycle import Cleanup, EventSubscriptions
from pal.plugins.native_imports import observer_imports

_log = logging.getLogger(__name__)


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


async def _resolved(value: Any) -> Any:
    return await value if inspect.isawaitable(value) else value


def _serialize_descriptor(desc: Any) -> dict[str, Any]:
    return {
        "alias": desc.alias,
        "canonical": desc.canonical,
        "description": desc.description,
        "input_schema": desc.input_schema,
        "mode": desc.mode,
        "requires_approval": bool(desc.requires_approval),
        "domain": desc.domain,
        "namespace": desc.namespace,
        "family": desc.family,
        "module_id": desc.module_id,
        "summary": desc.summary,
        "tags": list(desc.tags),
        "provider_id": desc.provider_id,
        "output_schema": desc.output_schema,
        "provider_schema": desc.provider_schema,
        "next_tool_hints": list(desc.next_tool_hints),
        "echo_tag": desc.echo_tag,
        "context_purpose": desc.context_purpose,
        "consent": desc.consent,
    }


def _serialize_outcome(outcome: Any, deliveries: dict[str, Any]) -> dict[str, Any]:
    token: str | None = None
    if outcome.delivery is not None:
        token = f"wdeliv-{uuid.uuid4().hex}"
        deliveries[token] = outcome.delivery
    receipt = None
    if outcome.receipt is not None:
        receipt = {
            "kind": outcome.receipt.kind,
            "effect": outcome.receipt.effect.value,
            "retry": None if outcome.receipt.retry is None else outcome.receipt.retry.value,
        }
    contexts = [
        {
            "content": body.content,
            "semantic_kind": body.semantic_kind,
            "metadata": dict(body.metadata),
            "artifact_ids": list(body.artifact_ids),
        }
        for body in outcome.contexts
    ]
    return {
        "ok": bool(outcome.ok),
        "content": str(outcome.content),
        "structured": outcome.structured,
        "status": str(outcome.status),
        "provider_id": str(outcome.provider_id),
        "stop_after_batch": bool(outcome.stop_after_batch),
        "finalization_required": bool(outcome.finalization_required),
        "stagnation_structured_json": outcome.stagnation_structured_json,
        "stagnation_text": outcome.stagnation_text,
        "contexts": contexts,
        "receipt": receipt,
        "delivery_token": token,
        "affordances": [item.model_dump(mode="json") for item in outcome.affordances],
        "model_metadata": outcome.model_metadata,
    }


async def _run_tool_worker(args: argparse.Namespace, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> int:
    from pal.execution import native_tool_facet as facet

    root = Path(args.runtime_root)
    canonical_root = facet._canonical_root(str(root))
    module_name = args.module
    tools: dict[str, tuple[Any, Any]] = {}
    approval_policy: Any = None
    closer: Any = None
    deliveries: dict[str, Any] = {}
    closed = False

    def register(descriptor: Any, handler: Any) -> None:
        if type(descriptor) is not facet.FacetToolDescriptor or not callable(handler):
            raise ValueError("invalid tool registration")
        if (descriptor.inspect_registry or descriptor.resident_management
                or descriptor.resident_recall or descriptor.resident_mutation
                or descriptor.consent != "none"):
            raise ValueError("isolated community tool cannot claim resident authority")
        if descriptor.alias in tools:
            raise ValueError(f"duplicate tool alias: {descriptor.alias}")
        tools[descriptor.alias] = (descriptor, handler)

    def set_policy(policy: Any) -> None:
        nonlocal approval_policy
        if not callable(policy):
            raise ValueError("invalid approval policy")
        approval_policy = policy

    stub_session = facet._RootToolSession(root=Path(canonical_root))

    try:
        try:
            mod = importlib.import_module(module_name)
            version = getattr(mod, "PAL_TOOL_FACET_API", None)
            if type(version) is not int or version != 2:
                raise facet.NativeFacetVersionError(
                    f"{module_name} requires PAL_TOOL_FACET_API = 2 (found {version!r})"
                )
            fn = getattr(mod, "register_native_tools", None)
            if not callable(fn):
                raise ValueError(f"tool provider module {module_name!r} has no register_native_tools")
            result = fn(register, root, set_policy)
            search_records: dict[str, Any] = {}
            guides: list[dict[str, Any]] = []
            if result is not None:
                if not isinstance(result, facet.FacetToolSession):
                    raise ValueError("invalid provider session")
                closer = result.close
                search_records = {
                    alias: json.loads(json.dumps(dict(record)))
                    for alias, record in result.search_records.items()
                }
                guides = [
                    {"section": g.section, "title": g.title, "priority": g.priority, "text": g.text}
                    for g in result.developer_guides
                ]
        except Exception as error:
            _write_frame(writer, {
                "op": "prepared",
                "ok": False,
                "error": exception_reason(error),
                "error_type": type(error).__name__,
                "has_cleanup": closer is not None,
                "pid": os.getpid(),
            })
            await writer.drain()
            if closer is None:
                return 0
        else:
            _write_frame(writer, {
                "op": "prepared",
                "ok": True,
                "tools": [_serialize_descriptor(desc) for desc, _ in tools.values()],
                "search_records": search_records,
                "developer_guides": guides,
                "has_policy": approval_policy is not None,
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
                _log.error("Tool worker %s received malformed frame (%s)", module_name, type(error).__name__)
                continue
            op = frame.get("op")
            req_id = frame.get("id")
            if op == "tool_invoke":
                alias = str(frame.get("alias") or "")
                parsed_args = frame.get("args") or {}
                ctx = frame.get("ctx") or {}
                turn_scope_value = frame.get("turn_scope")
                turn_id = str(ctx.get("turn_id") or "")
                entry = tools.get(alias)
                if entry is None:
                    _write_frame(writer, {"op": "reply", "id": req_id, "ok": False, "error": f"unknown tool: {alias}"})
                    await writer.drain()
                    continue
                _, handler = entry
                try:
                    if turn_scope_value and turn_id:
                        with facet._LOCK:
                            stub_session.scope = str(turn_scope_value)
                            stub_session.active_turns[turn_id] = None
                            facet._SESSIONS[canonical_root] = stub_session
                    try:
                        # Both processes share the host monotonic clock. A frame
                        # may have waited in a socket or behind delivery work.
                        deadline = frame.get("deadline_ns")
                        if type(deadline) is not int or time.monotonic_ns() >= deadline:
                            _write_frame(writer, {"op": "reply", "id": req_id, "ok": False,
                                                  "not_started": True, "error": "Tool deadline expired before execution"})
                            await writer.drain()
                            continue
                        raw_out = handler(parsed_args, ctx)
                        outcome = await raw_out if inspect.isawaitable(raw_out) else raw_out
                    finally:
                        if turn_id:
                            with facet._LOCK:
                                stub_session.active_turns.pop(turn_id, None)
                    if not isinstance(outcome, facet.FacetToolOutcome):
                        raise ValueError("invalid tool outcome")
                    serialized = _serialize_outcome(outcome, deliveries)
                    _write_frame(writer, {"op": "reply", "id": req_id, "ok": True, "outcome": serialized})
                except Exception as error:
                    _write_frame(writer, {"op": "reply", "id": req_id, "ok": False, "error": exception_reason(error)})
                await writer.drain()
            elif op == "delivery_settle":
                token = str(frame.get("token") or "")
                action = str(frame.get("action") or "")
                handle = deliveries.get(token) if action == "commit" else deliveries.pop(token, None)
                if handle is None:
                    _write_frame(writer, {"op": "reply", "id": req_id, "ok": False, "error": "missing delivery token"})
                    await writer.drain()
                    continue
                try:
                    if action == "commit":
                        ok_commit = True if handle.commit is None else bool(await _resolved(handle.commit()))
                        _write_frame(writer, {"op": "reply", "id": req_id, "ok": ok_commit})
                    elif action == "abort":
                        if handle.abort is not None:
                            await _resolved(handle.abort())
                        _write_frame(writer, {"op": "reply", "id": req_id, "ok": True})
                    elif action == "acknowledge":
                        if handle.acknowledge is not None:
                            await _resolved(handle.acknowledge())
                        _write_frame(writer, {"op": "reply", "id": req_id, "ok": True})
                    else:
                        _write_frame(writer, {"op": "reply", "id": req_id, "ok": False, "error": "invalid delivery action"})
                except Exception as error:
                    _write_frame(writer, {"op": "reply", "id": req_id, "ok": False, "error": exception_reason(error)})
                await writer.drain()
            elif op == "close":
                ok = True
                err = ""
                for handle in list(deliveries.values()):
                    if handle.abort is not None:
                        try:
                            await _resolved(handle.abort())
                        except Exception as error:
                            _log.error("Tool worker %s delivery abort failed (%s)", module_name, type(error).__name__)
                            ok = False
                deliveries.clear()
                if closer is not None:
                    try:
                        await _resolved(closer())
                    except Exception as error:
                        _log.error("Tool worker %s cleanup failed (%s)", module_name, type(error).__name__)
                        ok = False
                        err = exception_reason(error)
                closed = True
                _write_frame(writer, {"op": "reply", "id": req_id, "ok": ok, "error": err})
                await writer.drain()
                break
    finally:
        with facet._LOCK:
            if facet._SESSIONS.get(canonical_root) is stub_session:
                del facet._SESSIONS[canonical_root]
        if not closed:
            for handle in list(deliveries.values()):
                if handle.abort is not None:
                    try:
                        await _resolved(handle.abort())
                    except Exception:
                        pass
            deliveries.clear()
            if closer is not None:
                try:
                    await _resolved(closer())
                except Exception as error:
                    _log.error("Tool worker %s final cleanup failed (%s)", module_name, type(error).__name__)
    return 0


async def _run_observer_worker(args: argparse.Namespace, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> int:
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
    return 0


async def _run_worker(args: argparse.Namespace) -> int:
    sock = socket.fromfd(args.fd, socket.AF_UNIX, socket.SOCK_STREAM)
    os.close(args.fd)
    sock.setblocking(False)
    reader, writer = await asyncio.open_unix_connection(sock=sock, limit=4 * 1024 * 1024)
    try:
        if args.mode == "tool":
            return await _run_tool_worker(args, reader, writer)
        return await _run_observer_worker(args, reader, writer)
    finally:
        writer.close()
        try:
            await writer.wait_closed()
        except Exception:
            pass


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Isolated Pal community plugin worker.")
    parser.add_argument("--mode", choices=("observer", "tool"), default="observer")
    parser.add_argument("--fd", type=int, required=True)
    parser.add_argument("--runtime-root", required=True)
    parser.add_argument("--plugin-id", default="")
    parser.add_argument("--entrypoint", default="")
    parser.add_argument("--version", default="")
    parser.add_argument("--dependencies", default="[]")
    parser.add_argument("--emotion-port", type=int, default=0)
    parser.add_argument("--module", default="")
    args = parser.parse_args(argv)
    signal.signal(signal.SIGINT, signal.SIG_IGN)
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    try:
        return asyncio.run(_run_worker(args))
    except KeyboardInterrupt:
        return 0
    except Exception as error:
        label = args.module if args.mode == "tool" else args.plugin_id
        _log.error("Community worker %s crashed (%s)", label, type(error).__name__)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
