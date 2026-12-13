"""Typed file evidence for the standalone Execution facet.

The root owns one Portal object. Its C++ store reduces delivery evidence,
visibility and expiry. No resident extension or process-wide store lookup.
"""
from __future__ import annotations

import asyncio
from collections.abc import Callable
from functools import cache
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import sys
from typing import Any, Protocol

from pal.foundation.native_contracts import bind_native_factory
from pal.native_launch import installed_executable
from pal.execution.file_tool_contracts import (
    ContextValue, DeliveryValue, GrantValue, SnapshotValue, _line, _turn, _status, _required_value, _optional_value,
)
from pal.execution.contracts import CapabilityResult
from pal.execution.native_file_read import ReadRequest, ReadResult, present_read, read_request
from pal.execution.native_logical_state import delivery_wire, _snapshot_from_wire
from pal.execution.session_state import FileGrant, FileSnapshot, LogicalExecutionContext, _required


class FileAuthority(Protocol):
    def begin(self, input_id: str, retention: int, /) -> tuple[int, ContextValue | None]: ...
    def record(self, evidence: DeliveryValue | None, /) -> tuple[int, ContextValue | None]: ...
    def grant(self, file: str, digest: str, visible: tuple[str, ...] | None, /) -> tuple[int, GrantValue | None]: ...
    def snapshot(self, file: str, digest: str, /) -> tuple[int, SnapshotValue | None]: ...
    def set_snapshot(self, file: str, digest: str, lines: int, complete: bool, mutation: bool, /) -> int: ...
    def invalidate(self, file: str, /) -> int: ...
    def start_read(self, request: ReadRequest, /) -> tuple[int, int, int]: ...
    def poll_read(self, ticket: int, cancel: bool, /) -> tuple[int, ReadResult | None] | None: ...
    def close(self) -> int: ...


@cache
def installed_authority() -> Callable[[str], FileAuthority]:
    language = vars(sys).get("_pal_language_image")
    directory = (Path(language).parent if language is not None
                 else installed_executable().parent.parent / "lib/pal-native")
    image = directory / "_pal_execution_logical.so"
    if not image.is_absolute():
        raise ImportError("Invalid execution logical image directory")
    if image.is_symlink() or image.parent.is_symlink() or image.parent.parent.is_symlink() or not image.is_file():
        raise ImportError("Missing installed execution logical image")
    spec = spec_from_file_location("_pal_execution_logical", image)
    if spec is None or spec.loader is None:
        raise ImportError("Cannot load execution logical image")
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return bind_native_factory(lambda: ((module.EXECUTION_LOGICAL_VERSION,), module.FileAuthority),
                               (2,), "Incompatible execution logical image")


class FacetLogicalState:
    def __init__(self) -> None:
        self._factory: Callable[[str], FileAuthority] | None = installed_authority()
        self._scope = ""
        self._store: FileAuthority | None = None

    def _bound(self, scope: str) -> FileAuthority:
        if self._store is None or self._scope != scope:
            raise RuntimeError("file delivery does not belong to this execution lifetime")
        return self._store

    def begin_turn(self, *, turn_id: str, execution_lifetime_id: str, input_id: str,
                   retention_user_turns: int) -> LogicalExecutionContext:
        scope = _required(execution_lifetime_id, "execution_lifetime_id")
        source = _required(input_id, "input_id")
        if turn_id != source:
            raise ValueError("facet input must identify its active turn")
        if self._store is None:
            if self._factory is None:
                raise RuntimeError("execution logical image retired")
            self._store = self._factory(scope)
            self._scope = scope
        value = self._bound(scope).begin(source, _turn(max(1, int(retention_user_turns))))
        return LogicalExecutionContext(*_required_value("begin turn", value))

    async def read_view(self, path: Path, *, session: str, offset: int, blocks: tuple[tuple[int, int], ...],
                        multi: bool, defer: bool, cache_visible: frozenset[str] | None,
                        display_visible: frozenset[str] | None) -> CapabilityResult:
        loop = asyncio.get_running_loop()
        ready = asyncio.Event()
        owner = self._bound(session)
        request = read_request(1, path, session=session, offset=offset, blocks=blocks, multi=multi,
                               defer=defer, cache_visible=cache_visible, display_visible=display_visible)
        code, ticket, fd = owner.start_read(request)
        if code:
            return present_read(path, code, None)
        # epoll can watch libuv directly. Nested kqueues cannot reliably
        # notify on Darwin, so drive its NOWAIT loop from a short timer.
        interrupted: Exception | asyncio.CancelledError | None = None
        while (result := owner.poll_read(ticket, interrupted is not None)) is None:
            try:
                if fd < 0 or sys.platform != "linux" or interrupted is not None:
                    await asyncio.sleep(0.001)
                else:
                    ready.clear()
                    loop.add_reader(fd, ready.set)
                    try:
                        await ready.wait()
                    finally:
                        loop.remove_reader(fd)
            except (Exception, asyncio.CancelledError) as exc:
                # Keep the authority alive until both FF stages have joined.
                if interrupted is None:
                    interrupted = exc
        if interrupted is not None:
            raise interrupted
        return present_read(path, *result)

    def record_delivery(self, *, execution_lifetime_id: str, delivery: dict[str, Any]) -> LogicalExecutionContext:
        value = self._bound(execution_lifetime_id).record(delivery_wire(delivery))
        return LogicalExecutionContext(*_required_value("record delivery", value))

    def file_grant(self, *, execution_lifetime_id: str, file_key: str, digest: str,
                   visible_result_ids: frozenset[str] | None = None) -> FileGrant | None:
        visible = tuple(sorted(visible_result_ids)) if visible_result_ids is not None else None
        value = _optional_value("file grant", self._bound(execution_lifetime_id).grant(file_key, digest, visible))
        return FileGrant(*value) if value is not None else None

    def file_snapshot(self, *, execution_lifetime_id: str, file_key: str, digest: str) -> FileSnapshot | None:
        value = _optional_value("file snapshot", self._bound(execution_lifetime_id).snapshot(file_key, digest))
        return _snapshot_from_wire(value) if value is not None else None

    def set_file_snapshot(self, *, execution_lifetime_id: str, file_key: str, digest: str,
                          total_lines: int, complete: bool, source: str = "mutation") -> None:
        _status("set file snapshot", self._bound(execution_lifetime_id).set_snapshot(
            file_key, digest, _line(max(0, int(total_lines))), bool(complete), source == "mutation"))

    def invalidate_file(self, *, execution_lifetime_id: str, file_key: str) -> None:
        _status("invalidate file", self._bound(execution_lifetime_id).invalidate(file_key))

    def close(self) -> None:
        if self._store is not None:
            _status("close", self._store.close())
        self._factory = None
