"""One process-local resident cache lease. Heartbeats never enter generation history."""
from __future__ import annotations

from dataclasses import dataclass, replace
from decimal import Decimal, ROUND_FLOOR
from threading import RLock
from typing import Any
import time

from pal.llm.cache_capabilities import KeepaliveProfile
from pal.llm.ir import LLMMessageIR, LLMRequestIR, LLMUsageIR, MessageRole, PromptRegionIR, TextPartIR, WireShape
from pal.llm.native_anthropic_evidence import NativeKeepaliveToken
from pal.llm.native_model_service import KeepaliveAccountValue, MarkerMode, NativeCacheMarkerEvidence, NativeLeftToken, NativeModelHost
from pal.llm.shapes.base import EncodedRequest, ShapeContext, request_parameter_supported
from pal.shared.json_values import freeze_json_mapping, thaw_json


def action_budget(profile: KeepaliveProfile) -> int:
    ratio = Decimal(str(profile.write_multiplier)) / Decimal(str(profile.read_multiplier))
    return min(19, max(0, int((ratio - 1).to_integral_value(rounding=ROUND_FLOOR)) - 1))


def complete_usage(usage: LLMUsageIR) -> bool:
    return (usage.final and usage.cache_partition_reported and usage.has("output_tokens")
            and not usage.usage_anomaly)


@dataclass(frozen=True, slots=True)
class NativeKeepaliveMaterial:
    """Immutable semantic source and exact native wire boundary receipt.

    The old L token is access evidence, not permission to republish old L.
    A heartbeat must refuse a retired token before sending a request.
    """
    request: LLMRequestIR
    markers: NativeCacheMarkerEvidence
    left: NativeLeftToken | None

    def __post_init__(self) -> None:
        if self.markers.mode is not MarkerMode.EXPLICIT or not self.markers.points:
            raise ValueError("native keepalive requires explicit marker evidence")
        if self.left is not None and (self.left.scope != self.request.logical_scope_id
                or not 0 < self.left.count <= len(self.request.messages)):
            raise ValueError("native keepalive source does not own its prefix")

    def supported(self, context: ShapeContext) -> bool:
        return (context.wire_shape is WireShape.OPENAI_RESPONSE and (self.left is None or self.left.endpoint == context.endpoint_id)
                and self.request.policy.tool_choice in {"auto", "omit", "none"}
                and request_parameter_supported(context, "max_output_tokens"))

    def heartbeat(self, context: ShapeContext, epoch: str) -> LLMRequestIR | None:
        if not self.supported(context):
            return None
        ping = LLMMessageIR(MessageRole.USER, (TextPartIR("Reply only with PING. Do not call tools."),),
            message_id="keepalive:" + epoch, prompt_region=PromptRegionIR.ACTIVE_DYNAMIC)
        return replace(self.request.with_message_suffix((ping,)), policy=replace(self.request.policy, max_output_tokens=16))

    def same_routing(self, evidence: NativeCacheMarkerEvidence) -> bool:
        return (evidence.mode is self.markers.mode and evidence.gateway == self.markers.gateway
                and evidence.cache_key == self.markers.cache_key)

    def proves_heartbeat(self, evidence: NativeCacheMarkerEvidence | None) -> bool:
        return (evidence is not None and self.same_routing(evidence)
                and evidence.lookup_limit == self.markers.lookup_limit
                and evidence.instructions_are_suffix == self.markers.instructions_are_suffix
                and evidence.points == self.markers.points)

    def proves_compact(self, evidence: NativeCacheMarkerEvidence | None) -> bool:
        if evidence is None or not self.same_routing(evidence):
            return False
        previous = self.markers.points[-1]
        return any(point.path == previous.path and point.fingerprint == previous.fingerprint for point in evidence.points)


@dataclass(frozen=True, slots=True)
class NativeRetainedKeepaliveMaterial:
    """Only admission authority; the accepted wire stays with the shape owner."""
    token: NativeKeepaliveToken


# Compatibility name for older portable/native Anthropic fixtures.
NativeAnthropicKeepaliveMaterial = NativeRetainedKeepaliveMaterial
KeepaliveMaterial = NativeKeepaliveMaterial | NativeRetainedKeepaliveMaterial


@dataclass
class KeepaliveAnchor:
    epoch: str
    endpoint_id: str
    binding: str
    scope_key: str
    plan_sequence: int
    turn_id: str
    encoded: EncodedRequest | None
    profile: KeepaliveProfile
    target: int
    uncached_tail: int
    expires_at: float
    provider: str = ""
    attempts: int = 0
    renewals: int = 0
    spent: float = 0.
    last_cost: float = 0.
    stopped: str = ""
    in_flight: bool = False
    compact_claimed: bool = False
    native: KeepaliveMaterial | None = None
    account_id: int = 0

    @property
    def budget(self) -> int:
        return action_budget(self.profile)

    @property
    def next_cost(self) -> float:
        return max(self.last_cost, self.target * self.profile.read_multiplier + self.uncached_tail + 64
                   + self.profile.output_limit * self.profile.output_multiplier)

    def decision(self, now: float) -> str:
        if self.stopped or self.compact_claimed or now >= self.expires_at or self.in_flight:
            return "stop"
        if (self.attempts >= self.budget - 1 or
                self.spent + self.next_cost + self.target * self.profile.read_multiplier
                >= self.target * self.profile.write_multiplier):
            return "compact" if self.renewals else "stop"
        return "keepalive"

    def snapshot(self, now: float) -> dict[str, Any]:
        return {"eligible": self.decision(now) != "stop", "anchor_epoch": self.epoch,
                "endpoint_id": self.endpoint_id, "turn_id": self.turn_id,
                "anchor_ttl_seconds": self.profile.ttl_seconds,
                "anchor_remaining_ttl_seconds": max(0., self.expires_at - now),
                "prefix_tokens": self.target, "context_tokens": self.target,
                "attempts": self.attempts, "renewals": self.renewals, "max_actions": self.budget,
                "estimated_cost": self.spent * self.profile.input_price / 1_000_000,
                "decision": self.decision(now), "reason": self.stopped or self.decision(now)}


def freeze_encoded(encoded: EncodedRequest) -> EncodedRequest:
    return replace(encoded, payload=freeze_json_mapping(encoded.payload),
                   extra_body=freeze_json_mapping(encoded.extra_body))


class CacheKeepalive:
    def __init__(self) -> None:
        self.lock = RLock()
        self.anchor: KeepaliveAnchor | None = None

    def capture(self, *, epoch: str, endpoint_id: str, binding: str, scope_key: str,
                turn_id: str, encoded: EncodedRequest | None = None, plan_sequence: int = 0,
                profile: KeepaliveProfile, usage: LLMUsageIR, started_at: float,
                provider: str, native: KeepaliveMaterial | None = None) -> bool:
        if (encoded is None) == (native is None):
            raise ValueError("keepalive anchor requires exactly one carrier")
        with self.lock:
            self.anchor = None
            if not complete_usage(usage):
                return False
            if usage.input_tokens > 272000 and profile.ttl_seconds == 1800:
                profile = replace(profile, input_price=profile.input_price * 2, output_multiplier=profile.output_multiplier * .75)
            target = usage.cached_input_tokens + usage.cache_write_input_tokens
            if target <= 0:
                return False
            self.anchor = KeepaliveAnchor(epoch, endpoint_id, binding, scope_key, plan_sequence, turn_id,
                freeze_encoded(encoded) if encoded is not None else None, profile, target,
                usage.uncached_input_tokens, started_at + profile.ttl_seconds, provider, native=native)
            return True

    def clear(self) -> KeepaliveAnchor | None:
        with self.lock:
            previous, self.anchor = self.anchor, None
            return previous

    def retire_inactive_anthropic(self) -> NativeKeepaliveToken | None:
        """Retain terminal policy diagnostics, but release the native wire."""
        with self.lock:
            a = self.anchor
            if a is None or a.in_flight or not isinstance(a.native, NativeAnthropicKeepaliveMaterial):
                return None
            now = time.monotonic()
            if not (a.stopped or now >= a.expires_at or
                    (not a.in_flight and not a.compact_claimed and a.decision(now) == "stop")):
                return None
            material, a.native = a.native, None
            return material.token

    def anthropic_compact_token(self, epoch: str, binding: str) -> NativeKeepaliveToken | None:
        with self.lock:
            a = self.anchor
            if not self.compact_valid(epoch, binding) or a is None or not isinstance(a.native, NativeAnthropicKeepaliveMaterial):
                return None
            return a.native.token

    def consume_anthropic_compact(self, epoch: str, binding: str, token: NativeKeepaliveToken) -> bool:
        with self.lock:
            if self.anthropic_compact_token(epoch, binding) != token:
                return False
            self.anchor = None
            return True

    def discard_anthropic_compact(self, token: NativeKeepaliveToken) -> None:
        with self.lock:
            a = self.anchor
            if a is not None and isinstance(a.native, NativeAnthropicKeepaliveMaterial) and a.native.token == token:
                self.anchor = None

    def snapshot(self, binding: str) -> dict[str, Any]:
        with self.lock:
            a = self.anchor
            return a.snapshot(time.monotonic()) if a and a.binding == binding else {
                "eligible": False, "reason": "no_matching_keepalive_anchor"}

    def begin(self, epoch: str, binding: str) -> KeepaliveAnchor | None:
        with self.lock:
            a = self.anchor
            if not a or a.epoch != epoch or a.binding != binding or a.decision(time.monotonic()) != "keepalive":
                return None
            a.in_flight = True
            a.attempts += 1
            return a

    def current_heartbeat(self, anchor: KeepaliveAnchor) -> bool:
        with self.lock:
            return self.anchor is anchor and anchor.in_flight and not anchor.stopped and time.monotonic() < anchor.expires_at

    def settle(self, a: KeepaliveAnchor, usage: LLMUsageIR, *, started_at: float,
               accepted: bool, provider: str, rejection_reason: str = "") -> bool:
        with self.lock:
            a.in_flight = False
            previous_spend = a.spent
            if usage.cost_reported and a.profile.input_price > 0:
                a.spent += usage.cost * 1_000_000 / a.profile.input_price
            elif complete_usage(usage):
                a.spent += (usage.cached_input_tokens * a.profile.read_multiplier
                            + usage.cache_write_input_tokens * a.profile.write_multiplier
                            + usage.uncached_input_tokens + usage.output_tokens * a.profile.output_multiplier)
            else:
                a.spent += a.next_cost
            a.last_cost = a.spent - previous_spend
            if self.anchor is not a:
                return False
            if (rejection_reason or not accepted or not complete_usage(usage) or usage.cache_write_input_tokens
                    or usage.cached_input_tokens < a.target or usage.output_tokens > a.profile.output_limit
                    or (a.provider and provider != a.provider)
                    or started_at + a.profile.ttl_seconds <= time.monotonic()):
                a.stopped = rejection_reason or "renewal_not_confirmed"
                return False
            a.renewals += 1
            a.expires_at = started_at + a.profile.ttl_seconds
            return True

    def claim_compact(self, epoch: str, binding: str) -> bool:
        with self.lock:
            a = self.anchor
            if not a or a.epoch != epoch or a.binding != binding or a.decision(time.monotonic()) != "compact":
                return False
            a.compact_claimed = True
            return True

    def compact_valid(self, epoch: str, binding: str) -> bool:
        with self.lock:
            a = self.anchor
            return bool(a and a.epoch == epoch and a.binding == binding and a.compact_claimed
                        and a.renewals and not a.stopped and time.monotonic() < a.expires_at)

    def prove_compact(self, epoch: str, binding: str, encoded: EncodedRequest) -> bool:
        """Prove unchanged rendered prefix at a matching original lookup boundary."""
        with self.lock:
            if not self.compact_valid(epoch, binding):
                return False
            a = self.anchor
            assert a is not None
            if a.encoded is None:
                return False
            from pal.llm import cache_wire as wire
            from pal.llm.shapes.base import _provider_prefix
            old = {**thaw_json(a.encoded.payload), **thaw_json(a.encoded.extra_body)}
            new = {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}
            if any(old.get(k) != new.get(k) for k in ("prompt_cache_key", "session_id", "prompt_cache_options")):
                return False
            markers = [(p, n) for p, n in wire.protocol_nodes(old)
                       if p and ("prompt_cache_breakpoint" in n or "cache_control" in n)]
            if not markers:
                return False
            order = {"tools": 0, "system": 1, "messages": 2, "input": 2}
            path, marker = max(markers, key=lambda item: (order.get(str(item[0][0]), -1),
                tuple(x if isinstance(x, int) else -1 for x in item[0][1:])))
            node = wire.at(new, path)
            if not isinstance(node, dict) or any(node.get(k) != marker.get(k) for k in ("prompt_cache_breakpoint", "cache_control")):
                return False
            # Compare the last marked prefix after removing cache annotations,
            # which are not model content. The input/output budget is excluded.
            left = wire.clean_request(a.encoded, finalize=False)
            right = wire.clean_request(encoded, finalize=False)
            old_prefix = _provider_prefix(thaw_json(left.payload), path, instructions_are_suffix=left.instructions_are_suffix)
            return old_prefix is not None and old_prefix == _provider_prefix(
                thaw_json(right.payload), path, instructions_are_suffix=right.instructions_are_suffix)

    def prove_native_compact(self, epoch: str, binding: str, evidence: NativeCacheMarkerEvidence | None) -> bool:
        with self.lock:
            if not self.compact_valid(epoch, binding):
                return False
            anchor = self.anchor
            return bool(anchor is not None and isinstance(anchor.native, NativeKeepaliveMaterial) and anchor.native.proves_compact(evidence))

    def consume_native_compact(self, epoch: str, binding: str, evidence: NativeCacheMarkerEvidence | None) -> bool:
        with self.lock:
            if not self.prove_native_compact(epoch, binding, evidence):
                return False
            self.anchor = None
            return True


class NativeCacheKeepalive(CacheKeepalive):
    """Native FF account owns the paid actions; Python retains carrier/UI values only."""

    def __init__(self, host: NativeModelHost, *, strict_carrier: bool = False) -> None:
        super().__init__()
        if not host.owns_keepalive_account:
            raise RuntimeError("native-only model requires the native keepalive account")
        self.host = host
        self.strict_carrier = strict_carrier

    def _apply(self, action: int, *, anchor: KeepaliveAnchor | None = None, epoch: str = "", binding: str = "",
               now: float | None = None, started_at: float = 0., profile: KeepaliveProfile | None = None,
               usage: LLMUsageIR | None = None, accepted: bool = False, provider: str = "", rejection: str = "",
               carrier: NativeKeepaliveToken | None = None) -> KeepaliveAccountValue:
        terms = (profile.read_multiplier, profile.write_multiplier, profile.output_multiplier, profile.input_price,
                 profile.ttl_seconds, profile.output_limit) if profile else (0., 0., 0., 0., 0, 0)
        facts = usage or LLMUsageIR()
        token = carrier or (anchor.native.token if anchor is not None and isinstance(anchor.native, NativeRetainedKeepaliveMaterial) else 0)
        return self.host.keepalive_account((action, anchor.account_id if anchor else 0,
            anchor.epoch if anchor else epoch, anchor.binding if anchor else binding,
            time.monotonic() if now is None else now, started_at, terms,
            (facts.input_tokens, facts.uncached_input_tokens, facts.cached_input_tokens, facts.cache_write_input_tokens,
             facts.output_tokens, facts.final, facts.cache_partition_reported, facts.has("output_tokens"),
             bool(facts.usage_anomaly), facts.cost_reported, facts.cost),
            accepted, provider, rejection, int(token) if self.strict_carrier else 0))

    @staticmethod
    def _sync(anchor: KeepaliveAnchor, value: KeepaliveAccountValue) -> None:
        if value[2] != anchor.account_id:
            raise RuntimeError("native keepalive receipt identity changed")
        _, _, _, anchor.attempts, anchor.renewals, _, anchor.target, anchor.uncached_tail, anchor.expires_at, anchor.spent, anchor.last_cost, terms, _, anchor.stopped, anchor.in_flight, anchor.compact_claimed, _ = value
        read, write, output, price, ttl, output_limit = terms
        anchor.profile = KeepaliveProfile(read, write, output, ttl, output_limit, price)

    def capture(self, *, epoch: str, endpoint_id: str, binding: str, scope_key: str,
                turn_id: str, encoded: EncodedRequest | None = None, plan_sequence: int = 0,
                profile: KeepaliveProfile, usage: LLMUsageIR, started_at: float,
                provider: str, native: KeepaliveMaterial | None = None) -> bool:
        if encoded is not None or not isinstance(native, NativeRetainedKeepaliveMaterial):
            raise ValueError("native keepalive requires an opaque retained carrier")
        with self.lock:
            value = self._apply(0, epoch=epoch, binding=binding, started_at=started_at,
                                profile=profile, usage=usage, provider=provider, carrier=native.token)
            self.anchor = None
            if not value[1]:
                return False
            anchor = KeepaliveAnchor(epoch, endpoint_id, binding, scope_key, plan_sequence, turn_id,
                None, profile, value[6], value[7], value[8], provider, native=native, account_id=value[2])
            self._sync(anchor, value)
            self.anchor = anchor
            return True

    def discard_native_observation(self) -> None:
        """The model lane has already retired the actual account/carrier."""
        with self.lock:
            self.anchor = None

    def clear(self) -> KeepaliveAnchor | None:
        with self.lock:
            previous = self.anchor
            if previous is not None:
                self._apply(1)
                self.anchor = None
            return previous

    def retire_inactive_anthropic(self) -> NativeKeepaliveToken | None:
        with self.lock:
            anchor = self.anchor
            if anchor is None or not isinstance(anchor.native, NativeAnthropicKeepaliveMaterial):
                return None
            value = self._apply(9, anchor=anchor)
            self._sync(anchor, value)
            if not value[-1]:
                return None
            material, anchor.native = anchor.native, None
            return material.token

    def snapshot(self, binding: str) -> dict[str, Any]:
        with self.lock:
            anchor = self.anchor
            now = time.monotonic()
            value = self._apply(2, binding=binding, now=now) if anchor is not None else None
            if anchor is None or value is None or not value[1]:
                return {"eligible": False, "reason": "no_matching_keepalive_anchor"}
            self._sync(anchor, value)
            decision = ("stop", "keepalive", "compact")[value[12]]
            return {"eligible": decision != "stop", "anchor_epoch": anchor.epoch, "endpoint_id": anchor.endpoint_id,
                    "turn_id": anchor.turn_id, "anchor_ttl_seconds": anchor.profile.ttl_seconds,
                    "anchor_remaining_ttl_seconds": max(0., anchor.expires_at - now), "prefix_tokens": anchor.target,
                    "context_tokens": anchor.target, "attempts": anchor.attempts, "renewals": anchor.renewals,
                    "max_actions": value[5], "estimated_cost": anchor.spent * anchor.profile.input_price / 1_000_000,
                    "decision": decision, "reason": anchor.stopped or decision}

    def begin(self, epoch: str, binding: str) -> KeepaliveAnchor | None:
        with self.lock:
            anchor = self.anchor
            if anchor is None:
                return None
            value = self._apply(3, epoch=epoch, binding=binding)
            if not value[1]:
                return None
            self._sync(anchor, value)
            return anchor

    def current_heartbeat(self, anchor: KeepaliveAnchor) -> bool:
        with self.lock:
            return self._apply(4, anchor=anchor)[1]

    def settle(self, a: KeepaliveAnchor, usage: LLMUsageIR, *, started_at: float,
               accepted: bool, provider: str, rejection_reason: str = "") -> bool:
        with self.lock:
            value = self._apply(5, anchor=a, started_at=started_at, usage=usage,
                                accepted=accepted, provider=provider, rejection=rejection_reason)
            self._sync(a, value)
            return value[1]

    def claim_compact(self, epoch: str, binding: str) -> bool:
        with self.lock:
            value = self._apply(6, epoch=epoch, binding=binding)
            if value[1] and self.anchor is not None:
                self._sync(self.anchor, value)
            return value[1]

    def compact_valid(self, epoch: str, binding: str) -> bool:
        with self.lock:
            return self._apply(7, epoch=epoch, binding=binding)[1]

    def consume_anthropic_compact(self, epoch: str, binding: str, token: NativeKeepaliveToken) -> bool:
        with self.lock:
            if self.anthropic_compact_token(epoch, binding) != token:
                return False
            if not self._apply(8, epoch=epoch, binding=binding)[1]:
                return False
            self.anchor = None
            return True

    def discard_anthropic_compact(self, token: NativeKeepaliveToken) -> None:
        with self.lock:
            a = self.anchor
            if a is not None and isinstance(a.native, NativeAnthropicKeepaliveMaterial) and a.native.token == token:
                self.clear()

    def consume_native_compact(self, epoch: str, binding: str, evidence: NativeCacheMarkerEvidence | None) -> bool:
        with self.lock:
            if not self.prove_native_compact(epoch, binding, evidence):
                return False
            if not self._apply(8, epoch=epoch, binding=binding)[1]:
                return False
            self.anchor = None
            return True

    def prove_compact(self, epoch: str, binding: str, encoded: EncodedRequest) -> bool:
        raise RuntimeError("native keepalive refuses a portable compact carrier")
