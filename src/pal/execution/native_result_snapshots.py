"""Typed FF-owned snapshot ledger; Python history callbacks are effects only."""
from __future__ import annotations

from contextlib import contextmanager, suppress
from dataclasses import dataclass
import errno
from enum import IntEnum
import os
from pathlib import Path
import threading
import time
from typing import Any, Callable, Iterable, Iterator, Mapping, Protocol, TYPE_CHECKING, cast
from uuid import uuid4

from pal.execution.result_snapshots import (
    LOG, SnapshotFileEffects, SnapshotOwner, SnapshotOwnerKind, SnapshotStoreFactory, SnapshotStream,
)
from pal.execution.output_rules import OMISSION_MARKER
from pal.foundation.native_lifecycle_gate import NativeLifecycleGate
from pal.memory.history_contracts import SnapshotReferenceSource
from pal.shared.result_snapshot import NativeHistoryReferenceFacts, NativeHistoryReplacementFacts, ResultSnapshotRef, turn_snapshot_refs

if TYPE_CHECKING:
    from pal.memory.history_contracts import HistoryReadPort
    from pal.memory.turn_ir import L1TurnIR

HistoryListener = Callable[[tuple["L1TurnIR", ...], tuple["L1TurnIR", ...]], None]


class SnapshotCode(IntEnum):
    OK = 0
    INVALID = 1
    CONFLICT = 2
    RETIRING = 3
    STALE = 4
    CLOSED = 5
    FULL = 6
    BUSY = 7
    OVERFLOW = 8


class SnapshotOp(IntEnum):
    OWN = 1
    TRANSFER = 2
    RETAIN = 3
    RELEASE = 4
    FINISH_DELIVERY = 5
    FINISH_REFS = 6
    PIN_HISTORY = 7
    LOAN_REQUEST = 8
    FINISH_TURN = 9
    DROP_HISTORY = 10
    DETACH_HISTORIES = 11
    RESET_TRANSIENT = 12
    DISCARD_PENDING = 13
    RESTORE = 14
    FINISH_RESTORE = 15
    DISABLE = 16
    LOOKUP = 17
    REFERENCES = 18
    IS_CONSERVATIVE = 21
    RECOVER_OWNER = 23
    EXTEND_OWNER = 24
    VALIDATE_HISTORY_PIN = 25
    TRANSFER_HISTORY_PIN = 26
    TRANSFER_HISTORY_BATCH = 27
    VALIDATE_HISTORY_BATCH = 28
    VALIDATE_RESTORE = 29


class CaptureCode(IntEnum):
    OK = 0
    INVALID = 1
    STALE = 2
    BUSY = 3
    FULL = 4
    CLOSED = 5
    OVERFLOW = 6
    FILE_FAILURE = 7
    SUBMISSION_REFUSED = 8
    CANCELLED = 9
    FLOW_FAILURE = 10
    PUBLICATION_REFUSED = 11
    INVARIANT = 12


class ReapCode(IntEnum):
    OK = 0
    FULL = 1
    CLOSED = 2
    LEDGER_REFUSED = 3
    SUBMISSION_REFUSED = 4
    CANCELLED = 5
    FLOW_FAILURE = 6
    INVARIANT = 7
    FILE_FAILURE = 8


class WorkExtent(IntEnum):
    NOT_SUBMITTED = 0
    COMPLETED = 1
    CANCELLED = 2


class FileCode(IntEnum):
    OK = 0
    INVALID = 1
    SYSTEM = 2
    CRYPTO = 3
    OVERFLOW = 4


class FileStage(IntEnum):
    NONE = 0
    DIRECTORY = 1
    IDENTITY = 2
    OPEN = 3
    DIGEST = 4
    WRITE = 5
    MODE = 6
    SYNC_FILE = 7
    CLOSE_FILE = 8
    PUBLISH = 9
    REMOVE_PENDING = 10
    SYNC_DIRECTORY = 11
    UNLINK = 12
    SCAN = 13
    CLOSE_DIRECTORY = 14
    SOURCE_OPEN = 15
    SOURCE_RANGE = 16
    SOURCE_READ = 17
    SOURCE_CLOSE = 18
    PREVIEW_OPEN = 19
    PREVIEW_READ = 20
    PREVIEW_SIZE = 21
    PREVIEW_CLOSE = 22


class CaptureOp(IntEnum):
    APPEND = 1
    FINALIZE = 2
    ABANDON = 3
    APPEND_STREAMS = 4


class NativeSnapshotError(RuntimeError):
    def __init__(self, operation: str, code: SnapshotCode) -> None:
        super().__init__(f"native snapshot {operation} refused: {code.name.lower()}")
        self.code = code
        self.operation = operation


RefValue = tuple[str, str, str, int, str, str]
OwnerValue = tuple[int, str, str]
FileFailureValue = tuple[int, int, int, int]
RemovalValue = tuple[int, str, bool, FileFailureValue]
ReapValue = tuple[int, int, int, int, int | None, tuple[RemovalValue, ...]]
PreviewValue = tuple[int, int, int, int, int | None, FileFailureValue, tuple[str, str, bool] | None, bool]
SweepValue = tuple[int, int, int, int, int | None, FileFailureValue, int, tuple[tuple[str, FileFailureValue], ...]]
StreamValue = tuple[str, str, int, int]
CapturePayload = bytes | tuple[StreamValue, ...] | None
CaptureValue = tuple[int, int, bool, bool, int, FileFailureValue, int, int, int | None, RefValue | None]


@dataclass(frozen=True, slots=True)
class CaptureReceipt:
    code: CaptureCode
    number: int
    active: bool
    physical_published: bool
    extent: WorkExtent
    file_code: FileCode
    stage: FileStage
    system_error: int
    cleanup_error: int
    backend_status: int
    publication: SnapshotCode
    flow_failure: int | None
    reference: ResultSnapshotRef | None

    @classmethod
    def from_value(cls, value: CaptureValue) -> CaptureReceipt:
        code, number, active, published, extent, failure, backend, publication, flow, reference = value
        file_code, stage, system, cleanup = failure
        return cls(CaptureCode(code), number, active, published, WorkExtent(extent),
                   FileCode(file_code), FileStage(stage), system, cleanup, backend,
                   SnapshotCode(publication), flow, ResultSnapshotRef(*reference) if reference is not None else None)


class NativeCaptureError(OSError):
    def __init__(self, operation: str, receipt: CaptureReceipt):
        self.receipt = receipt
        self.operation = operation
        super().__init__(receipt.system_error or errno.EIO,
                         f"native snapshot {operation} refused: {receipt.code.name.lower()}; "
                         f"extent={receipt.extent.name.lower()}; file={receipt.file_code.name.lower()}/"
                         f"{receipt.stage.name.lower()}; cleanup={receipt.cleanup_error}; "
                         f"backend={receipt.backend_status}; flow={receipt.flow_failure}; "
                         f"publication={receipt.publication.name.lower()}; "
                         f"physical_published={receipt.physical_published}")


def _require_capture(operation: str, receipt: CaptureReceipt) -> None:
    if receipt.code is not CaptureCode.OK:
        raise NativeCaptureError(operation, receipt)



class SnapshotBinding(Protocol):
    def result_snapshot_create(self, root: str) -> tuple[int, int | None]: ...
    def result_snapshot_retire(self, ledger: int) -> tuple[int, bool | None]: ...
    def result_snapshot_apply(self, ledger: int, command: tuple[int, object]) -> tuple[int, int, Any]: ...
    def result_snapshot_capture_begin(self, ledger: int, request: tuple[tuple[str, str], str]) -> CaptureValue: ...
    def result_snapshot_capture_apply(self, number: int, command: tuple[int, CapturePayload]) -> CaptureValue: ...
    def result_snapshot_reap(self, ledger: int) -> ReapValue: ...
    def result_snapshot_sweep(self, ledger: int) -> SweepValue: ...
    def result_snapshot_preview(self, ledger: int, request: tuple[RefValue, int]) -> PreviewValue: ...


class SnapshotModule(Protocol):
    EXECUTION_SNAPSHOT_ENABLED: int
    EXECUTION_SNAPSHOT_RESTORE_CONTRACT: int
    EXECUTION_SNAPSHOT_CAPTURE_ENABLED: int
    EXECUTION_SNAPSHOT_REAP_ENABLED: int
    EXECUTION_SNAPSHOT_SWEEP_ENABLED: int
    EXECUTION_SNAPSHOT_PREVIEW_ENABLED: int
    HISTORY_REFERENCE_TURN_ID_ENABLED: int
    HISTORY_REFERENCE_BATCH_ENABLED: int


def _status(operation: str, value: int) -> None:
    code = SnapshotCode(value)
    if code is not SnapshotCode.OK:
        raise NativeSnapshotError(operation, code)


def _ref(ref: ResultSnapshotRef) -> RefValue:
    return (ref.snapshot_id, ref.path, ref.digest, ref.size_bytes, ref.origin_call_id, ref.coverage)


def _owner(owner: SnapshotOwner | str) -> OwnerValue:
    if isinstance(owner, str):
        owner = SnapshotOwner(SnapshotOwnerKind.NAMED, owner)
    return int(owner.kind), owner.scope, owner.turn


class NativeResultSnapshotStore(SnapshotFileEffects):
    """The only lifetime authority is the native ledger.

    The registration lock protects Python listener installation/detachment,
    not file retention. FF capture jobs and retirement effects exclusively
    own their file resources; the Python facade never receives unlink tickets.
    """
    def __init__(self, binding: SnapshotBinding, runtime_root: Path | None = None, *, reference_turn_id: bool = False,
                 reference_batch: bool = False) -> None:
        super().__init__(runtime_root)
        self._binding = binding
        self._reference_turn_id = reference_turn_id
        self._reference_batch = reference_batch and reference_turn_id
        self._histories: dict[int, tuple[HistoryReadPort, str, HistoryListener]] = {}
        self._history_lock = threading.RLock()
        self._reclamation_error = False
        while True:
            code, number = binding.result_snapshot_create(str(self.root.resolve()))
            if code != SnapshotCode.FULL:
                break
            time.sleep(.001)
        _status("create", code)
        if not number:
            raise RuntimeError("native snapshot create missing ledger")
        self._number = number

    def _call(self, op: SnapshotOp, payload: object = None, *, variant: int = 1) -> Any:
        # FULL is a pre-admission refusal, never an uncertain operation.
        # Settlements and conservative disable must not be abandoned on it.
        while True:
            code, tag, value = self._binding.result_snapshot_apply(self._number, (int(op), payload))
            if code != SnapshotCode.FULL:
                break
            time.sleep(.001)
        _status(op.name.lower(), code)
        if tag != variant or (variant == 1 and not isinstance(value, bool)):
            raise RuntimeError(f"native snapshot {op.name.lower()} receipt mismatch")
        return value

    def _write(self, op: SnapshotOp, payload: object = None) -> None:
        if self._call(op, payload) is not True:
            raise RuntimeError(f"native snapshot {op.name.lower()} missing commit receipt")

    def _refs(self, refs: Iterable[ResultSnapshotRef]) -> tuple[RefValue, ...]:
        result = []
        for ref in refs:
            self.validate_reference(ref)
            result.append(_ref(ref))
        return tuple(result)

    def _capture_apply(self, number: int, op: CaptureOp, data: CapturePayload = None) -> CaptureReceipt:
        while True:
            reply = CaptureReceipt.from_value(self._binding.result_snapshot_capture_apply(number, (int(op), data)))
            if reply.code is not CaptureCode.FULL:
                return reply
            # This is a pre-admission refusal of the command, not a
            # physical write retry. The capture still owns its file.
            time.sleep(.001)

    def capture_chunks(self, chunks: Iterable[bytes], *, call_id: str, lifetime: str, coverage: str = "unknown") -> ResultSnapshotRef:
        operations = ((CaptureOp.APPEND, chunk if isinstance(chunk, bytes) else memoryview(chunk).tobytes()) for chunk in chunks)
        return self._capture(operations, call_id=call_id, lifetime=lifetime, coverage=coverage)

    def capture_streams(self, streams: Iterable[SnapshotStream], *, call_id: str, lifetime: str) -> ResultSnapshotRef:
        ranges = tuple((label, os.fspath(path), start, end) for label, path, start, end in streams)
        return self._capture(((CaptureOp.APPEND_STREAMS, ranges),), call_id=call_id, lifetime=lifetime,
                             coverage="captured stdout/stderr byte ranges")

    def _capture(self, operations: Iterable[tuple[CaptureOp, CapturePayload]], *, call_id: str, lifetime: str, coverage: str) -> ResultSnapshotRef:
        reply = CaptureReceipt.from_value(self._binding.result_snapshot_capture_begin(self._number, ((lifetime, call_id), coverage)))
        _require_capture("begin", reply)
        number, active = reply.number, reply.active
        if not number or not active:
            raise RuntimeError("native snapshot begin missing active capture receipt")
        try:
            # Stream bounded byte chunks. Only C++ holds the file descriptor
            # and digest; the generator never gains write or publish access.
            for operation, data in operations:
                reply = self._capture_apply(number, operation, data)
                active = reply.active
                _require_capture("append", reply)
                if not active:
                    raise RuntimeError("native snapshot append missing active capture receipt")
            reply = self._capture_apply(number, CaptureOp.FINALIZE)
            active = reply.active
            _require_capture("finalize", reply)
            if active or not reply.physical_published or reply.reference is None:
                raise RuntimeError("native snapshot finalize missing publication receipt")
            return reply.reference
        except BaseException as original:
            if active:
                try:
                    abandoned = self._capture_apply(number, CaptureOp.ABANDON)
                    _require_capture("abandon", abandoned)
                    if abandoned.active:
                        raise RuntimeError("native snapshot abandon did not terminate")
                except BaseException as cleanup:
                    # Preserve both the original failure and the exact
                    # cleanup refusal; do not claim an aborted file.
                    raise original from cleanup
            raise

    def preview(self, ref: ResultSnapshotRef, budget: int = 1000) -> str:
        while True:
            code, authority, extent, backend, flow, details, value, needs_reap = self._binding.result_snapshot_preview(
                self._number, (_ref(ref), max(0, int(budget))))
            status = ReapCode(code)
            if status is not ReapCode.FULL:
                break
            time.sleep(.001)
        try:
            if status is not ReapCode.OK:
                file_code, stage, system, cleanup = details
                raise OSError(system or errno.EIO, f"native snapshot preview refused: {status.name.lower()}; "
                              f"authority={SnapshotCode(authority).name.lower()}; extent={WorkExtent(extent).name.lower()}; "
                              f"file={FileCode(file_code).name.lower()}/{FileStage(stage).name.lower()}; "
                              f"cleanup={cleanup}; backend={backend}; flow={flow}")
            if value is None:
                raise RuntimeError("native snapshot preview missing read receipt")
            head, tail, omitted = value
            text = head + OMISSION_MARKER + tail if omitted else head
        except BaseException as original:
            if needs_reap:
                try:
                    self.reap()
                except BaseException as cleanup:
                    raise original from cleanup
            raise
        if needs_reap:
            self.reap()
        return text

    def lookup_path(self, path: str | os.PathLike[str]) -> ResultSnapshotRef | None:
        value = self._call(SnapshotOp.LOOKUP, str(Path(path).expanduser().resolve()), variant=2)
        return ResultSnapshotRef(*value) if value is not None else None

    def references(self) -> tuple[ResultSnapshotRef, ...]:
        values: Iterable[RefValue] = self._call(SnapshotOp.REFERENCES, variant=3)
        return tuple(ResultSnapshotRef(*value) for value in values)

    def own(self, owner: SnapshotOwner | str, refs: Iterable[ResultSnapshotRef]) -> None:
        self._write(SnapshotOp.OWN, (_owner(owner), self._refs(refs)))

    def recover_owner(self, owner: SnapshotOwner, refs: Iterable[ResultSnapshotRef]) -> None:
        self._write(SnapshotOp.RECOVER_OWNER, (_owner(owner), self._refs(refs)))

    def extend_owner(self, owner: SnapshotOwner, refs: Iterable[ResultSnapshotRef]) -> None:
        self._write(SnapshotOp.EXTEND_OWNER, (_owner(owner), self._refs(refs)))

    def release(self, owner: SnapshotOwner | str) -> None:
        self._write(SnapshotOp.RELEASE, _owner(owner))
        self.reap()

    def retain_delivery(self, refs: Iterable[ResultSnapshotRef], *, lifetime: str, call_id: str) -> None:
        self._write(SnapshotOp.RETAIN, ((lifetime, call_id), self._refs(refs)))

    def finish_delivery(self, *, lifetime: str, call_id: str) -> None:
        self._write(SnapshotOp.FINISH_DELIVERY, (lifetime, call_id))
        self.reap()

    def finish_references(self, refs: Iterable[ResultSnapshotRef]) -> None:
        self._write(SnapshotOp.FINISH_REFS, tuple(ref.snapshot_id for ref in refs))
        self.reap()

    def bind_history(self, history: HistoryReadPort) -> None:
        key = id(history)
        with self._history_lock:
            if key in self._histories:
                return
            scope = uuid4().hex

            def validate_values(refs: tuple[ResultSnapshotRef, ...]) -> None:
                for ref in refs:
                    self.validate_reference(ref)

            def validate_references(_turn_id: str, facts: NativeHistoryReferenceFacts) -> None:
                if not facts.canonical:
                    validate_values(facts.materialize())
                    return
                try:
                    self._write(SnapshotOp.VALIDATE_HISTORY_PIN, facts.pin)
                except NativeSnapshotError as exc:
                    if exc.code == SnapshotCode.INVALID:
                        raise ValueError("invalid result snapshot path") from exc
                    raise

            def validate(turns: tuple[L1TurnIR, ...]) -> None:
                for turn in turns:
                    validate_values(turn_snapshot_refs(turn))

            def apply_transfer(op: SnapshotOp, read_payload: Callable[[], object]) -> None:
                with self._history_lock:
                    if key not in self._histories or self._histories[key][1] != scope:
                        return
                    try:
                        self._write(op, read_payload())
                    except Exception:
                        # Post-publish notification cannot roll the history
                        # back. No further claims after a missed transfer.
                        try:
                            self._write(SnapshotOp.DISABLE)
                        except Exception:
                            # An unavailable owner cannot safely serve this
                            # bridge again. Preserve this failure separately
                            # from the ledger's normal conservative state.
                            self._reclamation_error = True
                            with suppress(Exception):
                                LOG.exception("Snapshot owner could not acknowledge reclamation disable")
                        with suppress(Exception):
                            LOG.exception("History snapshot retention failed; reclamation disabled for this store lifetime")
                        return
                    try:
                        self.reap()
                    except Exception:
                        with suppress(Exception):
                            LOG.exception("History snapshot cleanup failed after ownership transfer")

            def apply_change(old_ids: tuple[str, ...],
                             read_records: Callable[[], tuple[tuple[str, tuple[ResultSnapshotRef, ...]], ...]]) -> None:
                def payload() -> object:
                    records = read_records()
                    successors = tuple(
                        ((int(SnapshotOwnerKind.HISTORY), scope, turn_id),
                         tuple(_ref(ref) for ref in refs))
                        for turn_id, refs in records
                    )
                    kept = {turn_id for turn_id, _ in records}
                    retire = tuple((int(SnapshotOwnerKind.HISTORY), scope, turn_id)
                                   for turn_id in old_ids if turn_id not in kept)
                    return successors, retire
                apply_transfer(SnapshotOp.TRANSFER, payload)

            def changed_references(turn_id: str, facts: NativeHistoryReferenceFacts) -> None:
                if facts.canonical:
                    apply_transfer(SnapshotOp.TRANSFER_HISTORY_PIN,
                                   lambda: (scope, facts.pin) if self._reference_turn_id else (scope, turn_id, facts.pin))
                else:
                    apply_change((turn_id,), lambda: ((turn_id, facts.materialize()),))

            def validate_replacement(facts: NativeHistoryReplacementFacts) -> None:
                if all(value.canonical for _, value in facts.successors):
                    try:
                        self._write(SnapshotOp.VALIDATE_HISTORY_BATCH, tuple(value.pin for _, value in facts.successors))
                    except NativeSnapshotError as exc:
                        if exc.code == SnapshotCode.INVALID:
                            raise ValueError("invalid result snapshot path") from exc
                        raise
                    return
                for turn_id, value in facts.successors:
                    validate_references(turn_id, value)

            def changed_replacement(facts: NativeHistoryReplacementFacts) -> None:
                if all(value.canonical for _, value in facts.successors):
                    apply_transfer(SnapshotOp.TRANSFER_HISTORY_BATCH,
                        lambda: (scope, tuple(value.pin for _, value in facts.successors), facts.retired))
                else:
                    # Previously admitted legacy metadata is an explicit
                    # compatibility reader, not a retry after native refusal.
                    apply_change(facts.retired, lambda: tuple((identity, value.materialize()) for identity, value in facts.successors))

            def changed(old: tuple[L1TurnIR, ...], new: tuple[L1TurnIR, ...]) -> None:
                apply_change(tuple(turn.turn_id for turn in old),
                             lambda: tuple((turn.turn_id, turn_snapshot_refs(turn)) for turn in new))

            capture = (history.capture_snapshot_references
                       if self._reference_batch and isinstance(history, SnapshotReferenceSource) else None)
            initial = capture() if capture is not None else None
            if initial is None:
                validate(history.turns)
            else:
                validate_replacement(initial.facts)
                initial.check_current()
            if self._reference_batch:
                history.add_change_listener(changed, validate=validate,
                    validate_references=validate_references, changed_references=changed_references,
                    validate_replacement_references=validate_replacement, changed_replacement_references=changed_replacement)
            else:
                history.add_change_listener(changed, validate=validate,
                                            validate_references=validate_references,
                                            changed_references=changed_references)
            self._histories[key] = (history, scope, changed)
            if initial is None:
                changed((), history.turns)
            else:
                changed_replacement(initial.facts)

    def pin_history_request(self, history: HistoryReadPort, turn_id: str) -> None:
        with self._history_lock:
            self.bind_history(history)
            _, scope, _ = self._histories[id(history)]
            self._write(SnapshotOp.PIN_HISTORY, (scope, turn_id))
        self.reap()

    def lease_request(self, turn_id: str) -> SnapshotOwner:
        kind, scope, turn = self._call(SnapshotOp.LOAN_REQUEST, turn_id, variant=4)
        return SnapshotOwner(SnapshotOwnerKind(kind), scope, turn)

    def finish_turn(self, turn_id: str) -> None:
        self._write(SnapshotOp.FINISH_TURN, turn_id)
        self.reap()

    def unbind_history(self, history: HistoryReadPort) -> None:
        with self._history_lock:
            item = self._histories.get(id(history))
            if item is not None:
                _, scope, listener = item
                self._write(SnapshotOp.DROP_HISTORY, scope)
                history.remove_change_listener(listener)
                del self._histories[id(history)]
        self.reap()

    def detach_histories(self) -> None:
        with self._history_lock:
            self._write(SnapshotOp.DETACH_HISTORIES)
            for history, _, listener in self._histories.values():
                history.remove_change_listener(listener)
            self._histories.clear()

    def reset_transient(self) -> None:
        self._write(SnapshotOp.RESET_TRANSIENT)
        self.reap()

    def discard_pending(self) -> None:
        self._write(SnapshotOp.DISCARD_PENDING)
        self.reap()

    @contextmanager
    def pin(self, refs: Iterable[ResultSnapshotRef]) -> Iterator[None]:
        owner = self.new_owner()
        self.own(owner, refs)
        try:
            yield
        finally:
            self.release(owner)

    def reap(self) -> None:
        if self._reclamation_error:
            raise RuntimeError("snapshot owner reclamation receipt is uncertain")
        while True:
            code, authority, extent, backend, flow, removals = self._binding.result_snapshot_reap(self._number)
            status = ReapCode(code)
            if status is not ReapCode.FULL:
                break
            time.sleep(.001)
        for _, identity, attempted, details in removals:
            file_code, stage, system, cleanup = details
            if attempted and FileCode(file_code) is not FileCode.OK:
                LOG.error("Could not retire result snapshot %s: %s/%s; errno=%d cleanup=%d",
                          identity, FileCode(file_code).name.lower(), FileStage(stage).name.lower(), system, cleanup)
        if status is not ReapCode.OK:
            raise OSError(errno.EIO, f"native snapshot reap refused: {status.name.lower()}; "
                          f"authority={SnapshotCode(authority).name.lower()}; "
                          f"extent={WorkExtent(extent).name.lower()}; backend={backend}; flow={flow}")

    def snapshot_state(self) -> dict[str, Any]:
        return {"refs": [ref.to_dict() for ref in self.references()]}

    def validate_restore_references(self, refs: Iterable[ResultSnapshotRef]) -> None:
        try:
            self._write(SnapshotOp.VALIDATE_RESTORE, tuple(_ref(ref) for ref in refs))
        except NativeSnapshotError as exc:
            if exc.code == SnapshotCode.INVALID:
                raise ValueError("invalid result snapshot path") from exc
            raise

    def restore_refs(self, payload: Mapping[str, Any]) -> None:
        refs = tuple(_ref(ResultSnapshotRef.from_dict(item)) for item in payload.get("refs", ()))
        try:
            self._write(SnapshotOp.RESTORE, refs)
        except NativeSnapshotError as exc:
            if exc.code == SnapshotCode.INVALID:
                raise ValueError("invalid result snapshot path") from exc
            raise

    def finish_restore(self) -> None:
        # The coordinator also externally fences history publication.
        # Native sweep independently refuses live captures, retiring
        # identities and any competing ledger mutation until exact join.
        self._write(SnapshotOp.FINISH_RESTORE)
        self.reap()
        while True:
            code, authority, extent, backend, flow, failure, removed, failures = self._binding.result_snapshot_sweep(self._number)
            status = ReapCode(code)
            if status is not ReapCode.FULL:
                break
            time.sleep(.001)
        for name, (file_code, stage, system, cleanup) in failures:
            LOG.error("Could not remove orphan snapshot %s: %s/%s; errno=%d cleanup=%d",
                      name, FileCode(file_code).name.lower(), FileStage(stage).name.lower(), system, cleanup)
        if status is not ReapCode.OK:
            file_code, stage, system, cleanup = failure
            raise OSError(system or errno.EIO, f"native snapshot orphan sweep refused: {status.name.lower()}; "
                          f"authority={SnapshotCode(authority).name.lower()}; extent={WorkExtent(extent).name.lower()}; "
                          f"file={FileCode(file_code).name.lower()}/{FileStage(stage).name.lower()}; "
                          f"cleanup={cleanup}; backend={backend}; flow={flow}; removed={removed}")

    def close(self) -> None:
        while True:
            code, result = self._binding.result_snapshot_retire(self._number)
            if code != SnapshotCode.FULL:
                break
            time.sleep(.001)
        _status("retire", code)
        if result is not True:
            raise RuntimeError("native snapshot retire receipt mismatch")
        with self._history_lock:
            for history, _, listener in self._histories.values():
                history.remove_change_listener(listener)
            self._histories.clear()


def native_snapshot_factory(module: object, gate: NativeLifecycleGate) -> SnapshotStoreFactory:
    capability = cast(SnapshotModule, module)
    try:
        enabled = (capability.EXECUTION_SNAPSHOT_ENABLED == 1 and
                   capability.EXECUTION_SNAPSHOT_RESTORE_CONTRACT == 2 and
                   capability.EXECUTION_SNAPSHOT_CAPTURE_ENABLED == 1 and
                   capability.EXECUTION_SNAPSHOT_REAP_ENABLED == 1 and
                   capability.EXECUTION_SNAPSHOT_SWEEP_ENABLED == 1 and
                   capability.EXECUTION_SNAPSHOT_PREVIEW_ENABLED == 1)
    except AttributeError as exc:
        raise RuntimeError("native snapshot owner requires snapshot contract v2 with I/O") from exc
    if enabled != 1:
        raise RuntimeError("native snapshot owner requires snapshot contract v2 with I/O")
    try:
        reference_turn_id = capability.HISTORY_REFERENCE_TURN_ID_ENABLED == 1
    except AttributeError:
        reference_turn_id = False
    try:
        reference_batch = capability.HISTORY_REFERENCE_BATCH_ENABLED == 1
    except AttributeError:
        reference_batch = False
    binding = cast(SnapshotBinding, gate.native_transport)
    return lambda root: NativeResultSnapshotStore(binding, root, reference_turn_id=reference_turn_id, reference_batch=reference_batch)
