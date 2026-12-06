"""FF-owned logical execution lifetimes and result-owned file authorization.

The compatibility adapter parses legacy delivery/snapshot envelopes into
typed values. It never retains an authoritative Python session map.
"""
from __future__ import annotations
from dataclasses import dataclass
from enum import IntEnum
from typing import Any, Callable, Mapping, Protocol, TypeAlias, TypeVar, cast, TYPE_CHECKING
from pathlib import Path
from pal.execution.contracts import CapabilityResult
if TYPE_CHECKING:
    from pal.execution.native_file_text import Request as TextRequest, Reply as TextReply
    from pal.execution.native_file_mutation import Mutation

from pal.execution.session_state import (
    DEFAULT_RESULT_RETENTION_USER_TURNS, FileDeliveryManifest, FileGrant, FileResultLease,
    FileSnapshot, InMemoryLogicalExecutionState, LogicalExecutionContext, LogicalExecutionStateBackend,
    PreparedLogicalRestore, _delivery_result_id, _required, _validate_restore_contexts,
)

Range: TypeAlias = tuple[int, int]
Fragment: TypeAlias = tuple[int, int, int, int]
Span: TypeAlias = tuple[int, int, int, int, int]
SnapshotValue: TypeAlias = tuple[str, str, int, bool, int, int, bool]
LeaseValue: TypeAlias = tuple[str, str, str, int, tuple[Range, ...], tuple[Range, ...], tuple[str, ...], bool, bool, str, str, int, tuple[Fragment, ...]]
SessionValue: TypeAlias = tuple[str, int, int, tuple[tuple[str, int], ...], tuple[tuple[str, SnapshotValue], ...], tuple[tuple[str, LeaseValue], ...], bool]
StateValue: TypeAlias = tuple[SessionValue, ...]
DeliveryValue: TypeAlias = tuple[str, str, str, int, tuple[Span, ...], bool, bool, str, str, tuple[Range, ...], tuple[str, ...]]
ContextValue: TypeAlias = tuple[str, str, int, int]
BundleValue: TypeAlias = tuple[StateValue, tuple[tuple[str, ContextValue], ...]]
GrantValue: TypeAlias = tuple[str, str, int, tuple[Range, ...], bool, tuple[Fragment, ...], tuple[str, ...]]
FileQuery: TypeAlias = tuple[str, str, str]
T = TypeVar("T")


class LogicalCode(IntEnum):
    OK = 0
    INVALID = 1
    RETIRED = 2
    MISSING = 3
    OVERFLOW = 4
    STALE = 5
    CLOSED = 6
    FULL = 7
    ALLOCATION_FAILED = 8
    INDETERMINATE = 9
    UNAVAILABLE = 10


class NativeLogicalError(RuntimeError):
    def __init__(self, operation: str, code: LogicalCode) -> None:
        super().__init__(f"logical execution {operation} refused: {code.name.lower()}")
        self.operation = operation
        self.code = code


class NativeLogicalBinding(Protocol):
    def logical_create(self) -> tuple[int, int | None]: ...
    def logical_retire(self, store: int) -> tuple[int, bool | None]: ...
    def logical_begin(self, store: int, facts: tuple[str, str, int]) -> tuple[int, ContextValue | None]: ...
    def logical_context(self, store: int, session: str) -> tuple[int, ContextValue | None]: ...
    def logical_begin_turn(self, store: int, facts: tuple[str, tuple[str, str, int]]) -> tuple[int, ContextValue | None]: ...
    def logical_turn_context(self, store: int, facts: tuple[str, int]) -> tuple[int, ContextValue | None]: ...
    def logical_forget_turn(self, store: int, turn: str) -> tuple[int, bool | None]: ...
    def logical_set_visible(self, store: int, facts: tuple[str, tuple[str, ...]]) -> tuple[int, bool | None]: ...
    def logical_visible(self, store: int, turn: str) -> tuple[int, tuple[str, ...] | None]: ...
    def logical_clear_visible(self, store: int, turn: str) -> tuple[int, bool | None]: ...
    def logical_bundle(self, store: int) -> tuple[int, BundleValue | None]: ...
    def logical_record(self, store: int, facts: tuple[str, DeliveryValue | None]) -> tuple[int, ContextValue | None]: ...
    def logical_grant(self, store: int, facts: tuple[FileQuery, tuple[str, ...] | None]) -> tuple[int, GrantValue | None]: ...
    def logical_snapshot(self, store: int, facts: FileQuery) -> tuple[int, SnapshotValue | None]: ...
    def logical_set_snapshot(self, store: int, facts: tuple[FileQuery, int, bool, bool]) -> tuple[int, bool | None]: ...
    def logical_invalidate(self, store: int, facts: tuple[str, str]) -> tuple[int, bool | None]: ...
    def logical_retire_session(self, store: int, session: str) -> tuple[int, bool | None]: ...
    def logical_retire_results(self, store: int, facts: tuple[str, tuple[str, ...]]) -> tuple[int, tuple[str, ...] | None]: ...
    def logical_state(self, store: int) -> tuple[int, StateValue | None]: ...
    def logical_prepare(self, store: int, data: BundleValue) -> tuple[int, int | None]: ...
    def logical_install(self, store: int, candidate: int) -> tuple[int, bool | None]: ...
    def logical_discard(self, store: int, candidate: int) -> tuple[int, bool | None]: ...
    def logical_reset(self, store: int) -> tuple[int, bool | None]: ...


class NativeLogicalModule(Protocol):
    EXECUTION_LOGICAL_ENABLED: int


class NativeLogicalGate(Protocol):
    @property
    def native_transport(self) -> object: ...


def _status(operation: str, code: int, *accepted: LogicalCode) -> LogicalCode:
    try:
        status = LogicalCode(code)
    except ValueError as exc:
        raise RuntimeError("unknown native logical execution status") from exc
    if status is not LogicalCode.OK and status not in accepted:
        raise NativeLogicalError(operation, status)
    return status


def _required_value(operation: str, receipt: tuple[int, T | None]) -> T:
    code, value = receipt
    _status(operation, code)
    if value is None:
        raise RuntimeError(f"native logical execution {operation} missing receipt")
    return value


def _optional_value(operation: str, receipt: tuple[int, T | None]) -> T | None:
    code, value = receipt
    _status(operation, code)
    return value


def _accepted(operation: str, receipt: tuple[int, bool | None], *accepted: LogicalCode) -> None:
    code, value = receipt
    status = _status(operation, code, *accepted)
    if status is LogicalCode.OK and value is not True:
        raise RuntimeError(f"native logical execution {operation} has no acceptance")


def _line(value: int) -> int:
    if not -(1 << 63) <= value < (1 << 63):
        raise ValueError("logical file line counter exceeds native signed range")
    return value


def _turn(value: int) -> int:
    if not 0 <= value < (1 << 64):
        raise ValueError("logical execution turn counter exceeds native range")
    return value


def _ranges(values: tuple[Range, ...]) -> tuple[Range, ...]:
    return tuple((_line(a), _line(b)) for a, b in values)


def _fragments(values: tuple[Fragment, ...]) -> tuple[Fragment, ...]:
    return tuple((_line(a), _line(b), _line(c), _line(d)) for a, b, c, d in values)


def _snapshot_to_wire(value: FileSnapshot) -> SnapshotValue:
    return (value.file_key, value.digest, _line(value.total_lines), value.complete,
            _turn(value.created_user_turn), _turn(value.expires_at_user_turn), value.source == "mutation")


def _snapshot_from_wire(value: SnapshotValue) -> FileSnapshot:
    return FileSnapshot(*value[:-1], source="mutation" if value[-1] else "delivery")


def _lease_to_wire(value: FileResultLease) -> LeaseValue:
    return (value.result_id, value.file_key, value.digest, _line(value.total_lines),
            _ranges(value.standalone_ranges), _ranges(value.inherited_ranges), value.parent_result_ids,
            value.empty_file, value.complete_file, value.operation, value.before_digest,
            _turn(value.created_user_turn), _fragments(value.line_fragments))


def _lease_from_wire(value: LeaseValue) -> FileResultLease:
    return FileResultLease(*value)


@dataclass(frozen=True)
class _NativePrepared:
    backend: NativeLogicalState
    candidate: int
    turn_counts: Mapping[str, int]

    def install(self) -> None:
        _accepted("restore", self.backend._binding.logical_install(self.backend._store, self.candidate))

    def discard(self) -> None:
        _accepted("discard restore", self.backend._binding.logical_discard(self.backend._store, self.candidate), LogicalCode.STALE)


class NativeLogicalState:
    def __init__(self, binding: NativeLogicalBinding) -> None:
        self._binding = binding
        self._store = _required_value("create", binding.logical_create())
        if self._store <= 0:
            raise RuntimeError("invalid native logical store identity")
        self._owned = True

    @classmethod
    def _registry_view(cls, binding: NativeLogicalBinding, store: int) -> NativeLogicalState:
        # The native registry's exact running ticket owns retirement. This
        # scoped adapter sends owning values; it owns no independent store.
        if store <= 0:
            raise RuntimeError("invalid native registry store identity")
        value = cls.__new__(cls)
        value._binding, value._store, value._owned = binding, store, False
        return value

    def new_isolated(self) -> LogicalExecutionStateBackend:
        return NativeLogicalState(self._binding)

    def run_file_operation(self, call: Callable[[], T]) -> T:
        # Native local tools use the same file scope and I/O port as the
        # standalone registry. No Python lock or retained observation cache.
        from pal.execution.native_file_operations import NativeFileOperationBinding, NativeFileOperations
        return NativeFileOperations(cast(NativeFileOperationBinding, self._binding)).run(call)

    def read_file_view(self, path: Path, *, session: str, offset: int, blocks: tuple[tuple[int, int], ...], multi: bool, defer: bool,
                       cache_visible: frozenset[str] | None, display_visible: frozenset[str] | None) -> CapabilityResult:
        from pal.execution.file_state import native_file_observation_port
        from pal.execution.native_file_read import NativeReadBinding, read_view
        def invoke() -> CapabilityResult:
            return read_view(cast(NativeReadBinding, self._binding), self._store, path, session=session, offset=offset,
                blocks=blocks, multi=multi, defer=defer, cache_visible=cache_visible, display_visible=display_visible)
        return self.run_file_operation(invoke) if native_file_observation_port.get() is None else invoke()

    def file_text_plan(self, request: TextRequest) -> tuple[int, TextReply | None]:
        from pal.execution.file_state import native_file_observation_port
        from pal.execution.native_file_text import NativeTextBinding
        def invoke() -> tuple[int, TextReply | None]:
            return cast(NativeTextBinding, self._binding).file_registry_text(request)
        return self.run_file_operation(invoke) if native_file_observation_port.get() is None else invoke()

    def mutate_file(self, path: Path, *, session: str, content: str = '', edits: list[Any] | None = None,
                    visible: frozenset[str] | None = None) -> Mutation | CapabilityResult:
        from pal.execution.file_state import native_file_observation_port
        from pal.execution.native_file_mutation import NativeMutationBinding, mutate
        def invoke() -> Mutation | CapabilityResult:
            return mutate(cast(NativeMutationBinding, self._binding), self._store, path, session=session, content=content, edits=edits, visible=visible)
        return self.run_file_operation(invoke) if native_file_observation_port.get() is None else invoke()

    async def ainvoke_file_tool(self, action: str, args: dict[str, Any], *, session: str,
                                cache_visible: frozenset[str] | None = None,
                                display_visible: frozenset[str] | None = None, defer: bool = True) -> CapabilityResult:
        from uuid import uuid4
        from pal.execution.native_file_async import AsyncFileBinding, submit_execution
        if not callable(getattr(self._binding, 'file_registry_submit', None)):
            raise RuntimeError('native asynchronous file service capability required')
        pending = submit_execution(None, cast(AsyncFileBinding, self._binding), session, 0, uuid4().hex,
            action, args, store=self._store, cache_visible=cache_visible, display_visible=display_visible, defer=defer)
        # FF owns cancellation and its physical outcome. A Python waiter cannot
        # replace an already applied result with an unqualified cancellation.
        return await pending.result(capability=True)

    def close(self) -> None:
        if self._owned:
            _accepted("retire store", self._binding.logical_retire(self._store), LogicalCode.CLOSED)

    def begin_input(self, *, execution_lifetime_id: str, input_id: str,
                    retention_user_turns: int = DEFAULT_RESULT_RETENTION_USER_TURNS) -> LogicalExecutionContext:
        session = _required(execution_lifetime_id, "execution_lifetime_id")
        semantic_input = _required(input_id, "input_id")
        value = _required_value("begin input", self._binding.logical_begin(self._store, (
            session, semantic_input, _turn(max(1, int(retention_user_turns))),
        )))
        return LogicalExecutionContext(*value)

    def context(self, execution_lifetime_id: str) -> LogicalExecutionContext:
        session = _required(execution_lifetime_id, "execution_lifetime_id")
        return LogicalExecutionContext(*_required_value("context", self._binding.logical_context(self._store, session)))

    def begin_turn(self, *, turn_id: str, execution_lifetime_id: str, input_id: str,
                   retention_user_turns: int) -> LogicalExecutionContext:
        return LogicalExecutionContext(*_required_value("begin turn", self._binding.logical_begin_turn(self._store, (
            turn_id, (_required(execution_lifetime_id, "execution_lifetime_id"),
                      _required(input_id, "input_id"), _turn(max(1, int(retention_user_turns)))),
        ))))

    def context_for_turn(self, turn_id: str, retention_user_turns: int) -> LogicalExecutionContext:
        return LogicalExecutionContext(*_required_value("turn context", self._binding.logical_turn_context(
            self._store, (turn_id, _turn(max(1, int(retention_user_turns)))))))

    def forget_turn_context(self, turn_id: str) -> None:
        _accepted("forget turn", self._binding.logical_forget_turn(self._store, turn_id))

    def set_visible_results(self, turn_id: str, result_ids: frozenset[str]) -> None:
        _accepted("set visible", self._binding.logical_set_visible(self._store, (turn_id, tuple(sorted(result_ids)))))

    def projected_visible_results(self, turn_id: str) -> frozenset[str] | None:
        value = _optional_value("visible results", self._binding.logical_visible(self._store, turn_id))
        return frozenset(value) if value is not None else None

    def clear_visible_results(self, turn_id: str) -> None:
        _accepted("clear visible", self._binding.logical_clear_visible(self._store, turn_id))

    def record_delivery(self, *, execution_lifetime_id: str, delivery: dict[str, Any]) -> LogicalExecutionContext:
        session = _required(execution_lifetime_id, "execution_lifetime_id")
        manifest = FileDeliveryManifest.from_dict(delivery)
        wire: DeliveryValue | None = None
        if manifest is not None and manifest.file_key and manifest.digest:
            wire = (_delivery_result_id(delivery, manifest=manifest), manifest.file_key, manifest.digest,
                    _line(manifest.total_lines), tuple((_line(s.start_line), _line(s.end_line), _line(s.visible_start_in_line),
                                                        _line(s.visible_end_in_line), _line(s.line_length)) for s in manifest.spans),
                    manifest.empty_file, manifest.complete_file, manifest.operation, manifest.before_digest,
                    _ranges(manifest.inherited_ranges), manifest.parent_result_ids)
        return LogicalExecutionContext(*_required_value("record delivery", self._binding.logical_record(self._store, (session, wire))))

    def file_grant(self, *, execution_lifetime_id: str, file_key: str, digest: str,
                   visible_result_ids: frozenset[str] | None = None) -> FileGrant | None:
        value = _optional_value("file grant", self._binding.logical_grant(self._store, (
            (execution_lifetime_id, str(file_key), str(digest)),
            tuple(sorted(visible_result_ids)) if visible_result_ids is not None else None,
        )))
        return FileGrant(*value) if value is not None else None

    def file_snapshot(self, *, execution_lifetime_id: str, file_key: str, digest: str) -> FileSnapshot | None:
        value = _optional_value("file snapshot", self._binding.logical_snapshot(self._store, (
            execution_lifetime_id, str(file_key), str(digest),
        )))
        return _snapshot_from_wire(value) if value is not None else None

    def set_file_snapshot(self, *, execution_lifetime_id: str, file_key: str, digest: str,
                          total_lines: int, complete: bool, source: str = "mutation") -> None:
        _accepted("set file snapshot", self._binding.logical_set_snapshot(self._store, (
            (execution_lifetime_id, str(file_key), str(digest)), _line(max(0, int(total_lines))),
            bool(complete), str(source) == "mutation",
        )))

    def invalidate_file(self, *, execution_lifetime_id: str, file_key: str) -> None:
        _accepted("invalidate file", self._binding.logical_invalidate(self._store, (execution_lifetime_id, str(file_key))))

    def retire_session(self, execution_lifetime_id: str) -> None:
        _accepted("retire session", self._binding.logical_retire_session(self._store, str(execution_lifetime_id)))

    def retire_results(self, *, execution_lifetime_id: str, result_ids: tuple[str, ...]) -> tuple[str, ...]:
        return _required_value("retire results", self._binding.logical_retire_results(self._store, (
            str(execution_lifetime_id), tuple(str(item) for item in result_ids),
        )))

    @staticmethod
    def _decode_state(states: StateValue) -> dict[str, Any]:
        return {"sessions": {
            session: {
                "current_user_turn": turn, "retention_user_turns": retention, "input_ids": dict(inputs),
                "snapshots": {key: _snapshot_from_wire(value).to_dict() for key, value in snapshots},
                "file_results": {key: _lease_from_wire(value).to_dict() for key, value in leases},
                "retired": retired,
            } for session, turn, retention, inputs, snapshots, leases, retired in states
        }}

    def snapshot_state(self) -> dict[str, Any]:
        return self._decode_state(_required_value("snapshot state", self._binding.logical_state(self._store)))

    def snapshot_bundle(self) -> tuple[dict[str, Any], dict[str, LogicalExecutionContext]]:
        states, contexts = _required_value("snapshot bundle", self._binding.logical_bundle(self._store))
        return self._decode_state(states), {key: LogicalExecutionContext(*value) for key, value in contexts}

    def prepare_replacement(self, payload: dict[str, Any], *,
                            turn_contexts: Mapping[str, LogicalExecutionContext] | None = None) -> PreparedLogicalRestore:
        # Legacy format validation is a pure compatibility parser; the
        # resulting typed values are transferred into a detached native
        # candidate, then the Python temporary map is released.
        parsed = InMemoryLogicalExecutionState.prepare_restore_state(payload)
        contexts = _validate_restore_contexts(parsed, turn_contexts)
        data: StateValue = tuple((
            session, _turn(state.current_user_turn), _turn(state.retention_user_turns),
            tuple((key, _turn(value)) for key, value in state.input_ids.items()),
            tuple((key, _snapshot_to_wire(value)) for key, value in state.snapshots.items()),
            tuple((key, _lease_to_wire(value)) for key, value in state.file_results.items()),
            state.retired,
        ) for session, state in parsed.items())
        bundle: BundleValue = (data, tuple((key, (value.execution_lifetime_id, value.input_id,
            _turn(value.current_user_turn), _turn(value.retention_user_turns))) for key, value in contexts.items()))
        candidate = _required_value("prepare restore", self._binding.logical_prepare(self._store, bundle))
        if candidate <= 0:
            raise RuntimeError("native restore candidate has invalid identity")
        return _NativePrepared(self, candidate, {key: state.current_user_turn for key, state in parsed.items()})

    def reset_state(self) -> None:
        _accepted("reset", self._binding.logical_reset(self._store))


def native_logical_state(module: object, gate: NativeLogicalGate) -> NativeLogicalState:
    capability = cast(NativeLogicalModule, module)
    try:
        enabled = capability.EXECUTION_LOGICAL_ENABLED
    except AttributeError as exc:
        raise RuntimeError("native logical pilot requires a logical-enabled extension") from exc
    if enabled != 1:
        raise RuntimeError("native logical pilot requires a logical-enabled extension")
    return NativeLogicalState(cast(NativeLogicalBinding, gate.native_transport))
