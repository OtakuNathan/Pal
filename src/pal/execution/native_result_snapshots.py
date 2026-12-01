"""Typed FF-owned snapshot ledger; Python history callbacks are effects only."""
from __future__ import annotations

from contextlib import contextmanager, suppress
from enum import IntEnum
import os
from pathlib import Path
import threading
import time
from typing import Any, Callable, Iterable, Iterator, Mapping, Protocol, TYPE_CHECKING, cast
from uuid import uuid4

from pal.execution.result_snapshots import (
    LOG, SnapshotFileEffects, SnapshotOwner, SnapshotOwnerKind, SnapshotStoreFactory,
)
from pal.foundation.native_lifecycle_gate import NativeLifecycleGate
from pal.shared.result_snapshot import ResultSnapshotRef, turn_snapshot_refs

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
    CLAIM_REAP = 19
    SETTLE = 20
    IS_CONSERVATIVE = 21
    PUBLISH_CAPTURE = 22
    RECOVER_OWNER = 23
    EXTEND_OWNER = 24


class NativeSnapshotError(RuntimeError):
    def __init__(self, operation: str, code: SnapshotCode) -> None:
        super().__init__(f"native snapshot {operation} refused: {code.name.lower()}")
        self.code = code
        self.operation = operation


RefValue = tuple[str, str, str, int, str, str]
OwnerValue = tuple[int, str, str]
ClaimValue = tuple[int, RefValue]


class SnapshotBinding(Protocol):
    def result_snapshot_create(self, root: str) -> tuple[int, int | None]: ...
    def result_snapshot_retire(self, ledger: int) -> tuple[int, bool | None]: ...
    def result_snapshot_apply(self, ledger: int, command: tuple[int, object]) -> tuple[int, int, Any]: ...


class SnapshotModule(Protocol):
    EXECUTION_SNAPSHOT_ENABLED: int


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
    not file retention. Native retirement tickets are exclusive, single-use
    permissions for physical unlink outside that owner.
    """
    def __init__(self, binding: SnapshotBinding, runtime_root: Path | None = None) -> None:
        super().__init__(runtime_root)
        self._binding = binding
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

    def _publish_capture(self, ref: ResultSnapshotRef, *, lifetime: str, call_id: str) -> None:
        # Physical capture has finished. Publish a new identity, not a
        # retention of an unknown/stale identity.
        try:
            self._write(SnapshotOp.PUBLISH_CAPTURE, ((lifetime, call_id), self._refs((ref,))))
        except NativeSnapshotError as exc:
            # A typed refusal has not committed. Conflict may be an existing
            # identity, so don't delete it. Unknown outcomes keep the file.
            if exc.code in (SnapshotCode.INVALID, SnapshotCode.OVERFLOW, SnapshotCode.CLOSED):
                Path(ref.path).unlink(missing_ok=True)
            raise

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

            def validate(turns: tuple[L1TurnIR, ...]) -> None:
                for turn in turns:
                    for ref in turn_snapshot_refs(turn):
                        self.validate_reference(ref)

            def changed(old: tuple[L1TurnIR, ...], new: tuple[L1TurnIR, ...]) -> None:
                with self._history_lock:
                    if key not in self._histories or self._histories[key][1] != scope:
                        return
                    try:
                        successors = tuple(
                            ((int(SnapshotOwnerKind.HISTORY), scope, turn.turn_id),
                             tuple(_ref(ref) for ref in turn_snapshot_refs(turn)))
                            for turn in new
                        )
                        kept = {turn.turn_id for turn in new}
                        retire = tuple((int(SnapshotOwnerKind.HISTORY), scope, turn.turn_id)
                                       for turn in old if turn.turn_id not in kept)
                        self._write(SnapshotOp.TRANSFER, (successors, retire))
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

            validate(history.turns)
            history.add_change_listener(changed, validate=validate)
            self._histories[key] = (history, scope, changed)
            changed((), history.turns)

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
        claims: tuple[ClaimValue, ...] = self._call(SnapshotOp.CLAIM_REAP, variant=5)
        done = 0
        try:
            for ticket, value in claims:
                ref = ResultSnapshotRef(*value)
                removed = False
                try:
                    self.validate_reference(ref)
                    Path(ref.path).unlink(missing_ok=True)
                    removed = True
                except (OSError, ValueError):
                    LOG.exception("Could not retire result snapshot %s", ref.snapshot_id)
                except BaseException:
                    # Process control may arrive immediately after unlink.
                    # Probe the actual path before relinquishing its ticket.
                    removed = not Path(ref.path).exists()
                    raise
                finally:
                    # Do not retry an uncertain settlement as a different
                    # observation. Remaining unattempted tickets can retry.
                    done += 1
                    self._write(SnapshotOp.SETTLE, (ticket, ref.snapshot_id, removed))
        finally:
            # Process-control exits and failing log handlers must relinquish
            # unused tickets. A failed settle never authorizes another unlink.
            for ticket, value in claims[done:]:
                self._write(SnapshotOp.SETTLE, (ticket, value[0], False))

    def snapshot_state(self) -> dict[str, Any]:
        return {"refs": [ref.to_dict() for ref in self.references()]}

    def restore_refs(self, payload: Mapping[str, Any]) -> None:
        refs = self._refs(ResultSnapshotRef.from_dict(item) for item in payload.get("refs", ()))
        self._write(SnapshotOp.RESTORE, refs)

    def finish_restore(self) -> None:
        # Called under the exclusive runtime restore boundary, not alongside
        # capture. The ledger releases its restore owner before orphan scan.
        self._write(SnapshotOp.FINISH_RESTORE)
        self.reap()
        if self._call(SnapshotOp.IS_CONSERVATIVE) or not self.root.exists():
            return
        retained = {ref.snapshot_id for ref in self.references()}
        for path in self.root.iterdir():
            if (path.suffix not in {".txt", ".pending"} or path.stem in retained
                    or len(path.stem) != 32 or any(c not in "0123456789abcdef" for c in path.stem)):
                continue
            try:
                path.unlink()
            except OSError:
                LOG.exception("Could not remove orphan snapshot %s", path.name)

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
        enabled = capability.EXECUTION_SNAPSHOT_ENABLED
    except AttributeError as exc:
        raise RuntimeError("native snapshot pilot requires a snapshot-enabled extension") from exc
    if enabled != 1:
        raise RuntimeError("native snapshot pilot requires a snapshot-enabled extension")
    binding = cast(SnapshotBinding, gate.native_transport)
    return lambda root: NativeResultSnapshotStore(binding, root)
