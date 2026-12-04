"""Native marker accounting consumes bounded receipts, never settled payloads."""
from dataclasses import replace

import pytest

from pal.llm import cache_wire
from pal.llm.cache_policy import CacheProfileError, native_response_marker_policy
from pal.llm.ir import (
    GenerationPolicyIR, LLMMessageIR, LLMRequestIR, LLMUsageIR, MessageRole,
    NativeHistoryBatch, NativeHistoryFacts, NativeHistoryProjection, NativeProjectedMessages,
    PromptRegionIR, TextPartIR, WireShape,
)
from pal.llm.native_model_service import NativeCacheMarkerEvidence, NativeCacheMarkerPoint, MarkerMode, MarkerLane, MarkerLabel, MarkerRoot
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.shapes import codec_for_shape
from tests.test_cache_tail import context


def message(identity, role, region, *, continuity=False):
    return LLMMessageIR(role, (TextPartIR(identity * 10),), message_id=identity, prompt_region=region,
                        metadata={"continuity_part_index": 0} if continuity else {})


def request():
    return LLMRequestIR((
        message("stable", MessageRole.SYSTEM, PromptRegionIR.STABLE_SYSTEM),
        message("anchor", MessageRole.USER, PromptRegionIR.SETTLED_HISTORY, continuity=True),
        message("settled", MessageRole.USER, PromptRegionIR.SETTLED_HISTORY),
        message("dynamic", MessageRole.DEVELOPER, PromptRegionIR.ACTIVE_DYNAMIC),
    ), (), GenerationPolicyIR(100), logical_scope_id="pal:resident", metadata={"turn_id": "turn"})


def oracle(req, ctx):
    """Fixture receipt identical to portable semantics; actual native receipts tested separately."""
    coordinator = PromptCacheCoordinator()
    plan = coordinator.plan(req, ctx, codec_for_shape(ctx.wire_shape).encode(req, ctx))
    assert plan.prepared_encoded is not None
    policy = native_response_marker_policy(ctx)
    assert policy is not None
    points = []
    for point in plan.breakpoints:
        boundary = cache_wire.boundary_at(plan.prepared_encoded, point.message_id, point.path)
        assert boundary is not None
        _, item, lane, block = point.path
        index = req.message_ids().index(point.message_id)
        points.append(NativeCacheMarkerPoint(MarkerLabel[point.label.upper()], MarkerLane[lane.upper()], item, block,
            index, req.messages[index].role not in {MessageRole.SYSTEM, MessageRole.DEVELOPER},
            point.message_id, boundary.fingerprint, boundary.coordinate))
    return NativeCacheMarkerEvidence(MarkerMode[policy.mode.upper()], policy.gateway, policy.lookup_limit,
        plan.cache_key, plan.estimated_prefix_tokens, max((span.estimated_cache_prefix_tokens for span in plan.prepared_encoded.message_spans), default=0),
        plan.prepared_encoded.instructions_are_suffix, tuple(points))


def reserve(coordinator, req, ctx, identity):
    return coordinator.prepare_native_attempt(req, ctx, identity, marker_evidence=True)


def bind(coordinator, req, ctx, identity, evidence):
    plan, diagnostics = reserve(coordinator, req, ctx, identity)
    bound = coordinator.bind_native_markers(plan, req, ctx, evidence, request_id=identity, diagnostics=diagnostics)
    return bound, diagnostics


def test_frozen_anchor_receipt_is_bounded_and_materializes_only_on_cold_reader():
    req, ctx = request(), context("hybrid")
    evidence = oracle(req, ctx)
    reads = []
    settled = req.messages[1:3]
    batch = NativeHistoryBatch(1, 1, ("anchor", "settled"), object(), NativeHistoryFacts(False, False, False, False, ()))
    def read():
        reads.append(True)
        return settled
    view = NativeProjectedMessages(req.messages[:1], (batch,), req.messages[3:], read)
    lazy = replace(req, messages=view, native_history_projection=NativeHistoryProjection(1, (batch,), view))
    co = PromptCacheCoordinator()
    bound, diag = bind(co, lazy, ctx, "request", evidence)
    assert not reads and not view.materialized
    assert not bound.admission.observed and bound.prepared_encoded is None
    co.submit_attempt(bound, request_id="request", diagnostics=diag)
    usage = LLMUsageIR(input_tokens=100, cached_input_tokens=100, reported=True,
                       reported_fields=("input_tokens", "cached_input_tokens"), final=True)
    co.record_success(bound, usage, request_id="request",
        applied_cache_breakpoint_message_ids=tuple(point.message_id for point in evidence.points), **diag)
    assert not reads and not view.materialized
    assert not co.confirmed_anchor_request(logical_scope_id=req.logical_scope_id)
    assert bound.reminder is not None
    reminder = co.reminder_snapshot(logical_scope_id=req.logical_scope_id, binding=bound.reminder.binding)
    assert reminder["eligible"] and reminder["context_tokens"] == 100
    anchor = co.eligible_anchor_request(logical_scope_id=req.logical_scope_id)
    assert anchor["anchor_message_id"] == "anchor" and not anchor["read_confirmed"]
    assert anchor["request"].messages == req.messages[:2] and reads == [True]


@pytest.mark.parametrize("bad", ["missing", "mode", "gateway", "limit", "key", "identity", "position", "root"])
def test_mismatched_marker_receipt_refuses_before_submission(bad):
    req, ctx = request(), context()
    evidence = oracle(req, ctx)
    if bad == "missing":
        other = None
    elif bad == "mode":
        other = replace(evidence, mode=MarkerMode.HYBRID)
    elif bad == "gateway":
        other = replace(evidence, gateway=not evidence.gateway)
    elif bad == "limit":
        other = replace(evidence, lookup_limit=99)
    elif bad == "root":
        other = replace(evidence, root=MarkerRoot.MESSAGES)
    elif bad == "key":
        other = replace(evidence, cache_key="pal-" + "0" * 48)
    else:
        point = evidence.points[0]
        other = replace(evidence, points=(replace(point, **({"message_id": "wrong"} if bad == "identity" else {"message_position": len(req.messages)})), *evidence.points[1:]))
    co = PromptCacheCoordinator()
    plan, diag = reserve(co, req, ctx, "request")
    with pytest.raises(CacheProfileError, match="does not match"):
        co.bind_native_markers(plan, req, ctx, other, request_id="request", diagnostics=diag)
    with pytest.raises(CacheProfileError, match="unbound"):
        co.submit_attempt(plan, request_id="request", diagnostics=diag)
    assert not plan.admission.observed and not co.eligible_anchor_request(logical_scope_id=req.logical_scope_id)


def test_closed_turn_and_evicted_scope_refuse_pending_receipt():
    req, ctx = request(), context()
    evidence = oracle(req, ctx)
    co = PromptCacheCoordinator(max_scope_count=1)
    first, diag = reserve(co, req, ctx, "first")
    reserve(co, replace(req, logical_scope_id="unrelated"), ctx, "unrelated")
    with pytest.raises(CacheProfileError, match="scope changed"):
        co.bind_native_markers(first, req, ctx, evidence, request_id="first", diagnostics=diag)
    pending, diag = reserve(co, req, ctx, "pending")
    co.end_turn("turn")
    with pytest.raises(CacheProfileError, match="scope changed"):
        co.bind_native_markers(pending, req, ctx, evidence, request_id="pending", diagnostics=diag)


def test_overlapping_bindings_admit_once_without_displacing_newest_anchor():
    req, ctx = request(), context()
    second = replace(req, messages=(*req.messages[:3],
        message("new", MessageRole.USER, PromptRegionIR.ACTIVE_INPUT), req.messages[-1]))
    co = PromptCacheCoordinator()
    first, first_diag = reserve(co, req, ctx, "first")
    latest, latest_diag = reserve(co, second, ctx, "latest")
    latest = co.bind_native_markers(latest, second, ctx, oracle(second, ctx), request_id="latest", diagnostics=latest_diag)
    first = co.bind_native_markers(first, req, ctx, oracle(req, ctx), request_id="first", diagnostics=first_diag)
    for _ in range(2):
        co.submit_attempt(first, request_id="first", diagnostics=first_diag)
        co.submit_attempt(latest, request_id="latest", diagnostics=latest_diag)
    assert co.eligible_anchor_request(logical_scope_id=req.logical_scope_id)["anchor_message_id"] == "new"
    assert len(co.snapshot()["recent_attempts"]) == 2
    assert all(record["transport_admitted"] for record in co.snapshot()["recent_attempts"])


def test_transient_scope_receipt_does_not_replace_resident_anchor():
    req, ctx = request(), context()
    co = PromptCacheCoordinator()
    primary, _ = bind(co, req, ctx, "primary", oracle(req, ctx))
    before = co.eligible_anchor_request(logical_scope_id=req.logical_scope_id)
    transient = replace(req, metadata={**req.metadata, "transient_history": True, "projection_scope_id": "btw"})
    side, diag = bind(co, transient, ctx, "transient", oracle(transient, ctx))
    assert side.scope_key != primary.scope_key and side.cache_key == primary.cache_key
    assert side.reminder is None and diag["operation"] == "btw"
    assert co.eligible_anchor_request(logical_scope_id=req.logical_scope_id) == before


def test_marker_policy_is_responses_only_and_older_route_refuses():
    req, ctx = request(), context()
    assert native_response_marker_policy(context(shape=WireShape.OPENAI_COMPLETION)) is None
    assert native_response_marker_policy(context("implicit")) is None
    with pytest.raises(CacheProfileError, match="supported cache policy"):
        PromptCacheCoordinator().prepare_native_attempt(req, ctx, "legacy")


def test_authored_continuity_evidence_survives_native_bridge_without_local_metadata():
    from pal.llm.native_model_invocation import _sanitize_message
    value = request().messages[1]
    value = replace(value, metadata={**value.metadata, "continuity_id": "local-only", "conversation_timestamp": "local"})
    assert _sanitize_message(value).metadata == {}
    assert _sanitize_message(value, marker_evidence=True).metadata == {"continuity_part_index": 0}
    non_anchor = replace(value, metadata={"continuity_part_index": 1})
    assert _sanitize_message(non_anchor, marker_evidence=True).metadata == {}


def test_marker_receipt_root_contract_retains_legacy_responses_and_rejects_mixed_roots():
    from pal.llm.transport_contracts import LLMTransportError
    key = "pal-" + "a" * 48
    fingerprint = "b" * 64
    legacy = (0, 0, 0, 0, 0, 1, "m", fingerprint, 9)
    header = (0, 0, 4, key, 9, 12, 0)
    assert NativeCacheMarkerEvidence.read((*header, (legacy,))).points[0].path == ("input", 0, "content", 0)
    enriched = (*legacy, "user", 0)
    assert NativeCacheMarkerEvidence.read((*header, (enriched,))).root is MarkerRoot.INPUT
    chat = (*legacy, "user", 0, int(MarkerRoot.MESSAGES))
    normalized_larger = (0, 0, 4, key, 9, 7, 0)
    evidence = NativeCacheMarkerEvidence.read((*normalized_larger, (chat,), int(MarkerRoot.MESSAGES)))
    assert evidence.estimated_prefix_tokens == 9 and evidence.estimated_context_tokens == 7
    assert evidence.points[0].path == ("messages", 0, "content", 0)
    with pytest.raises(LLMTransportError):
        NativeCacheMarkerEvidence.read((*header, (chat,), int(MarkerRoot.INPUT)))
    with pytest.raises(LLMTransportError):
        NativeCacheMarkerEvidence.read((*header, (legacy,), int(MarkerRoot.MESSAGES)))
    with pytest.raises(LLMTransportError):
        NativeCacheMarkerEvidence.read((*normalized_larger, (legacy,)))
