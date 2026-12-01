"""One selected cut/incarnation owner; the L1 payload remains a separate contract."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from typing import Callable, Protocol, TypeAlias, cast

from pal.memory.history_contracts import CutPosition, HistoryRootError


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


class HistoryOwnerError(HistoryRootError):
    def __init__(self, operation: str, status: OwnerStatus) -> None:
        super().__init__(f"history owner {operation} refused: {status.name.lower()}",
                         operation=operation, status=status.name.lower())
        self.status = status


class HistoryOwnerPort(Protocol):
    def read(self) -> HistoryOwnerState: ...
    def prepare(self, kind: OwnerChangeKind, expected: HistoryOwnerState,
                replacement: HistoryOwnerState) -> int: ...
    def publish(self, ticket: int) -> None: ...
    def abort(self, ticket: int) -> None: ...


HistoryOwnerFactory = Callable[[HistoryOwnerState], HistoryOwnerPort]


class PythonHistoryOwner:
    """Legacy metadata writer; only one backend is selected per HistoryRoot."""

    def __init__(self, initial: HistoryOwnerState) -> None:
        self._state = initial
        self._pending: tuple[int, HistoryOwnerState] | None = None
        self._next = 1

    def read(self) -> HistoryOwnerState:
        return self._state

    def prepare(self, kind: OwnerChangeKind, expected: HistoryOwnerState,
                replacement: HistoryOwnerState) -> int:
        if self._pending is not None:
            raise HistoryOwnerError("prepare", OwnerStatus.BUSY)
        if self._state != expected:
            raise HistoryOwnerError("prepare", OwnerStatus.STALE)
        # Legacy HistoryRoot supplies already validated metadata transitions.
        ticket = self._next
        self._next += 1
        self._pending = (ticket, replacement)
        return ticket

    def publish(self, ticket: int) -> None:
        pending = self._pending
        if pending is None or pending[0] != ticket:
            raise HistoryOwnerError("publish", OwnerStatus.WRONG_TICKET)
        self._state = pending[1]
        self._pending = None

    def abort(self, ticket: int) -> None:
        if self._pending is None or self._pending[0] != ticket:
            raise HistoryOwnerError("abort", OwnerStatus.WRONG_TICKET)
        self._pending = None


class OwnerReservation:
    """A caller receipt, not another writer. Abort unless explicitly published."""

    def __init__(self, owner: HistoryOwnerPort, kind: OwnerChangeKind,
                 expected: HistoryOwnerState, replacement: HistoryOwnerState) -> None:
        self._owner = owner
        self._ticket = owner.prepare(kind, expected, replacement)
        self._published = False

    def __enter__(self) -> OwnerReservation:
        return self

    def publish(self) -> None:
        self._owner.publish(self._ticket)
        self._published = True

    def __exit__(self, exc_type, exc, traceback) -> None:
        if not self._published:
            self._owner.abort(self._ticket)


StampTuple: TypeAlias = tuple[str, str, int, int, int, int]


class NativeHistoryBinding(Protocol):
    def read(self) -> tuple[int, StampTuple | None]: ...
    def prepare(self, kind: int, expected: StampTuple, replacement: StampTuple) -> tuple[int, int]: ...
    def publish(self, ticket: int) -> int: ...
    def abort(self, ticket: int) -> int: ...


class NativeHistoryModule(Protocol):
    HISTORY_CUT_ENABLED: int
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


class NativeHistoryOwner:
    """Typed owner-local Portal binding; no Python copy of current metadata."""

    def __init__(self, constructor: Callable[[StampTuple], NativeHistoryBinding], initial: HistoryOwnerState) -> None:
        self._native = constructor(_stamp(initial))
        # Invalid construction returns a typed receipt, never a live empty root.
        self.read()

    def read(self) -> HistoryOwnerState:
        status, stamp = self._native.read()
        _check("read", status)
        if stamp is None:
            raise HistoryRootError("native history owner returned no stamp")
        return _decode_stamp(stamp)

    def prepare(self, kind: OwnerChangeKind, expected: HistoryOwnerState,
                replacement: HistoryOwnerState) -> int:
        status, ticket = self._native.prepare(int(kind), _stamp(expected), _stamp(replacement))
        _check("prepare", status)
        if not isinstance(ticket, int) or ticket <= 0:
            raise HistoryRootError("native history owner returned no reservation")
        return ticket

    def publish(self, ticket: int) -> None:
        _check("publish", self._native.publish(ticket))

    def abort(self, ticket: int) -> None:
        _check("abort", self._native.abort(ticket))


def native_history_owner_factory(module: object) -> HistoryOwnerFactory:
    binding = cast(NativeHistoryModule, module)
    try:
        enabled = binding.HISTORY_CUT_ENABLED
    except AttributeError as exc:
        raise RuntimeError("native history cut pilot requires a history-enabled native wheel") from exc
    if enabled != 1:
        raise RuntimeError("native history cut pilot requires a history-enabled native wheel")
    try:
        constructor = binding.HistoryCut
    except AttributeError as exc:
        raise RuntimeError("native history cut feature has no typed constructor") from exc
    if not callable(constructor):
        raise RuntimeError("native history cut feature has no typed constructor")
    return lambda initial: NativeHistoryOwner(constructor, initial)
