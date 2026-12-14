"""Owner-issued settled L pins and explicitly lazy compatibility views."""
from __future__ import annotations

from collections.abc import Callable, Iterator, Mapping, Sequence
from dataclasses import dataclass, field, replace
from typing import Any, TYPE_CHECKING, overload
from types import MappingProxyType
from weakref import ReferenceType

from pal.llm.ir import LLMMessageIR, NativeHistoryBatch, NativeHistorySeries, InstructionScopeIR, PromptRegionIR, MessageRole
from pal.memory.context_view import TurnView, projected_messages
from pal.memory.visibility_values import ContextRecordFacts

if TYPE_CHECKING:
    from pal.memory.turn_ir import L1TurnIR
    from pal.memory.history_contracts import GenerationEffortReader


@dataclass(frozen=True, slots=True, eq=False)
class NativeActiveSelection:
    """Immutable active projection and exact cold compatibility record pin."""

    turn_id: str
    batch: NativeHistoryBatch
    _pin: object = field(repr=False)
    _read: Callable[[object], L1TurnIR] = field(repr=False)
    preserve_scoped: bool = False
    dynamic_id: str = ""

    def projected_right(self) -> tuple[LLMMessageIR, ...]:
        turn = self._read(self._pin)
        if turn.turn_id != self.turn_id:
            raise RuntimeError("native active projection identity changed")
        visible = tuple(message for message in projected_messages(turn)
                        if self.preserve_scoped or message.instruction_scope != InstructionScopeIR.NEXT_USER_MESSAGE)
        if tuple(message.message_id for message in visible) != self.batch.message_ids:
            raise RuntimeError("native active visibility differs from compatibility projection")
        return tuple(replace(message, prompt_region=(
            PromptRegionIR.ACTIVE_DYNAMIC if message.message_id == self.dynamic_id else
            PromptRegionIR.ACTIVE_INPUT if message.role == MessageRole.USER and
            (index == 0 or message.semantic_kind in {"user_request", "user_interjection"})
            else PromptRegionIR.ACTIVE_HISTORY)) for index, message in enumerate(visible))


@dataclass(frozen=True, slots=True, eq=False, repr=False)
class NativeActiveMetadata(Mapping[str, Any]):
    """Immutable selected metadata with a cold reader for the exact record."""
    has_effort: bool
    runtime_sources: bool | None
    owner: ReferenceType[GenerationEffortReader]
    _read: Callable[[], Mapping[str, Any]]
    _value: Mapping[str, Any] | None = field(default=None, init=False)

    def _materialize(self) -> Mapping[str, Any]:
        if self._value is None:
            value = self._read()
            object.__setattr__(self, "_value", value)
            return value
        return self._value

    def __contains__(self, key: object) -> bool:
        if key == "pal_effort_pin":
            return self.has_effort
        return key in self._materialize()

    def __getitem__(self, key: str) -> Any:
        return self._materialize()[key]

    def __iter__(self) -> Iterator[str]:
        return iter(self._materialize())

    def __len__(self) -> int:
        return len(self._materialize())


def has_runtime_sources(metadata: Mapping[str, Any]) -> bool:
    if isinstance(metadata, NativeActiveMetadata) and metadata.runtime_sources is not None:
        return metadata.runtime_sources
    return any(str(key).startswith("runtime:") for key in metadata.get("prompt_context_state", {}).get("sources", {}))


@dataclass(frozen=True, slots=True, eq=False)
class NativeActiveTurn:
    """Exact active owner facts, with explicitly targeted cold payload readers."""

    turn_id: str
    token: int
    revision: int
    metadata: Mapping[str, Any]
    last_role: MessageRole | None
    raw_ids: tuple[str, ...]
    excludable: tuple[str, ...]
    result_positions: tuple[int, ...]
    facts: ContextRecordFacts
    _pin: object = field(repr=False)
    _read: Callable[[object], L1TurnIR] = field(repr=False)
    _read_message: Callable[[object, int], LLMMessageIR] = field(repr=False)
    _tools: tuple[tuple[str, int], ...] = field(repr=False)
    _facts: tuple[tuple[str, int], ...] = field(repr=False)
    _view: L1TurnIR | None = field(default=None, init=False, repr=False)

    @property
    def visible_ids(self) -> tuple[str, ...]:
        return tuple(identity for identity, _ in self.facts.positions)

    def contains_raw(self, message_id: str) -> bool:
        return message_id in self.raw_ids

    def materialize(self) -> L1TurnIR:
        if self._view is None:
            view = self._read(self._pin)
            if (view.turn_id != self.turn_id or view.revision != self.revision or
                    tuple(m.message_id for m in view.messages) != self.raw_ids):
                raise RuntimeError("native active record identity changed")
            object.__setattr__(self, "_view", view)
            return view
        return self._view

    @property
    def materialized(self) -> bool:
        return self._view is not None

    def message_at(self, position: int) -> LLMMessageIR:
        value = self._view.messages[position] if self._view is not None else self._read_message(self._pin, position)
        if value.message_id != self.raw_ids[position]:
            raise RuntimeError("native active message position changed")
        return value

    def evidence_messages(self, tools: frozenset[str], fact_kind: str) -> tuple[LLMMessageIR, ...]:
        positions = {position for name, position in self._tools if name in tools}
        positions.update(position for name, position in self._facts if name == fact_kind)
        return tuple(self.message_at(position) for position in sorted(positions))

    def result_messages(self) -> tuple[LLMMessageIR, ...]:
        return tuple(self.message_at(position) for position in self.result_positions)

    def context_view(self) -> TurnView:
        return TurnView(SelectedMessages(self), MappingProxyType(dict(self.facts.tool_results)))


@dataclass(frozen=True, slots=True)
class NativeActiveRead:
    value: NativeActiveTurn | None


@dataclass(frozen=True, slots=True, eq=False)
class NativeSelectedTurn:
    """One exact immutable record. No Python turn is constructed on issuance."""

    turn_id: str
    batch: NativeHistoryBatch
    facts: ContextRecordFacts
    _pin: object = field(repr=False)
    _read: Callable[[object], L1TurnIR] = field(repr=False)
    _read_message: Callable[[object, int], LLMMessageIR] = field(repr=False)
    _tools: tuple[tuple[str, int], ...] = field(repr=False)
    _facts: tuple[tuple[str, int], ...] = field(repr=False)
    _view: L1TurnIR | None = field(default=None, init=False, repr=False)

    def materialize(self) -> L1TurnIR:
        if self._view is None:
            view = self._read(self._pin)
            if view.turn_id != self.turn_id:
                raise RuntimeError("selected native record identity changed")
            object.__setattr__(self, "_view", view)
            return view
        return self._view

    @property
    def materialized(self) -> bool:
        return self._view is not None

    def message_at(self, position: int) -> LLMMessageIR:
        if self._view is not None:
            return self._view.messages[position]
        return self._read_message(self._pin, position)

    def evidence_messages(self, tools: frozenset[str], fact_kind: str) -> tuple[LLMMessageIR, ...]:
        positions = {position for name, position in self._tools if name in tools}
        positions.update(position for name, position in self._facts if name == fact_kind)
        return tuple(self.message_at(position) for position in sorted(positions))

    def context_view(self) -> TurnView:
        return TurnView(SelectedMessages(self), MappingProxyType(dict(self.facts.tool_results)))


class SelectedMessages(Mapping[str, LLMMessageIR]):
    """Identity membership and proof queries do not read message payloads."""

    def __init__(self, selected: NativeSelectedTurn | NativeActiveTurn) -> None:
        self._selected = selected
        self._positions = dict(selected.facts.positions)
        if len(self._positions) != len(selected.facts.positions):
            raise RuntimeError("duplicate native visibility identity")

    def __contains__(self, identity: object) -> bool:
        return identity in self._positions

    def __getitem__(self, identity: str) -> LLMMessageIR:
        position = self._positions[identity]
        value = self._selected.message_at(position)
        if value.message_id != identity:
            raise RuntimeError("native visibility position changed")
        return value

    def __iter__(self) -> Iterator[str]:
        return iter(self._positions)

    def __len__(self) -> int:
        return len(self._positions)


@dataclass(frozen=True, slots=True, eq=False)
class NativeSettledHistory(Sequence["L1TurnIR"]):
    """Native projection receipt; iteration is the explicit legacy read view.

    The raw and projected pins outlive table publication/replacement. The
    common request compiler consumes batches and detached facts, not iteration.
    """

    records: tuple[NativeSelectedTurn, ...]
    series: NativeHistorySeries | None = field(default=None, compare=False, repr=False)
    preserve_scoped: bool = False
    # The table's coherent selection observation includes this published
    # identity. None denotes an explicitly older comparison binding.
    continuity_identity: tuple[str, str, int] | None = None
    selected_seed_facts: object | None = field(default=None, compare=False, repr=False)
    batches: tuple[NativeHistoryBatch, ...] = field(init=False)

    @property
    def continuity_id(self) -> str | None:
        return self.continuity_identity[1] if self.continuity_identity is not None else None

    def __post_init__(self) -> None:
        if len({record.turn_id for record in self.records}) != len(self.records):
            raise RuntimeError("duplicate native selected turn identity")
        batches = tuple(record.batch for record in self.records)
        if self.series is not None:
            if self.series.leading_count(batches) != 0:
                raise ValueError("native selected series extent changed")
            batches = self.series.batches
        object.__setattr__(self, "batches", batches)

    def __len__(self) -> int:
        return len(self.records)

    @overload
    def __getitem__(self, index: int) -> L1TurnIR: ...
    @overload
    def __getitem__(self, index: slice) -> tuple[L1TurnIR, ...]: ...
    def __getitem__(self, index: int | slice) -> L1TurnIR | tuple[L1TurnIR, ...]:
        if isinstance(index, slice):
            return tuple(record.materialize() for record in self.records[index])
        return self.records[index].materialize()

    def __iter__(self) -> Iterator[L1TurnIR]:
        return (record.materialize() for record in self.records)

    def context_evidence_pins(self) -> tuple[object, ...]:
        """Exact settled owner pins; C++ consumes its cached evidence positions."""
        return tuple(record._pin for record in self.records)

    def evidence_messages(self, tools: frozenset[str], fact_kind: str) -> tuple[LLMMessageIR, ...]:
        return tuple(message for record in self.records for message in record.evidence_messages(tools, fact_kind))

    def projected_left(self, seed: LLMMessageIR | None = None) -> tuple[LLMMessageIR, ...]:
        """Compatibility materialization, never authority for the native pin."""
        messages = [seed] if seed is not None else []
        for record in self.records:
            projected = tuple(replace(message, prompt_region=PromptRegionIR.SETTLED_HISTORY)
                for message in projected_messages(record.materialize(), settled=True)
                if self.preserve_scoped or message.instruction_scope != InstructionScopeIR.NEXT_USER_MESSAGE)
            if tuple(m.message_id for m in projected) != record.batch.message_ids:
                raise RuntimeError("native selected visibility differs from compatibility projection")
            messages.extend(projected)
        return tuple(messages)
