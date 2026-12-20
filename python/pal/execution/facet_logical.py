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
import os
import sys
import tempfile
from types import ModuleType
from typing import Any, Literal, Protocol, TypeAlias, TypeVar

from pal.foundation.native_contracts import bind_native_factory
from pal.native_launch import installed_executable
from pal.execution.file_tool_contracts import (
    ContextValue, DeliveryValue, LogicalCode, GrantValue, SnapshotValue, _line, _turn, _status, _required_value, _optional_value,
)
from pal.execution.contracts import CapabilityResult
from pal.execution.file_edit_contracts import EditWire
from pal.execution.file_state import file_commit_port, _mutation_lock_bucket, file_cache_key
from pal.execution.native_file_commit import CommitResult
from pal.execution.tool_facade import EffectOutcome, EffectReceipt, RetryDirective, ToolExecutionError
from pal.execution.native_file_mutation import (
    HelperPrepared, Mutation, MutationReply, _before_effect, finish_helper_reply, invoke_helper,
    edit_wire, present_mutation,
)
from pal.execution.native_file_read import ReadRequest, ReadResult, present_read, read_request
from pal.execution.native_logical_state import delivery_wire, _snapshot_from_wire
from pal.execution.session_state import FileGrant, FileSnapshot, LogicalExecutionContext, _required


Change: TypeAlias = tuple[str, str, bytes, int, tuple[str, ...] | None, bool, bytes,
                          tuple[EditWire, ...], bool]
ChangeResult: TypeAlias = tuple[int, MutationReply | None, HelperPrepared | None]
T = TypeVar("T")


class FileAuthority(Protocol):
    def begin(self, input_id: str, retention: int, /) -> tuple[int, ContextValue | None]: ...
    def record(self, evidence: DeliveryValue | None, /) -> tuple[int, ContextValue | None]: ...
    def grant(self, file: str, digest: str, visible: tuple[str, ...] | None, /) -> tuple[int, GrantValue | None]: ...
    def snapshot(self, file: str, digest: str, /) -> tuple[int, SnapshotValue | None]: ...
    def set_snapshot(self, file: str, digest: str, lines: int, complete: bool, mutation: bool, /) -> int: ...
    def invalidate(self, file: str, /) -> int: ...
    def start_sources(self, batch: str, index: int, requests: tuple[ReadRequest, ...], /) -> tuple[int, int, int, bool]: ...
    def poll_sources(self, ticket: int, cancel: bool, /) -> int | None: ...
    def claim_read(self, batch: str, index: int, request: ReadRequest, /) -> tuple[int, int, int]: ...
    def start_read(self, request: ReadRequest, /) -> tuple[int, int, int]: ...
    def poll_read(self, ticket: int, cancel: bool, /) -> tuple[int, ReadResult | None] | None: ...
    def start_change(self, change: Change, /) -> tuple[int, int, int]: ...
    def poll_change(self, ticket: int, cancel: bool, /) -> ChangeResult | None: ...
    def claim_change(self, ticket: int, intent: int, /) -> tuple[int, tuple[bool, MutationReply | None] | None]: ...
    def finish_change(self, ticket: int, intent: int, kind: int, synced: bool, /) -> tuple[int, MutationReply | None]: ...
    def take_change_effect(self, ticket: int, /) -> tuple[int, CommitResult | None]: ...
    def close(self) -> int: ...


def execution_image(kind: Literal["logical", "process"]) -> ModuleType:
    language = vars(sys).get("_pal_language_image")
    if language is None and "PAL_ROLE_SERVICES" in os.environ:
        # The role launcher binds the approved codec directory read-only. A
        # development worker and its Python venv need not share a prefix.
        import _pal_sidecar as codec
        language = codec.__file__
    directory = (Path(language).parent if language is not None
                 else installed_executable().parent.parent / "lib/pal-native")
    name = f"_pal_execution_{kind}"
    image = directory / f"{name}.so"
    if not image.is_absolute():
        raise ImportError(f"Invalid execution {kind} image directory")
    if image.is_symlink() or image.parent.is_symlink() or image.parent.parent.is_symlink() or not image.is_file():
        raise ImportError(f"Missing installed execution {kind} image")
    spec = spec_from_file_location(name, image)
    if spec is None or spec.loader is None:
        raise ImportError(f"Cannot load execution {kind} image")
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


@cache
def installed_authority() -> Callable[[str], FileAuthority]:
    module = execution_image("logical")
    return bind_native_factory(lambda: ((module.EXECUTION_LOGICAL_VERSION,), module.FileAuthority),
                               (4,), "Incompatible execution logical image")


async def _join(poll: Callable[[int, bool], T | None], ticket: int, fd: int) -> tuple[T, Exception | asyncio.CancelledError | None]:
    loop = asyncio.get_running_loop()
    ready = asyncio.Event()
    # epoll can watch libuv directly. Nested kqueues cannot reliably
    # notify on Darwin, so drive its NOWAIT loop from a short timer.
    interrupted: Exception | asyncio.CancelledError | None = None
    while (result := poll(ticket, interrupted is not None)) is None:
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
            # Keep the authority alive until all FF stages have joined.
            if interrupted is None:
                interrupted = exc
    return result, interrupted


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
                        display_visible: frozenset[str] | None, window: tuple[str, int] | None = None,
                        following: list[tuple[Path, int, tuple[tuple[int, int], ...], bool]] | None = None) -> CapabilityResult:
        owner = self._bound(session)
        request = read_request(1, path, session=session, offset=offset, blocks=blocks, multi=multi,
                               defer=defer, cache_visible=cache_visible, display_visible=display_visible)
        if window is not None and defer:
            batch, index = window
            requests = [request]
            for other, start, ranges, multiple in following or ():
                requests.append(read_request(1, other, session=session, offset=start, blocks=ranges,
                                             multi=multiple, defer=True, cache_visible=None, display_visible=None))
            code, ticket, fd, windowed = owner.start_sources(batch, index, tuple(requests))
            if code:
                return present_read(path, code, None)
            if ticket:
                status, interrupted = await _join(owner.poll_sources, ticket, fd)
                if interrupted is not None:
                    raise interrupted
                if status:
                    return present_read(path, status, None)
            code, ticket, fd = owner.claim_read(batch, index, request) if windowed else owner.start_read(request)
        else:
            code, ticket, fd = owner.start_read(request)
        if code:
            return present_read(path, code, None)
        result, interrupted = await _join(owner.poll_read, ticket, fd)
        if interrupted is not None:
            raise interrupted
        return present_read(path, *result)

    async def change(self, path: Path, *, session: str, visible: frozenset[str] | None,
                     present: Callable[[Mutation], CapabilityResult], content: str = "",
                     edits: list[Any] | None = None) -> CapabilityResult:
        owner = self._bound(session)
        lock_root = Path(tempfile.gettempdir()) / "pal-file-locks"
        bucket = _mutation_lock_bucket(file_cache_key(path))
        code, ticket, fd = owner.start_change((
            session, str(path), os.fsencode(lock_root), bucket, tuple(sorted(visible)) if visible is not None else None,
            edits is not None, content.encode("utf-8"), edit_wire(edits), file_commit_port.get() is not None))
        _before_effect("submit file change", code)
        try:
            result = await self._complete_change(owner, ticket, fd, path, edits, lock_root, bucket)
            rendered = result if isinstance(result, CapabilityResult) else present(result)
        except BaseException as exc:
            # The independent receipt survives a failed Portal projection,
            # plan decoder or capability renderer. Never repeat the CAS.
            effect = _required_value("recover file effect", owner.take_change_effect(ticket))
            if not (effect[3] or effect[6]):
                raise
            if isinstance(exc, ToolExecutionError) and exc.effect_receipt is not None:
                if not effect[3] or exc.effect_receipt.outcome == EffectOutcome.APPLIED:
                    raise
            raise ToolExecutionError(
                "File result unavailable. Read the current file before further edits.",
                error_code="FILE_RESULT_UNAVAILABLE",
                retry=RetryDirective.DO_NOT_RETRY if effect[3] else RetryDirective.RECONCILE_FIRST,
                effect_receipt=EffectReceipt(outcome=EffectOutcome.APPLIED if effect[3] else EffectOutcome.UNKNOWN),
                details={"file_path": str(path), "applied": effect[3], "directory_synced": effect[4]},
            ) from exc
        _required_value("acknowledge file effect", owner.take_change_effect(ticket))
        return rendered

    @staticmethod
    async def _complete_change(owner: FileAuthority, ticket: int, fd: int, path: Path, edits: list[Any] | None,
                               lock_root: Path, bucket: int) -> Mutation | CapabilityResult:
        (code, value, prepared), interrupted = await _join(owner.poll_change, ticket, fd)
        _before_effect("complete file change", code)
        host_error = None
        if prepared is not None:
            if interrupted is not None:
                raise interrupted
            accepted, refusal = _required_value("claim protected file change", owner.claim_change(ticket, prepared[0]))
            if not accepted:
                if refusal is None:
                    raise RuntimeError("missing protected file refusal")
                return present_mutation(path, refusal, edits=edits, lock_root=lock_root, bucket=bucket)
            kind, synced, host_error = invoke_helper(path, prepared)
            try:
                code, value = owner.finish_change(ticket, prepared[0], kind, synced)
            except Exception as exc:
                # Never replay a host call when its completion export failed.
                try:
                    finish_helper_reply(path, prepared, edits, LogicalCode.INDETERMINATE, None, kind, synced, host_error)
                except Exception as failure:
                    raise failure from exc
                raise
            value, host_error = finish_helper_reply(path, prepared, edits, code, value, kind, synced, host_error)
        if value is None:
            raise RuntimeError("missing file mutation receipt")
        if interrupted is not None and not (value[3][3] or value[3][6]):
            raise interrupted
        return present_mutation(path, value, edits=edits, lock_root=lock_root,
                                bucket=bucket, host_error=host_error)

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
