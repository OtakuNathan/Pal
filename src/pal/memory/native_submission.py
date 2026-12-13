"""Detached native submission proof; full IR is an explicit compatibility read."""
from __future__ import annotations

from collections.abc import Callable, Iterator, Mapping, Sequence
from dataclasses import dataclass, field
from typing import Any, NamedTuple, TYPE_CHECKING, overload

if TYPE_CHECKING:
    from pal.memory.turn_ir import L1TurnIR

from pal.llm.ir import LLMMessageIR, NativeRightMessages

# Exact root incarnation, cut identity/revision and physical position.
SubmissionFence = tuple[str, str, int, int, int]


@dataclass(frozen=True, slots=True, eq=False)
class NativeDiagnosticRight:
    """Exact detached physical R; compatibility JSON is cold and explicit."""
    _pin: object = field(repr=False)
    _read: Callable[[object], list[dict[str, Any]]] = field(repr=False)

    def read(self) -> list[dict[str, Any]]:
        return self._read(self._pin)


@dataclass(frozen=True, slots=True, eq=False)
class NativeSubmissionMessages(Sequence[LLMMessageIR]):
    _pin: object = field(repr=False)
    _size: int
    _read: Callable[[object], tuple[LLMMessageIR, ...]] = field(repr=False)
    _view: tuple[LLMMessageIR, ...] | None = field(default=None, init=False, repr=False)

    @property
    def materialized(self) -> bool:
        return self._view is not None

    def materialize(self) -> tuple[LLMMessageIR, ...]:
        if self._view is None:
            value = self._read(self._pin)
            if len(value) != self._size:
                raise RuntimeError("native submission proof extent changed")
            object.__setattr__(self, "_view", value)
            return value
        return self._view

    def __len__(self) -> int:
        return self._size

    @overload
    def __getitem__(self, index: int) -> LLMMessageIR: ...
    @overload
    def __getitem__(self, index: slice) -> tuple[LLMMessageIR, ...]: ...
    def __getitem__(self, index: int | slice) -> LLMMessageIR | tuple[LLMMessageIR, ...]:
        return self.materialize()[index]

    def __iter__(self) -> Iterator[LLMMessageIR]:
        return iter(self.materialize())

    def __eq__(self, other: object) -> bool:
        if self is other:
            return True
        if isinstance(other, Sequence):
            return self.materialize() == tuple(other)
        return NotImplemented


@dataclass(frozen=True, slots=True)
class NativeSubmissionSelection:
    target_whole: int
    target_intra: int
    messages: NativeSubmissionMessages
    required_ids: frozenset[str]


@dataclass(frozen=True, slots=True, eq=False)
class NativeFrozenSpan:
    """Detached immutable compact L fence, without a Python record or callback."""

    whole: int
    intra: int
    stamp: str
    _pin: object = field(repr=False)


class FrozenReplayFacts(NamedTuple):
    native_window: bool = False
    bindings: tuple[tuple[str, str, str], ...] = ()


@dataclass(frozen=True, slots=True, eq=False)
class NativeFrozenSource:
    proof: NativeFrozenSpan
    summary_only: bool
    _read_turn: Callable[[object, int], L1TurnIR] = field(repr=False)
    _read_ids: Callable[[object], tuple[str, ...]] = field(repr=False)
    replay_facts: FrozenReplayFacts
    _borrowed: Mapping[int, L1TurnIR] = field(repr=False)
    read_compact_refs: Callable[[bool], list[dict[str, Any]] | None] | None = field(default=None, repr=False)
    project_compact_input: Callable[[tuple[LLMMessageIR, ...], bool], NativeRightMessages | None] | None = field(default=None, repr=False)
    read_archive_rows: Callable[[], list[dict[str, Any]]] | None = field(default=None, repr=False)
    prepare_archive_reference: Callable[[tuple[str, str, str, str, str]], tuple[dict[str, Any], object] | None] | None = field(default=None, repr=False)
    _turns: tuple[L1TurnIR, ...] | None = field(default=None, init=False, repr=False)
    _ids: tuple[str, ...] | None = field(default=None, init=False, repr=False)

    def materialize(self) -> tuple[L1TurnIR, ...]:
        if self._turns is None:
            count = self.proof.whole + bool(self.proof.intra)
            turns = tuple(self._borrowed[index] if index in self._borrowed else self._read_turn(self.proof._pin, index)
                          for index in range(count))
            object.__setattr__(self, "_turns", turns)
            return turns
        return self._turns

    def message_ids(self) -> tuple[str, ...]:
        if self._ids is None:
            ids = self._read_ids(self.proof._pin)
            object.__setattr__(self, "_ids", ids)
            return ids
        return self._ids


@dataclass(frozen=True, slots=True)
class NativeCompactRestriction:
    """An admitted native selection, including an exhausted search."""
    position: tuple[int, int] | None
