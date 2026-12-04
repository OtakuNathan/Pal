"""Bounded typed Anthropic evidence authored by the native economic owner."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
import math
import re
import time
from typing import Any, TypeVar, NewType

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
class NativeAnthropicTrackObservation:
    submitted: bool
    submitted_prefix_tokens: int
    accumulated_reprocessed_tokens: int
    submitted_at: float
    submitted_sequence: int
    last_recorded_sequence: int

    @classmethod
    def read(cls, value: Any, *, observed_ms: int, received_at: float, sequence: int) -> NativeAnthropicTrackObservation:
        submitted, tokens, accumulated, at_ms, submitted_sequence, recorded = _row(value, 6)
        if (type(submitted) is not bool or not all(_uint(n) for n in (tokens, accumulated, at_ms, submitted_sequence, recorded))
                or at_ms > observed_ms or not 0 <= submitted_sequence <= recorded <= sequence
                or submitted != bool(tokens) or submitted != bool(submitted_sequence)
                or not submitted and at_ms):
            raise ValueError("economic track observation")
        # C++ steady_clock and Python monotonic need not share an epoch.
        # Translate the receipt's elapsed age once, at the boundary.
        submitted_at = received_at - (observed_ms - at_ms) / 1000 if submitted else 0.0
        return cls(submitted, tokens, accumulated, submitted_at, submitted_sequence, recorded)


@dataclass(frozen=True, slots=True)
class NativeAnthropicLedgerObservation:
    last_success: int
    anchor: NativeAnthropicTrackObservation
    frontier: NativeAnthropicTrackObservation

    @classmethod
    def read(cls, value: Any, *, sequence: int) -> NativeAnthropicLedgerObservation:
        observed_ms, last_success, anchor, frontier = _row(value, 4)
        if not _uint(observed_ms) or not _uint(last_success) or last_success > sequence:
            raise ValueError("economic observation header")
        params = {"observed_ms": observed_ms, "received_at": time.monotonic(), "sequence": sequence}
        a = NativeAnthropicTrackObservation.read(anchor, **params)
        f = NativeAnthropicTrackObservation.read(frontier, **params)
        if max(a.last_recorded_sequence, f.last_recorded_sequence) > last_success:
            raise ValueError("economic observation credit sequence")
        return cls(last_success, a, f)


NativeKeepaliveToken = NewType("NativeKeepaliveToken", int)


class AnthropicSettlementKind(IntEnum):
    CREDITED = 0
    STALE = 1


@dataclass(frozen=True, slots=True)
class NativeAnthropicSettlement:
    logical_scope: str
    turn: str
    incarnation: int
    sequence: int
    kind: AnthropicSettlementKind
    observation: NativeAnthropicLedgerObservation | None
    keepalive_available: bool = False
    keepalive_token: NativeKeepaliveToken | None = None

    @classmethod
    def read(cls, value: Any) -> NativeAnthropicSettlement:
        try:
            if type(value) is not tuple or len(value) not in (6, 7, 8):
                raise ValueError("economic settlement extent")
            scope, turn, incarnation, sequence, kind, observation = value[:6]
            keepalive = value[6] if len(value) >= 7 else False
            token = value[7] if len(value) == 8 else 0
            if (type(keepalive) is not bool or not _uint(token)
                    or len(value) == 8 and keepalive != bool(token)):
                raise ValueError("economic keepalive offer")
            if (not isinstance(scope, str) or not scope or not isinstance(turn, str)
                    or not _uint(incarnation) or not incarnation or not _uint(sequence) or not sequence):
                raise ValueError("economic settlement identity")
            kind = _enum(AnthropicSettlementKind, kind)
            ledger = NativeAnthropicLedgerObservation.read(observation, sequence=sequence) if observation is not None else None
            if (kind is AnthropicSettlementKind.CREDITED and (ledger is None or ledger.last_success != sequence)
                    or kind is AnthropicSettlementKind.STALE and (ledger is not None or keepalive)):
                raise ValueError("economic settlement observation")
            return cls(scope, turn, incarnation, sequence, kind, ledger, keepalive,
                       NativeKeepaliveToken(token) if token else None)
        except (TypeError, ValueError, OverflowError) as exc:
            raise LLMTransportError("invalid native Anthropic settlement evidence") from exc

    def matches(self, evidence: NativeAnthropicEvidence) -> bool:
        return (self.logical_scope, self.turn, self.incarnation, self.sequence) == (
            evidence.logical_scope, evidence.turn, evidence.incarnation, evidence.sequence)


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
    observation: NativeAnthropicLedgerObservation | None = None

    @classmethod
    def read(cls, value: Any) -> NativeAnthropicEvidence:
        try:
            if type(value) is not tuple or len(value) not in (11, 12):
                raise ValueError("economic receipt extent")
            scope, turn, incarnation, sequence, anchor, frontier, points, prefix, context, applied, probes = value[:11]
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
            ledger = NativeAnthropicLedgerObservation.read(value[11], sequence=sequence) if len(value) == 12 else None
            if ledger is not None and (ledger.last_success >= sequence or
                    ledger.anchor.submitted_prefix_tokens != (anchor.submitted.prefix_tokens if anchor.submitted else 0) or
                    ledger.frontier.submitted_prefix_tokens != (frontier.submitted.prefix_tokens if frontier.submitted else 0)):
                raise ValueError("economic prepared observation binding")
            return cls(scope, turn, incarnation, sequence, anchor, frontier, points, prefix, context, applied, probes, ledger)
        except (TypeError, ValueError, OverflowError) as exc:
            raise LLMTransportError("invalid native Anthropic economic evidence") from exc

    def applied_paths(self) -> list[dict[str, Any]]:
        applied = set(self.applied)
        return [{"path": [*point.span.path, "cache_control"], "message_id": point.span.message_id,
                 "parent_item_type": point.span.parent_item_type}
                for point in sorted(self.points, key=lambda point: point.span.message_position)
                if point.span.message_id in applied]
