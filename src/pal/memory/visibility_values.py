"""Detached record facts; no secondary ownership or state machine."""
from __future__ import annotations

from collections.abc import Callable, Iterator, Mapping, Sequence
import json
from weakref import ReferenceType
from dataclasses import dataclass, field
from enum import IntEnum
from typing import TYPE_CHECKING, Any, NamedTuple, overload

from pal.llm.ir import LLMMessageIR, MessageState, NativeFrozenPreamble
from pal.llm.serde import message_from_payload
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

if TYPE_CHECKING:
    from pal.memory.turn_ir import L1TurnIR


class LegacyPrefixToken(NamedTuple):
    incarnation: str
    generation: int
    token: int


class LegacyPrefixReceipt(NamedTuple):
    token: int
    payload: str

    def messages(self) -> tuple[LLMMessageIR, ...]:
        return tuple(message_from_payload(item) for item in json.loads(self.payload)) if self.token else ()


LegacyPrefixRead = Callable[[str, int, int, bool], LegacyPrefixReceipt]


class LegacyPreambleSource:
    read_legacy_prefix: LegacyPrefixRead | None = None


@dataclass(frozen=True, slots=True, eq=False)
class LegacyStableInstructions(Sequence[LLMMessageIR]):
    """Synchronous selection. Native publication rechecks the winning record."""
    key: LegacyPrefixToken
    owner: ReferenceType[LegacyPrefixRead]
    _messages: tuple[LLMMessageIR, ...] | None = field(default=None, init=False, repr=False)

    def materialize(self) -> tuple[LLMMessageIR, ...]:
        if self._messages is not None:
            return self._messages
        read = self.owner()
        if read is None:
            raise RuntimeError("legacy preamble owner has expired")
        result = read(*self.key, True).messages()
        object.__setattr__(self, "_messages", result)
        return result

    def __iter__(self) -> Iterator[LLMMessageIR]:
        return iter(self.materialize())

    def __len__(self) -> int:
        return len(self.materialize())

    @overload
    def __getitem__(self, index: int) -> LLMMessageIR: ...
    @overload
    def __getitem__(self, index: slice) -> tuple[LLMMessageIR, ...]: ...
    def __getitem__(self, index: int | slice) -> LLMMessageIR | tuple[LLMMessageIR, ...]:
        return self.materialize()[index]


class RoundSafetyKind(IntEnum):
    SAFE = 0
    MISSING_ACTIVE = 1
    IN_PROGRESS = 2
    INCOMPLETE = 3
    UNPAIRED = 4


@dataclass(frozen=True, slots=True)
class RoundSafetyEvidence:
    kind: RoundSafetyKind
    unpaired: tuple[str, ...] = ()

    @property
    def reason(self) -> str:
        if self.kind is RoundSafetyKind.SAFE:
            return ""
        if self.kind is RoundSafetyKind.MISSING_ACTIVE:
            return "no_active_l1_turn"
        if self.kind is RoundSafetyKind.IN_PROGRESS:
            return "open_message:in_progress"
        if self.kind is RoundSafetyKind.INCOMPLETE:
            return "open_message:incomplete"
        return "reconcile_required:unpaired_tool_protocol:" + ",".join(self.unpaired)


def portable_round_safety(turn: L1TurnIR | None) -> RoundSafetyEvidence:
    if turn is None or turn.state.value != "active":
        return RoundSafetyEvidence(RoundSafetyKind.MISSING_ACTIVE)
    calls: set[str] = set()
    results: set[str] = set()
    for message in turn.messages:
        if message.state == MessageState.IN_PROGRESS:
            return RoundSafetyEvidence(RoundSafetyKind.IN_PROGRESS)
        if message.state == MessageState.INCOMPLETE:
            return RoundSafetyEvidence(RoundSafetyKind.INCOMPLETE)
        for part in message.parts:
            if isinstance(part, ToolCallIR):
                calls.add(part.call_id)
            elif isinstance(part, ToolResultIR):
                results.add(part.call_id)
    unpaired = tuple(sorted(calls ^ results))
    return RoundSafetyEvidence(RoundSafetyKind.UNPAIRED, unpaired) if unpaired else RoundSafetyEvidence(RoundSafetyKind.SAFE)


@dataclass(frozen=True, slots=True)
class PreamblePin:
    messages: tuple[LLMMessageIR, ...]
    sources: Mapping[str, Any]
    native: NativeFrozenPreamble | None = field(default=None, compare=False, repr=False)


@dataclass(frozen=True, slots=True)
class ContextRecordFacts:
    positions: tuple[tuple[str, int], ...]
    tool_results: tuple[tuple[str, str], ...]
    coverage: tuple[tuple[str, str, Mapping[str, Any]], ...]


class IndexedMessages(Mapping[str, LLMMessageIR]):
    """Expose immutable compatibility values at native-issued positions."""

    def __init__(self, messages: tuple[LLMMessageIR, ...], positions: tuple[tuple[str, int], ...]) -> None:
        self._messages = messages
        self._positions = dict(positions)
        if len(self._positions) != len(positions) or any(
            not 0 <= position < len(messages) or messages[position].message_id != identity
            for identity, position in positions
        ):
            raise ValueError("invalid native context visibility positions")

    def __getitem__(self, identity: str) -> LLMMessageIR:
        return self._messages[self._positions[identity]]

    def __iter__(self) -> Iterator[str]:
        return iter(self._positions)

    def __len__(self) -> int:
        return len(self._positions)
