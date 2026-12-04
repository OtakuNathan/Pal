"""Native Anthropic heartbeat carrier: exact marked wire, no economic replan."""
from dataclasses import replace
import json

import pytest

from pal.llm.ir import LLMUsageIR, ThinkingLevel, WireShape
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.shapes.anthropic_messages import AnthropicMessagesCodec
from pal.shared.json_values import thaw_json
from tests.test_prompt_cache_policy import _explicit_context, _request, _active_tool_request
from tests.isolated_demo.developer.test_native_lr_projection import build, entry, exchange, stamp  # noqa: F401


def context(gateway):
    return _explicit_context(WireShape.ANTHROPIC_MESSAGES, "endpoint", "offline",
        provider_id="OpenRouter" if gateway else "Anthropic",
        base_url="https://openrouter.ai/api" if gateway else "https://api.anthropic.com",
        capabilities={"prompt_cache": {"mode": "explicit", "minimum_tokens": 1024}})


def wire(encoded):
    return {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}


def capture(step, turn="turn", **kwargs):
    return {**step, "capture_keepalive": True, "cache_turn": turn, "frontier_turn": turn, **kwargs}


@pytest.mark.parametrize("gateway", [False, True])
@pytest.mark.parametrize("retained", [False, True])
@pytest.mark.parametrize("streaming", [False, True])
def test_native_anthropic_heartbeat_reuses_exact_wire_after_turn_retirement(build, gateway, retained, streaming):
    codec, ctx = AnthropicMessagesCodec(), context(gateway)
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    request = replace(_active_tool_request(_request()), metadata={"turn_id": "turn"})
    raw = codec.encode(request, ctx)
    plan = co.plan(request, ctx, raw)
    encoded = co.inject(raw, plan)
    heartbeat = codec.prepare_keepalive(encoded, ctx)
    assert heartbeat is not None and encoded.applied_cache_breakpoint_message_ids
    generation = wire(encoded)
    if streaming:
        generation["stream"] = True
    first = (entry("seal", replace(request, messages=request.messages[2:], metadata={}), segment=request.messages[:2],
                   left_stamp=stamp(1), streaming=streaming)
             if retained else entry("full", replace(request, metadata={}), streaming=streaming))
    steps = [
        capture(first, probe_keepalive_before_accept=True),
        {"action": "retire_cache_turn", "turn": "turn"},
        {"action": "keepalive"},
        {"action": "keepalive", "fail_join": True},
        {"action": "keepalive"},
        {"action": "keepalive_drop_prepared"},
        {"action": "keepalive_refused"},
        {"action": "retire_cache_turn", "turn": "turn"},
    ]
    mode = "anthropic-economic-keepalive-gateway" if gateway else "anthropic-economic-keepalive"
    metrics, seen = exchange(build, WireShape.ANTHROPIC_MESSAGES, steps, marker=mode,
                             fail_at=(2,), real_sse=streaming, heartbeat_response=True)
    assert [json.loads(item) for item in seen] == [generation, *([wire(heartbeat)] * 3)]
    assert metrics[0]["keepalive_offered"] and metrics[0]["chunked"]
    assert metrics[1]["retired"] == 1 and metrics[1]["admissions"] == 0
    for row in metrics[2:5]:
        assert row["chunked"] and row["sealed"] == 0 and row["reused"] == row["submitted"]
        assert row["admissions"] == 1
    for index in (2, 4):
        usage = metrics[index]["keepalive_usage"]
        assert usage["cached_input_tokens"] == 4000 and usage["output_tokens"] == 0
        assert usage["cache_write_input_tokens"] == 0 and usage["final"]
    assert metrics[3]["keepalive_usage"]["failure"] == 5
    assert all(row["admissions"] == 0 for row in metrics[5:])
    assert metrics[-1]["retired"] == 0  # heartbeats did not reopen the Book


@pytest.mark.parametrize("gateway", [False, True])
def test_native_heartbeat_rejected_generation_and_unsupported_policy_never_publish(build, gateway):
    codec, ctx = AnthropicMessagesCodec(), context(gateway)
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    base = _request()
    manual = replace(base, policy=replace(base.policy, max_output_tokens=2048, thinking_level=ThinkingLevel.HIGH,
                                         thinking_budget_tokens=1024))
    from pal.shared.tool_protocol import ToolDefinitionIR
    from pal.llm.ir import TextPartIR
    forced = replace(base, tools=(ToolDefinitionIR("lookup", "fixture", {"type": "object"}),),
                     policy=replace(base.policy, tool_choice="required"))
    small = replace(base, messages=tuple(replace(m, parts=(TextPartIR("small"),)) for m in base.messages))
    expected = []
    steps = []
    offer_indices, refusal_indices = [], []
    for index, (request, rejected) in enumerate(((base, False), (base, True), (manual, False), (forced, False), (small, False))):
        turn = f"turn-{index}"
        request = replace(request, metadata={"turn_id": turn})
        raw = codec.encode(request, ctx)
        plan = co.plan(request, ctx, raw)
        encoded = co.inject(raw, plan)
        expected.append(wire(encoded))
        if index in (2, 3):
            assert codec.prepare_keepalive(encoded, ctx) is None
        if index == 4:
            assert not encoded.applied_cache_breakpoint_message_ids
        if not rejected:
            co.record_success(plan, LLMUsageIR(reported=True),
                              applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
        offer_indices.append(len(steps))
        steps.append(capture(entry("full", replace(request, metadata={})), turn, reject_response=rejected, probe_keepalive_before_accept=True))
        if index:
            refusal_indices.extend((len(steps), len(steps) + 1))
            steps.append({"action": "keepalive_refused", "candidate": True})
            steps.append({"action": "keepalive_refused"})  # old accepted carrier retired at new capture
    mode = "anthropic-economic-keepalive-gateway" if gateway else "anthropic-economic-keepalive"
    metrics, seen = exchange(build, WireShape.ANTHROPIC_MESSAGES, steps, marker=mode, heartbeat_response=True)
    assert [json.loads(item) for item in seen] == expected
    assert metrics[offer_indices[0]]["keepalive_offered"]
    assert all(not metrics[index]["keepalive_offered"] for index in offer_indices[1:])
    assert all(metrics[index]["admissions"] == 0 for index in refusal_indices)


@pytest.mark.parametrize("gateway", [False, True])
def test_native_heartbeat_keeps_shared_large_wire_across_projection_replacement(build, gateway):
    from pal.llm.ir import MessageRole, PromptRegionIR
    from tests.isolated_demo.developer.test_native_lr_projection import text

    codec, ctx = AnthropicMessagesCodec(), context(gateway)
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    base = _request()
    large = text(MessageRole.USER, 'large frozen row "quoted" 中文 ' * 60_000, "large-left",
                 region=PromptRegionIR.SETTLED_HISTORY)
    frozen = (base.messages[0], large)
    request = replace(base, messages=(*frozen, *base.messages[2:]), metadata={"turn_id": "resident-turn"})
    right = replace(request, messages=request.messages[2:], metadata={})
    expected = []
    for _ in range(2):
        raw = codec.encode(request, ctx)
        plan = co.plan(request, ctx, raw)
        encoded = co.inject(raw, plan)
        expected.append(wire(encoded))
        co.record_success(plan, LLMUsageIR(reported=True),
                          applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
    heartbeat = codec.prepare_keepalive(encoded, ctx)
    assert heartbeat is not None
    # A side question changes the retained projection, but may not replace
    # the resident accepted heartbeat carrier.
    other = replace(base, logical_scope_id="pal:btw", metadata={"turn_id": "side"})
    other_raw = codec.encode(other, ctx)
    other_plan = co.plan(other, ctx, other_raw)
    other_encoded = co.inject(other_raw, other_plan)
    expected.append(wire(other_encoded))
    steps = [
        {**entry("seal", right, segment=frozen, left_stamp=stamp(1)), "cache_turn": "resident-turn", "frontier_turn": "resident-turn"},
        capture(entry("reuse", right), "resident-turn"),
        capture(entry("seal", replace(other, messages=other.messages[2:], metadata={}), segment=other.messages[:2],
                      left_stamp=stamp(2, 1)), "side"),
        {"action": "retire_cache_turn", "turn": "resident-turn"},
        {"action": "keepalive"},
    ]
    mode = "anthropic-economic-keepalive-gateway" if gateway else "anthropic-economic-keepalive"
    metrics, seen = exchange(build, WireShape.ANTHROPIC_MESSAGES, steps, marker=mode, heartbeat_response=True)
    assert [json.loads(item) for item in seen] == [*expected, wire(heartbeat)]
    assert metrics[1]["keepalive_offered"] and not metrics[2]["keepalive_offered"]
    assert metrics[1]["reused"] > 1_000_000
    assert metrics[1]["sealed"] < 20_000
    assert metrics[4]["sealed"] == 0 and metrics[4]["reused"] == metrics[4]["submitted"]


@pytest.mark.parametrize("gateway", [False, True])
def test_delayed_accepted_other_turn_cannot_overwrite_latest_heartbeat(build, gateway):
    codec, ctx = AnthropicMessagesCodec(), context(gateway)
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    old = replace(_request(), metadata={"turn_id": "old"})
    latest = replace(_active_tool_request(old), metadata={"turn_id": "latest"})
    expected = []
    for request in (old, latest):
        raw = codec.encode(request, ctx)
        plan = co.plan(request, ctx, raw)
        encoded = co.inject(raw, plan)
        expected.append(wire(encoded))
    heartbeat = codec.prepare_keepalive(encoded, ctx)
    assert heartbeat is not None
    steps = [
        capture(entry("full", replace(old, metadata={}), defer=True), "old"),
        capture(entry("full", replace(latest, metadata={})), "latest"),
        {"action": "join_pending"},
        {"action": "keepalive"},
    ]
    mode = "anthropic-economic-keepalive-gateway" if gateway else "anthropic-economic-keepalive"
    metrics, seen = exchange(build, WireShape.ANTHROPIC_MESSAGES, steps, marker=mode, heartbeat_response=True)
    actual = [json.loads(item) for item in seen]
    assert actual[-1] == wire(heartbeat)
    assert all(item in actual[:2] for item in expected)
    assert metrics[1]["keepalive_offered"] and not metrics[2]["keepalive_offered"]
    assert metrics[3]["sealed"] == 0 and metrics[3]["admissions"] == 1
