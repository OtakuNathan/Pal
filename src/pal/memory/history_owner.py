"""One selected cut and compact-lane owner; L1 payload is a separate contract."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from typing import Callable, Protocol, TypeAlias, cast

from pal.memory.history_contracts import CompactPhase, CompactRunState, CutPosition, HistoryCheckpointFacts, HistoryRootError


@dataclass(frozen=True)
class HistoryOwnerState:
    incarnation: str
    cut: CutPosition
    left_generation: int


class OwnerChangeKind(IntEnum):
    PROMOTE = 1
    INSTALL = 2
    RESET = 3
    RESTORE = 4


class OwnerStatus(IntEnum):
    OK = 0
    INVALID = 1
    STALE = 2
    BUSY = 3
    EXHAUSTED = 4
    WRONG_TICKET = 5
    WRONG_OWNER = 6
    DUPLICATE_RUN = 7
    TERMINAL_RUN = 8
    CANDIDATE_CONFLICT = 9


class HistoryOwnerError(HistoryRootError):
    def __init__(self, operation: str, status: OwnerStatus) -> None:
        super().__init__(f"history owner {operation} refused: {status.name.lower()}",
                         operation=operation, status=status.name.lower())
        self.status = status


class HistoryOwnerPort(Protocol):
    def read(self) -> HistoryOwnerState: ...
    def checkpoint_stamp(self) -> StampTuple: ...
    def checkpoint_facts(self) -> HistoryCheckpointFacts: ...
    def prepare(self, kind: OwnerChangeKind, expected: HistoryOwnerState,
                replacement: HistoryOwnerState, *, run_id: str = "", candidate_id: str = "") -> int: ...
    def open_run(self, run_id: str, expected: HistoryOwnerState) -> None: ...
    def read_run(self, run_id: str) -> CompactRunState: ...
    def ready_run(self, run_id: str, candidate_id: str) -> None: ...
    def close_run(self, run_id: str, *, cancelled: bool) -> None: ...
    def check_publish(self, ticket: int) -> None: ...
    def publish(self, ticket: int) -> CompactRunState | None: ...
    def abort(self, ticket: int) -> None: ...


HistoryOwnerFactory = Callable[[HistoryOwnerState], HistoryOwnerPort]


class PythonHistoryOwner:
    """Legacy owner; only one backend is selected per HistoryRoot."""

    def __init__(self, initial: HistoryOwnerState) -> None:
        self._state = initial
        self._pending: tuple[int, HistoryOwnerState, OwnerChangeKind, str] | None = None
        self._next = 1
        self._runs: dict[str, CompactRunState] = {}
        self._active = ""

    def read(self) -> HistoryOwnerState:
        return self._state

    def checkpoint_stamp(self) -> StampTuple:
        return _stamp(self._state)

    def checkpoint_facts(self) -> HistoryCheckpointFacts:
        abandoned = None
        if self._active:
            abandoned = self._active, self._runs[self._active].phase.value
        return _stamp(self._state), abandoned

    def open_run(self, run_id: str, expected: HistoryOwnerState) -> None:
        if self._state != expected:
            raise HistoryOwnerError("open_run", OwnerStatus.STALE)
        if not run_id.strip() or "\0" in run_id:
            raise HistoryOwnerError("open_run", OwnerStatus.INVALID)
        if run_id in self._runs:
            raise HistoryOwnerError("open_run", OwnerStatus.DUPLICATE_RUN)
        if self._active or self._pending is not None:
            raise HistoryOwnerError("open_run", OwnerStatus.BUSY)
        self._runs[run_id] = CompactRunState(CompactPhase.RUNNING)
        self._active = run_id

    def read_run(self, run_id: str) -> CompactRunState:
        run = self._runs.get(run_id)
        if run is None:
            raise HistoryOwnerError("read_run", OwnerStatus.STALE)
        return run

    def _live(self, run_id: str, operation: str) -> CompactRunState:
        run = self.read_run(run_id)
        if self._active != run_id:
            raise HistoryOwnerError(operation, OwnerStatus.TERMINAL_RUN)
        return run

    def ready_run(self, run_id: str, candidate_id: str) -> None:
        run = self._live(run_id, "ready_run")
        if run.phase is not CompactPhase.RUNNING:
            raise HistoryOwnerError("ready_run", OwnerStatus.CANDIDATE_CONFLICT)
        self._runs[run_id] = CompactRunState(CompactPhase.READY, candidate_id)

    def close_run(self, run_id: str, *, cancelled: bool) -> None:
        run = self._live(run_id, "close_run")
        phase = CompactPhase.CANCELLED if cancelled else CompactPhase.FAILED
        self._runs[run_id] = CompactRunState(phase, run.candidate_id)
        self._active = ""

    def prepare(self, kind: OwnerChangeKind, expected: HistoryOwnerState,
                replacement: HistoryOwnerState, *, run_id: str = "", candidate_id: str = "") -> int:
        if self._pending is not None:
            raise HistoryOwnerError("prepare", OwnerStatus.BUSY)
        if self._state != expected:
            raise HistoryOwnerError("prepare", OwnerStatus.STALE)
        if kind is OwnerChangeKind.INSTALL:
            run = self._live(run_id, "prepare")
            if run.phase is not CompactPhase.READY:
                raise HistoryOwnerError("prepare", OwnerStatus.INVALID)
            if run.candidate_id != candidate_id:
                raise HistoryOwnerError("prepare", OwnerStatus.CANDIDATE_CONFLICT)
        elif self._active and kind is not OwnerChangeKind.RESET:
            raise HistoryOwnerError("prepare", OwnerStatus.BUSY)
        # Legacy HistoryRoot supplies already validated metadata transitions.
        ticket = self._next
        self._next += 1
        self._pending = (ticket, replacement, kind, run_id)
        return ticket

    def _checked_pending(self, ticket: int) -> tuple[int, HistoryOwnerState, OwnerChangeKind, str]:
        pending = self._pending
        if pending is None or pending[0] != ticket:
            raise HistoryOwnerError("publish", OwnerStatus.WRONG_TICKET)
        if pending[2] is OwnerChangeKind.INSTALL and self._active != pending[3]:
            raise HistoryOwnerError("publish", OwnerStatus.TERMINAL_RUN)
        return pending

    def check_publish(self, ticket: int) -> None:
        self._checked_pending(ticket)

    def publish(self, ticket: int) -> CompactRunState | None:
        _, replacement, kind, run_id = self._checked_pending(ticket)
        reset_run = None
        if kind is OwnerChangeKind.INSTALL:
            run = self._runs[run_id]
            self._runs[run_id] = CompactRunState(CompactPhase.COMMITTED, run.candidate_id,
                                                 replacement.cut.revision)
            self._active = ""
        elif kind is OwnerChangeKind.RESET:
            if self._active:
                run = self._runs[self._active]
                reset_run = CompactRunState(CompactPhase.CANCELLED, run.candidate_id)
            self._active = ""
            self._runs.clear()
        self._state = replacement
        self._pending = None
        return reset_run

    def abort(self, ticket: int) -> None:
        if self._pending is None or self._pending[0] != ticket:
            raise HistoryOwnerError("abort", OwnerStatus.WRONG_TICKET)
        self._pending = None


class OwnerReservation:
    """A caller receipt, not another writer. Abort unless explicitly published."""

    def __init__(self, owner: HistoryOwnerPort, kind: OwnerChangeKind,
                 expected: HistoryOwnerState, replacement: HistoryOwnerState, *,
                 run_id: str = "", candidate_id: str = "") -> None:
        self._owner = owner
        self._ticket = owner.prepare(kind, expected, replacement, run_id=run_id, candidate_id=candidate_id)
        self._published = False

    def __enter__(self) -> OwnerReservation:
        return self

    def check_publish(self) -> None:
        self._owner.check_publish(self._ticket)

    def publish(self) -> CompactRunState | None:
        result = self._owner.publish(self._ticket)
        self._published = True
        return result

    def __exit__(self, exc_type, exc, traceback) -> None:
        if not self._published:
            self._owner.abort(self._ticket)


StampTuple: TypeAlias = tuple[str, str, int, int, int, int]
RunTuple: TypeAlias = tuple[int, str, int]


class NativeHistoryBinding(Protocol):
    def read(self) -> tuple[int, StampTuple | None]: ...
    def checkpoint_facts(self) -> tuple[int, StampTuple | None, tuple[str, int] | None]: ...
    def prepare(self, kind: int, expected: StampTuple, replacement: StampTuple) -> tuple[int, int]: ...
    def prepare_install(self, expected: StampTuple, replacement: StampTuple, run_id: str, candidate_id: str) -> tuple[int, int]: ...
    def open_run(self, run_id: str, expected: StampTuple) -> int: ...
    def read_run(self, run_id: str) -> tuple[int, RunTuple | None]: ...
    def ready_run(self, run_id: str, candidate_id: str) -> int: ...
    def close_run(self, run_id: str, cancelled: bool) -> int: ...
    def check_publish(self, ticket: int) -> int: ...
    def publish(self, ticket: int) -> tuple[int, RunTuple | None]: ...
    def abort(self, ticket: int) -> int: ...


class NativeHistoryModule(Protocol):
    HISTORY_CUT_ENABLED: int
    HISTORY_CUT_CHECKPOINT_ENABLED: int
    HISTORY_RUN_ENABLED: int
    HistoryCut: Callable[[StampTuple], NativeHistoryBinding]


def _stamp(state: HistoryOwnerState) -> StampTuple:
    cut = state.cut
    return (state.incarnation, cut.cut_id, cut.turn_count, cut.intra_messages,
            cut.revision, state.left_generation)


def _decode_stamp(stamp: StampTuple) -> HistoryOwnerState:
    incarnation, cut_id, whole, intra, revision, generation = stamp
    return HistoryOwnerState(incarnation, CutPosition(whole, intra, revision, cut_id), generation)


def _check(operation: str, status: int) -> None:
    try:
        outcome = OwnerStatus(status)
    except ValueError as exc:
        raise HistoryRootError("unknown native history owner receipt", operation=operation, status=status) from exc
    if outcome is not OwnerStatus.OK:
        raise HistoryOwnerError(operation, outcome)


_RUN_PHASES = {
    1: CompactPhase.RUNNING, 2: CompactPhase.READY, 3: CompactPhase.COMMITTED,
    4: CompactPhase.CANCELLED, 5: CompactPhase.FAILED,
}


def _decode_run(receipt: RunTuple) -> CompactRunState:
    phase_code, candidate_id, revision = receipt
    phase = _RUN_PHASES.get(phase_code)
    if phase is None:
        raise HistoryRootError("unknown native compact phase", phase=phase_code)
    return CompactRunState(phase, candidate_id, revision if phase is CompactPhase.COMMITTED else None)


class NativeHistoryOwner:
    """Typed owner-local Portal binding; no Python copy of current metadata."""

    def __init__(self, constructor: Callable[[StampTuple], NativeHistoryBinding], initial: HistoryOwnerState) -> None:
        self._native = constructor(_stamp(initial))
        # Invalid construction returns a typed receipt, never a live empty root.
        self.read()

    def checkpoint_stamp(self) -> StampTuple:
        status, stamp = self._native.read()
        _check("read", status)
        if stamp is None:
            raise HistoryRootError("native history owner returned no stamp")
        return stamp

    def checkpoint_facts(self) -> HistoryCheckpointFacts:
        status, stamp, run = self._native.checkpoint_facts()
        _check("checkpoint_facts", status)
        if stamp is None:
            raise HistoryRootError("native history checkpoint omitted its committed stamp")
        if run is None:
            return stamp, None
        run_id, phase_code = run
        phase = _RUN_PHASES.get(phase_code)
        if not run_id or phase not in (CompactPhase.RUNNING, CompactPhase.READY):
            raise HistoryRootError("native history checkpoint returned an invalid active run")
        return stamp, (run_id, phase.value)

    def read(self) -> HistoryOwnerState:
        return _decode_stamp(self.checkpoint_stamp())

    def open_run(self, run_id: str, expected: HistoryOwnerState) -> None:
        _check("open_run", self._native.open_run(run_id, _stamp(expected)))

    def read_run(self, run_id: str) -> CompactRunState:
        status, run = self._native.read_run(run_id)
        _check("read_run", status)
        if run is None:
            raise HistoryRootError("native compact owner returned no run")
        return _decode_run(run)

    def ready_run(self, run_id: str, candidate_id: str) -> None:
        _check("ready_run", self._native.ready_run(run_id, candidate_id))

    def close_run(self, run_id: str, *, cancelled: bool) -> None:
        _check("close_run", self._native.close_run(run_id, cancelled))

    def prepare(self, kind: OwnerChangeKind, expected: HistoryOwnerState,
                replacement: HistoryOwnerState, *, run_id: str = "", candidate_id: str = "") -> int:
        if kind is OwnerChangeKind.INSTALL:
            status, ticket = self._native.prepare_install(_stamp(expected), _stamp(replacement), run_id, candidate_id)
        else:
            status, ticket = self._native.prepare(int(kind), _stamp(expected), _stamp(replacement))
        _check("prepare", status)
        if not isinstance(ticket, int) or ticket <= 0:
            raise HistoryRootError("native history owner returned no reservation")
        return ticket

    def check_publish(self, ticket: int) -> None:
        _check("check_publish", self._native.check_publish(ticket))

    def publish(self, ticket: int) -> CompactRunState | None:
        status, run = self._native.publish(ticket)
        _check("publish", status)
        return _decode_run(run) if run is not None else None

    def abort(self, ticket: int) -> None:
        _check("abort", self._native.abort(ticket))


def native_history_owner_factory(module: object) -> HistoryOwnerFactory:
    binding = cast(NativeHistoryModule, module)
    try:
        enabled = (binding.HISTORY_CUT_ENABLED == 1 and binding.HISTORY_RUN_ENABLED == 1
                   and binding.HISTORY_CUT_CHECKPOINT_ENABLED == 1)
    except AttributeError as exc:
        raise RuntimeError("native history cut pilot requires a history-enabled native wheel") from exc
    if not enabled:
        raise RuntimeError("native history cut pilot requires a history-enabled native wheel")
    try:
        constructor = binding.HistoryCut
    except AttributeError as exc:
        raise RuntimeError("native history cut feature has no typed constructor") from exc
    if not callable(constructor):
        raise RuntimeError("native history cut feature has no typed constructor")
    return lambda initial: NativeHistoryOwner(constructor, initial)
