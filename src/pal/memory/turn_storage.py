"""Selected physical base/round owner; prepared table writes are detached."""
from __future__ import annotations

from dataclasses import replace
from enum import IntEnum
from typing import TYPE_CHECKING, Callable, Protocol

from pal.llm.ir import LLMMessageIR, MessageRole, NativeHistoryBatch
from pal.memory.persistence.contracts import HistoryCursor, NativeHistoryCapture
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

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
    def native_projection_batch(self, turn: L1TurnIR) -> NativeHistoryBatch | None: ...
    def checkpoint_native(self, prior: HistoryCursor) -> NativeHistoryCapture | None: ...
    def ids(self) -> tuple[str, ...]: ...
    def get(self, turn_id: str) -> L1TurnIR | None: ...
    def prepare(self, kind: TurnChange, turns: tuple[L1TurnIR, ...]) -> TurnReservation: ...
    def stream_assistant(self, turn_id: str, message: LLMMessageIR) -> None: ...
    def has_open_round(self, turn_id: str) -> bool: ...
    def message(self, turn_id: str, message_id: str) -> LLMMessageIR | None: ...


TurnTableFactory = Callable[[], TurnTable]


def _protocol_ids(messages: tuple[LLMMessageIR, ...]) -> tuple[set[str], set[str]]:
    calls: set[str] = set()
    results: set[str] = set()
    for message in messages:
        for part in message.parts:
            if isinstance(part, ToolCallIR):
                if part.call_id in calls:
                    raise L1TurnProtocolError(f"duplicate tool call id: {part.call_id}")
                calls.add(part.call_id)
            elif isinstance(part, ToolResultIR):
                if part.call_id in results:
                    raise L1TurnProtocolError(f"duplicate tool result id: {part.call_id}")
                results.add(part.call_id)
    return calls, results


class _ActiveRound:
    """L1-owned streaming record; frozen predecessors are never visited by update()."""

    def __init__(self, base: L1TurnIR, message: LLMMessageIR) -> None:
        base._require_active()
        matches = [i for i, item in enumerate(base.messages) if item.message_id == message.message_id]
        if matches and (len(matches) != 1 or matches[0] != len(base.messages) - 1
                        or base.messages[-1].role != MessageRole.ASSISTANT):
            raise L1TurnProtocolError("cannot stream into a frozen round or non-assistant record")
        self.base = base
        self.prefix = base.messages[:-1] if matches else base.messages
        self.calls, results = _protocol_ids(self.prefix)
        if self.calls != results:
            raise L1TurnProtocolError("cannot start a round with unresolved tool calls")
        self.message = None
        self.revision = base.revision
        self.cached = None
        self.update(message)

    def update(self, message: LLMMessageIR) -> None:
        if message.role != MessageRole.ASSISTANT:
            raise L1TurnProtocolError("only assistant messages can be streamed into L1")
        if self.message is not None and message.message_id != self.message.message_id:
            raise L1TurnProtocolError("stream changed round identity")
        calls, results = _protocol_ids((message,))
        if calls & self.calls or results:
            raise L1TurnProtocolError("duplicate tool call or tool result inside assistant stream")
        self.message = message
        self.revision += 1
        self.cached = None

    def snapshot(self) -> L1TurnIR:
        if self.cached is None:
            self.cached = replace(self.base, messages=(*self.prefix, self.message), revision=self.revision)
        return self.cached


class PythonTurnTable:
    """Rollback backend. No native records are constructed on this path."""

    def __init__(self) -> None:
        self._records: list[L1TurnIR] = []
        self._positions: dict[str, int] = {}
        self._rounds: dict[str, _ActiveRound] = {}
        self._epoch = 0

    def native_projection_batch(self, turn: L1TurnIR) -> NativeHistoryBatch | None:
        return None  # Python history has no native batch authority.

    def checkpoint_native(self, prior: HistoryCursor) -> NativeHistoryCapture | None:
        return None  # Explicitly unsupported on the Python table.

    def ids(self) -> tuple[str, ...]:
        return tuple(turn.turn_id for turn in self._records)

    def get(self, turn_id: str) -> L1TurnIR | None:
        current = self._rounds.get(turn_id)
        if current is not None:
            return current.snapshot()
        position = self._positions.get(turn_id)
        return self._records[position] if position is not None else None

    def stream_assistant(self, turn_id: str, message: LLMMessageIR) -> None:
        current = self._rounds.get(turn_id)
        if current is not None and current.message.message_id == message.message_id:
            current.update(message)
        else:
            base = self.get(turn_id)
            if base is None:
                raise L1TurnProtocolError(f"unknown L1 turn: {turn_id}")
            replacement = _ActiveRound(base, message)
            self._records[self._positions[turn_id]] = base
            self._rounds[turn_id] = replacement
        self._epoch += 1

    def has_open_round(self, turn_id: str) -> bool:
        return turn_id in self._rounds

    def message(self, turn_id: str, message_id: str) -> LLMMessageIR | None:
        current = self._rounds.get(turn_id)
        if current is not None and current.message.message_id == message_id:
            return current.message
        turn = self.get(turn_id)
        return next((m for m in turn.messages if m.message_id == message_id), None) if turn else None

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
                self._rounds.clear()
            elif kind is TurnChange.APPEND:
                self._positions[turn.turn_id] = len(self._records)
                self._records.append(turn)
            else:
                self._records[self._positions[turn.turn_id]] = turn
                self._rounds.pop(turn.turn_id, None)
            self._epoch += 1

        return TurnReservation(publish, lambda: None)
