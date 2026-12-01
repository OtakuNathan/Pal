"""One physical base-record table per L1 store; prepared writes are detached."""
from __future__ import annotations

from enum import IntEnum
from typing import TYPE_CHECKING, Callable, Protocol

if TYPE_CHECKING:
    from pal.memory.turn_ir import L1TurnIR


class L1TurnProtocolError(RuntimeError):
    pass


class TurnChange(IntEnum):
    APPEND = 1
    REPLACE = 2
    REPLACE_ALL = 3


class TurnReservation:
    """Abort a detached candidate unless its publication succeeded."""

    def __init__(self, publish: Callable[[], None], abort: Callable[[], None]) -> None:
        self._publish = publish
        self._abort = abort
        self._published = False

    def __enter__(self) -> TurnReservation:
        return self

    def publish(self) -> None:
        self._publish()
        self._published = True

    def __exit__(self, exc_type, exc, traceback) -> None:
        if not self._published:
            self._abort()


class TurnTable(Protocol):
    def ids(self) -> tuple[str, ...]: ...
    def get(self, turn_id: str) -> L1TurnIR | None: ...
    def prepare(self, kind: TurnChange, turns: tuple[L1TurnIR, ...]) -> TurnReservation: ...


TurnTableFactory = Callable[[], TurnTable]


class PythonTurnTable:
    """Rollback backend. No native records are constructed on this path."""

    def __init__(self) -> None:
        self._records: list[L1TurnIR] = []
        self._positions: dict[str, int] = {}
        self._epoch = 0

    def ids(self) -> tuple[str, ...]:
        return tuple(turn.turn_id for turn in self._records)

    def get(self, turn_id: str) -> L1TurnIR | None:
        position = self._positions.get(turn_id)
        return self._records[position] if position is not None else None

    def prepare(self, kind: TurnChange, turns: tuple[L1TurnIR, ...]) -> TurnReservation:
        epoch = self._epoch
        if kind is TurnChange.REPLACE_ALL:
            records = list(turns)
            positions = {turn.turn_id: i for i, turn in enumerate(records)}
            if len(positions) != len(records):
                raise L1TurnProtocolError("duplicate L1 turn id")
        elif len(turns) != 1:
            raise L1TurnProtocolError("single turn change requires one record")
        else:
            turn = turns[0]
            exists = turn.turn_id in self._positions
            if kind is TurnChange.APPEND and exists:
                raise L1TurnProtocolError(f"L1 turn already exists: {turn.turn_id}")
            if kind is TurnChange.REPLACE and not exists:
                raise L1TurnProtocolError(f"unknown L1 turn: {turn.turn_id}")

        def publish() -> None:
            if self._epoch != epoch:
                raise L1TurnProtocolError("L1 changed during replacement preparation")
            if kind is TurnChange.REPLACE_ALL:
                self._records, self._positions = records, positions
            elif kind is TurnChange.APPEND:
                self._positions[turn.turn_id] = len(self._records)
                self._records.append(turn)
            else:
                self._records[self._positions[turn.turn_id]] = turn
            self._epoch += 1

        return TurnReservation(publish, lambda: None)
