"""Bounded typed Anthropic evidence authored by the native economic owner."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
import math
import re
from typing import Any, TypeVar

from pal.llm.transport_contracts import LLMTransportError


class AnthropicRoot(IntEnum):
    SYSTEM = 0
    MESSAGES = 1


class AnthropicRegion(IntEnum):
    UNSPECIFIED = 0
    STABLE_SYSTEM = 1
    SETTLED_HISTORY = 2
    ACTIVE_INPUT = 3
    ACTIVE_HISTORY = 4
    ACTIVE_DYNAMIC = 5


class AnthropicParent(IntEnum):
    UNKNOWN = 0
    TEXT = 1
    USER = 2
    ASSISTANT = 3
    SYSTEM = 4


class AnthropicTTL(IntEnum):
    HOUR = 0
    FIVE_MINUTES = 1

    @property
    def wire(self) -> str:
        return "1h" if self is AnthropicTTL.HOUR else "5m"


class AnthropicTrack(IntEnum):
    ANCHOR = 0
    FRONTIER = 1


class AnthropicDecision(IntEnum):
    UNAVAILABLE = 0
    SUBMITTED_REUSE = 1
    BELOW_PROVIDER_MINIMUM = 2
    ECONOMIC_ADVANCE = 3
    ECONOMIC_BATCHING = 4
    TARGET_UNAVAILABLE = 5
    SLOT_DEFERRED = 6


class AnthropicLabel(IntEnum):
    STABLE = 0
    ANCHOR_SUBMITTED = 1
    FRONTIER_SUBMITTED = 2
    ANCHOR_CANDIDATE = 3
    FRONTIER_CANDIDATE = 4


def _uint(value: Any) -> bool:
    return type(value) is int and 0 <= value < 2**64


def _fingerprint(value: Any) -> bool:
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) is not None


E = TypeVar("E", bound=IntEnum)


def _enum(kind: type[E], value: Any) -> E:
    if type(value) is not int:
        raise ValueError("economic enum")
    return kind(value)


def _row(value: Any, size: int) -> tuple[Any, ...]:
    if type(value) is not tuple or len(value) != size:
        raise ValueError("economic receipt extent")
    return value


@dataclass(frozen=True, slots=True)
class NativeAnthropicSpan:
    message_id: str
    fingerprint: str
    prefix_tokens: int
    message_position: int
    root: AnthropicRoot | None
    item: int | None
    block: int | None
    region: AnthropicRegion
    complete: bool
    parent: AnthropicParent

    @property
    def path(self) -> tuple[str | int, ...]:
        if self.root is None:
            return ()
        assert self.item is not None
        if self.root is AnthropicRoot.SYSTEM:
            return ("system", self.item)
        assert self.block is not None
        return ("messages", self.item, "content", self.block)

    @property
    def parent_item_type(self) -> str:
        return self.parent.name.lower()

    @classmethod
    def read(cls, value: Any) -> NativeAnthropicSpan:
        identity, fingerprint, tokens, position, path, region, complete, parent = _row(value, 8)
        root = item = block = None
        if path is not None:
            root, item, block = _row(path, 3)
            root = _enum(AnthropicRoot, root)
        parent = _enum(AnthropicParent, parent)
        region = _enum(AnthropicRegion, region)
        if (not isinstance(identity, str) or not identity or not _fingerprint(fingerprint)
                or not _uint(tokens) or not tokens or not _uint(position)
                or type(complete) is not bool
                or root is None and parent is not AnthropicParent.UNKNOWN
                or root is not None and not _uint(item)
                or root is AnthropicRoot.SYSTEM and (block is not None or parent is not AnthropicParent.TEXT)
                or root is AnthropicRoot.MESSAGES and (not _uint(block) or parent not in {
                    AnthropicParent.USER, AnthropicParent.ASSISTANT, AnthropicParent.SYSTEM})):
            raise ValueError("economic span")
        return cls(identity, fingerprint, tokens, position, root, item, block, region, complete, parent)


@dataclass(frozen=True, slots=True)
class NativeAnthropicTrack:
    track: AnthropicTrack
    ttl: AnthropicTTL
    decision: AnthropicDecision
    epoch: tuple[str, str] | None
    submitted: NativeAnthropicSpan | None
    target: NativeAnthropicSpan | None
    candidate: bool
    base: int
    delta: int
    projected: int
    net: float

    @classmethod
    def read(cls, value: Any) -> NativeAnthropicTrack:
        track, ttl, decision, epoch, submitted, target, candidate, base, delta, projected, net = _row(value, 11)
        track = _enum(AnthropicTrack, track)
        ttl = _enum(AnthropicTTL, ttl)
        decision = _enum(AnthropicDecision, decision)
        if epoch is not None:
            turn, fingerprint = _row(epoch, 2)
            if not isinstance(turn, str) or not _fingerprint(fingerprint):
                raise ValueError("economic epoch")
        if (type(candidate) is not bool or candidate and target is None
                or not all(_uint(n) for n in (base, delta, projected))
                or type(net) not in (float, int) or not math.isfinite(net)
                or track is AnthropicTrack.ANCHOR and (ttl is not AnthropicTTL.HOUR or epoch is not None)
                or track is AnthropicTrack.FRONTIER and ttl is not AnthropicTTL.FIVE_MINUTES):
            raise ValueError("economic track")
        return cls(track, ttl, decision, epoch, None if submitted is None else NativeAnthropicSpan.read(submitted),
                   None if target is None else NativeAnthropicSpan.read(target), candidate, base, delta, projected, float(net))


@dataclass(frozen=True, slots=True)
class NativeAnthropicPoint:
    label: AnthropicLabel
    ttl: AnthropicTTL
    span: NativeAnthropicSpan

    @classmethod
    def read(cls, value: Any) -> NativeAnthropicPoint:
        label, ttl, span = _row(value, 3)
        return cls(_enum(AnthropicLabel, label), _enum(AnthropicTTL, ttl), NativeAnthropicSpan.read(span))


@dataclass(frozen=True, slots=True)
class NativeAnthropicEvidence:
    logical_scope: str
    turn: str
    incarnation: int
    sequence: int
    anchor: NativeAnthropicTrack
    frontier: NativeAnthropicTrack
    points: tuple[NativeAnthropicPoint, ...]
    estimated_prefix_tokens: int
    estimated_context_tokens: int
    applied: tuple[str, ...]
    lookup_probes: tuple[int, int, int]

    @classmethod
    def read(cls, value: Any) -> NativeAnthropicEvidence:
        try:
            scope, turn, incarnation, sequence, anchor, frontier, points, prefix, context, applied, probes = _row(value, 11)
            if (not isinstance(scope, str) or not scope or not isinstance(turn, str)
                    or not all(_uint(n) for n in (incarnation, sequence, prefix, context))
                    or not incarnation or not sequence or type(points) is not tuple or len(points) > 4
                    or type(applied) is not tuple or len(applied) > 4
                    or not all(isinstance(i, str) and i for i in applied)
                    or len(set(applied)) != len(applied)
                    or not all(_uint(n) for n in _row(probes, 3))
                    or probes[0] > 2 or probes[1] > 2 or probes[2] != 3):
                raise ValueError("economic evidence header")
            anchor = NativeAnthropicTrack.read(anchor)
            frontier = NativeAnthropicTrack.read(frontier)
            points = tuple(NativeAnthropicPoint.read(p) for p in points)
            identities = {p.span.message_id for p in points}
            eligible = {p.span.message_id for p in points if p.span.path}
            if (anchor.track is not AnthropicTrack.ANCHOR or frontier.track is not AnthropicTrack.FRONTIER
                    or len(identities) != len(points) or not set(applied) <= eligible):
                raise ValueError("economic evidence binding")
            return cls(scope, turn, incarnation, sequence, anchor, frontier, points, prefix, context, applied, probes)
        except (TypeError, ValueError, OverflowError) as exc:
            raise LLMTransportError("invalid native Anthropic economic evidence") from exc

    def applied_paths(self) -> list[dict[str, Any]]:
        applied = set(self.applied)
        return [{"path": [*point.span.path, "cache_control"], "message_id": point.span.message_id,
                 "parent_item_type": point.span.parent_item_type}
                for point in sorted(self.points, key=lambda point: point.span.message_position)
                if point.span.message_id in applied]
