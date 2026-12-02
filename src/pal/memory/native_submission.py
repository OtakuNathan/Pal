"""Detached native submission proof; full IR is an explicit compatibility read."""
from __future__ import annotations

from collections.abc import Callable, Iterator, Sequence
from dataclasses import dataclass, field
from typing import overload

from pal.llm.ir import LLMMessageIR

# Exact root incarnation, cut identity/revision and physical position.
SubmissionFence = tuple[str, str, int, int, int]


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


@dataclass(frozen=True, slots=True)
class NativeCompactRestriction:
    """An admitted native selection, including an exhausted search."""
    position: tuple[int, int] | None
