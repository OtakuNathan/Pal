from __future__ import annotations

from dataclasses import replace

from pal.llm.ir import (
    GenerationPolicyIR,
    LLMMessageIR,
    LLMRequestIR,
    LLMUsageIR,
    MessageRole,
    PromptRegionIR,
    TextPartIR,
    WireShape,
)
from pal.llm.prompt_cache import (
    PromptCacheCoordinator,
    PromptCacheDialect,
    PromptCachePlan,
)
from pal.llm.shapes.base import ShapeContext as _ShapeContext

from pal.llm.shapes.anthropic_messages import AnthropicMessagesCodec
from pal.llm.shapes.openai_response import OpenAIResponseCodec
from pal.llm.shapes.openai_completion import OpenAICompletionCodec
from pal.shared.json_values import thaw_json
from pal.shared.tool_protocol import ToolCallIR, ToolDefinitionIR, ToolResultIR


def _explicit_context(*args, **kwargs):
    context = _ShapeContext(*args, **kwargs)
    from pal.llm.cache_policy import available_modes
    if "explicit" in available_modes(context) and not (context.capabilities.get("prompt_cache") or {}).get("dialect"):
        context = replace(context, capabilities={**context.capabilities, "prompt_cache": {**context.capabilities.get("prompt_cache", {}), "mode": "explicit"}})
    return context


def _request() -> LLMRequestIR:
    return LLMRequestIR(
        messages=(
            LLMMessageIR(
                MessageRole.SYSTEM,
                (TextPartIR("stable " * 900),),
                prompt_region=PromptRegionIR.STABLE_SYSTEM,
            ),
            LLMMessageIR(
                MessageRole.USER,
                (TextPartIR("history " * 900),),
                prompt_region=PromptRegionIR.SETTLED_HISTORY,
            ),
            LLMMessageIR(
                MessageRole.USER,
                (TextPartIR("current " * 900),),
                prompt_region=PromptRegionIR.ACTIVE_INPUT,
            ),
            LLMMessageIR(
                MessageRole.DEVELOPER,
                (TextPartIR("dynamic reminder"),),
                semantic_kind="runtime_reminder",
                prompt_region=PromptRegionIR.ACTIVE_DYNAMIC,
            ),
        ),
        tools=(),
        policy=GenerationPolicyIR(max_output_tokens=128),
        logical_scope_id="pal:resident",
    )


def _next_request(request: LLMRequestIR) -> LLMRequestIR:
    return replace(
        request,
        messages=(
            request.messages[0],
            request.messages[1],
            replace(
                request.messages[2],
                prompt_region=PromptRegionIR.SETTLED_HISTORY,
            ),
            LLMMessageIR(
                MessageRole.ASSISTANT,
                (TextPartIR("reply " * 200),),
                prompt_region=PromptRegionIR.SETTLED_HISTORY,
            ),
            LLMMessageIR(
                MessageRole.USER,
                (TextPartIR("next " * 200),),
                prompt_region=PromptRegionIR.ACTIVE_INPUT,
            ),
            request.messages[-1],
        ),
    )


def _active_tool_request(request: LLMRequestIR, *, suffix: str = "one") -> LLMRequestIR:
    call_id = f"call-{suffix}"
    return replace(
        request,
        messages=(
            request.messages[0],
            request.messages[1],
            request.messages[2],
            LLMMessageIR(
                MessageRole.ASSISTANT,
                (ToolCallIR(call_id, "probe", {"suffix": suffix}),),
                prompt_region=PromptRegionIR.ACTIVE_HISTORY,
            ),
            LLMMessageIR(
                MessageRole.TOOL,
                (
                    ToolResultIR(
                        call_id=call_id,
                        name="probe",
                        content=("result " * 900),
                        ok=True,
                    ),
                ),
                prompt_region=PromptRegionIR.ACTIVE_HISTORY,
            ),
            request.messages[-1],
        ),
    )


def _extend_active_tool_request(
    request: LLMRequestIR,
    *,
    suffix: str,
) -> LLMRequestIR:
    call_id = f"call-{suffix}"
    return replace(
        request,
        messages=(
            *request.messages[:-1],
            LLMMessageIR(
                MessageRole.ASSISTANT,
                (ToolCallIR(call_id, "probe", {"suffix": suffix}),),
                prompt_region=PromptRegionIR.ACTIVE_HISTORY,
            ),
            LLMMessageIR(
                MessageRole.TOOL,
                (
                    ToolResultIR(
                        call_id=call_id,
                        name="probe",
                        content=(f"result-{suffix} " * 900),
                        ok=True,
                    ),
                ),
                prompt_region=PromptRegionIR.ACTIVE_HISTORY,
            ),
            request.messages[-1],
        ),
    )


def _record_success(
    coordinator: PromptCacheCoordinator,
    plan: PromptCachePlan,
    usage: LLMUsageIR,
    *,
    applied_cache_breakpoint_message_ids: tuple[str, ...] | None = None,
) -> None:
    applied = (
        tuple(item.message_id for item in plan.breakpoints)
        if applied_cache_breakpoint_message_ids is None
        else applied_cache_breakpoint_message_ids
    )
    coordinator.record_success(
        plan,
        usage,
        applied_cache_breakpoint_message_ids=applied,
    )


def test_openai_responses_explicit_cache_is_injected_centrally() -> None:
    request = _request()
    context = _explicit_context(
        wire_shape=WireShape.OPENAI_RESPONSE,
        endpoint_id="openai",
        model_id="gpt-5.6-sol",
        provider_id="OpenAI",
        base_url="https://api.openai.com/v1",
    )
    coordinator = PromptCacheCoordinator()

    plan = coordinator.plan(request, context)
    encoded = coordinator.inject(OpenAIResponseCodec().encode(request, context), plan)
    payload = thaw_json(encoded.payload)

    assert plan.dialect == PromptCacheDialect.OPENAI_RESPONSES_EXPLICIT
    assert [item.label for item in plan.breakpoints] == [
        "stable", "anchor_fixed", "tail_current",
    ]
    assert encoded.extra_body["prompt_cache_key"].startswith("pal-")
    assert encoded.extra_body["prompt_cache_options"] == {"mode": "explicit", "ttl": "30m"}
    marked = [
        block
        for item in payload["input"]
        for block in item.get("content", [])
        if isinstance(block, dict) and "prompt_cache_breakpoint" in block
    ]
    assert len(marked) == 3
    assert set(encoded.applied_cache_breakpoint_message_ids) == {
        item.message_id for item in plan.breakpoints
    }
    reminder = payload["input"][-1]
    assert reminder["role"] == "developer"
    assert "prompt_cache_breakpoint" not in reminder["content"][0]
    current = next(
        item
        for item in payload["input"]
        if item.get("role") == "user"
        and str(item.get("content", [{}])[0].get("text") or "").startswith("current ")
    )
    assert "prompt_cache_breakpoint" in current["content"][0]


def test_openrouter_gpt56_uses_explicit_cache_and_sticky_session() -> None:
    request = _request()
    context = _explicit_context(
        wire_shape=WireShape.OPENAI_RESPONSE,
        endpoint_id="openrouter",
        model_id="openai/gpt-5.6-sol",
        provider_id="OpenRouter",
        base_url="https://openrouter.ai/api/v1",
    )
    coordinator = PromptCacheCoordinator()

    plan = coordinator.plan(request, context)
    encoded = coordinator.inject(OpenAIResponseCodec().encode(request, context), plan)
    payload = thaw_json(encoded.payload)

    assert plan.dialect == PromptCacheDialect.OPENROUTER_OPENAI_EXPLICIT
    assert plan.decision == "session_chase_tail"
    assert [item.label for item in plan.breakpoints] == [
        "stable", "anchor_fixed", "tail_current",
    ]
    assert encoded.extra_body["session_id"] == encoded.extra_body["prompt_cache_key"]
    assert encoded.extra_body["prompt_cache_key"].startswith("pal-")
    assert encoded.extra_body["prompt_cache_options"] == {"mode": "explicit", "ttl": "30m"}
    marked = [
        block
        for item in payload["input"]
        for block in item.get("content", [])
        if isinstance(block, dict) and "prompt_cache_breakpoint" in block
    ]
    assert len(marked) == 3


def test_gpt6_astra_uses_explicit_cache_for_openai_and_openrouter() -> None:
    request = _request()

    for endpoint_id, provider_id, base_url, expected_dialect in (
        (
            "openai-astra",
            "OpenAI",
            "https://api.openai.com/v1",
            PromptCacheDialect.OPENAI_RESPONSES_EXPLICIT,
        ),
        (
            "openrouter-astra",
            "OpenRouter",
            "https://openrouter.ai/api/v1",
            PromptCacheDialect.OPENROUTER_OPENAI_EXPLICIT,
        ),
    ):
        context = _explicit_context(
            wire_shape=WireShape.OPENAI_RESPONSE,
            endpoint_id=endpoint_id,
            model_id=(
                "openai/gpt-6-astra"
                if provider_id == "OpenRouter"
                else "gpt-6-astra"
            ),
            provider_id=provider_id,
            base_url=base_url,
        )
        coordinator = PromptCacheCoordinator()

        plan = coordinator.plan(request, context)
        encoded = coordinator.inject(
            OpenAIResponseCodec().encode(request, context),
            plan,
        )
        payload = thaw_json(encoded.payload)

        assert plan.dialect == expected_dialect
        assert encoded.extra_body["prompt_cache_key"].startswith("pal-")
        assert encoded.extra_body["prompt_cache_options"] == {
            "mode": "explicit",
            "ttl": "30m",
        }
        assert sum(
            "prompt_cache_breakpoint" in block
            for item in payload["input"]
            for block in item.get("content", [])
            if isinstance(block, dict)
        ) == 3
        if provider_id == "OpenRouter":
            assert (
                encoded.extra_body["session_id"]
                == encoded.extra_body["prompt_cache_key"]
            )


def test_openrouter_pre56_automatic_cache_does_not_report_inert_breakpoints() -> None:
    request = _request()
    # Exercise the actual automatic default. The helper explicitly opts
    # into markers when the endpoint offers the option.
    context = _ShapeContext(
        wire_shape=WireShape.OPENAI_RESPONSE,
        endpoint_id="openrouter",
        model_id="openai/gpt-5.5",
        provider_id="OpenRouter",
        base_url="https://openrouter.ai/api/v1",
    )
    coordinator = PromptCacheCoordinator()

    first = coordinator.plan(request, context)
    _record_success(
        coordinator,
        first,
        LLMUsageIR(
            input_tokens=10_000,
            cache_write_input_tokens=10_000,
            reported=True,
        ),
    )
    second = coordinator.plan(request, context)

    assert second.decision == "provider_automatic"
    assert second.breakpoints == ()


def test_openrouter_gpt56_chat_uses_explicit_cache_and_sticky_session() -> None:
    request = _request()
    context = _explicit_context(
        wire_shape=WireShape.OPENAI_COMPLETION,
        endpoint_id="openrouter-chat",
        model_id="openai/gpt-5.6-luna",
        provider_id="OpenRouter",
        base_url="https://openrouter.ai/api/v1",
    )
    coordinator = PromptCacheCoordinator()

    plan = coordinator.plan(request, context)
    encoded = coordinator.inject(OpenAICompletionCodec().encode(request, context), plan)
    payload = thaw_json(encoded.payload)

    assert plan.dialect == PromptCacheDialect.OPENROUTER_OPENAI_EXPLICIT
    assert encoded.extra_body["session_id"] == encoded.extra_body["prompt_cache_key"]
    assert encoded.extra_body["prompt_cache_options"] == {"mode": "explicit", "ttl": "30m"}
    marked = [
        block
        for message in payload["messages"]
        for block in message.get("content", [])
        if isinstance(block, dict) and "prompt_cache_breakpoint" in block
    ]
    assert len(marked) == 3
    user_blocks = next(
        message["content"]
        for message in payload["messages"]
        if message["role"] == "user"
    )
    assert user_blocks[-1]["text"] == "dynamic reminder"
    assert "prompt_cache_breakpoint" not in user_blocks[-1]
    current_block = next(
        block
        for block in user_blocks
        if str(block.get("text") or "").startswith("current ")
    )
    assert "prompt_cache_breakpoint" in current_block


def test_openrouter_anthropic_messages_keeps_sticky_session_and_breakpoints() -> None:
    request = _request()
    context = _explicit_context(
        wire_shape=WireShape.ANTHROPIC_MESSAGES,
        endpoint_id="openrouter-anthropic",
        model_id="anthropic/claude-sonnet-4",
        provider_id="OpenRouter",
        base_url="https://openrouter.ai/api/v1",
    )
    coordinator = PromptCacheCoordinator()

    plan = coordinator.plan(request, context)
    encoded = coordinator.inject(AnthropicMessagesCodec().encode(request, context), plan)
    payload = thaw_json(encoded.payload)

    assert plan.dialect == PromptCacheDialect.OPENROUTER_ANTHROPIC_EXPLICIT
    assert encoded.extra_body["session_id"].startswith("pal-")
    assert payload["system"][-1]["cache_control"]["ttl"] == "1h"
    assert plan.anchor.decision == "economic_batching"
    assert sum(
        "cache_control" in block
        for message in payload["messages"]
        for block in message["content"]
    ) == 0
    assert all(
        "dynamic reminder" not in str(block.get("text") or "")
        for block in payload["system"]
    )
    assert payload["messages"][-1]["content"][-1]["text"] == "dynamic reminder"
    assert "cache_control" not in payload["messages"][-1]["content"][-1]
    current_block = next(
        block
        for message in payload["messages"]
        for block in message["content"]
        if str(block.get("text") or "").startswith("current ")
    )
    assert "cache_control" not in current_block


def test_openrouter_anthropic_alias_is_classified_by_wire_shape() -> None:
    context = _explicit_context(
        wire_shape=WireShape.ANTHROPIC_MESSAGES,
        endpoint_id="openrouter-anthropic-alias",
        model_id="claude-company-alias",
        provider_id="OpenRouter",
        base_url="https://openrouter.ai/api/v1",
    )

    plan = PromptCacheCoordinator().plan(_request(), context)

    assert plan.dialect == PromptCacheDialect.OPENROUTER_ANTHROPIC_EXPLICIT
    assert plan.breakpoints


def test_routing_key_survives_system_and_tool_face_changes() -> None:
    request = _request()
    context = _explicit_context(
        wire_shape=WireShape.OPENAI_RESPONSE,
        endpoint_id="openrouter",
        model_id="openai/gpt-5.6-sol",
        provider_id="OpenRouter",
        base_url="https://openrouter.ai/api/v1",
    )
    changed = replace(
        request,
        messages=(
            replace(
                request.messages[0],
                parts=(TextPartIR("a different stable system"),),
            ),
            *request.messages[1:],
        ),
        tools=(
            ToolDefinitionIR(
                name="new_tool",
                description="A changed tool face.",
                input_schema={"type": "object"},
            ),
        ),
    )
    coordinator = PromptCacheCoordinator()

    before = coordinator.plan(request, context)
    after = coordinator.plan(changed, context)

    assert before.cache_key == after.cache_key


def test_openai_chat_uses_supported_text_block_breakpoints() -> None:
    request = _request()
    context = _explicit_context(
        wire_shape=WireShape.OPENAI_COMPLETION,
        endpoint_id="openai-chat",
        model_id="gpt-5.6-luna",
        provider_id="OpenAI",
    )
    coordinator = PromptCacheCoordinator()

    plan = coordinator.plan(request, context)
    encoded = coordinator.inject(OpenAICompletionCodec().encode(request, context), plan)
    payload = thaw_json(encoded.payload)

    assert plan.dialect == PromptCacheDialect.OPENAI_CHAT_EXPLICIT
    marked = [
        block
        for message in payload["messages"]
        for block in message.get("content", [])
        if "prompt_cache_breakpoint" in block
    ]
    assert len(marked) == 3


def test_anthropic_cache_control_uses_long_stable_and_short_rolling_ttl() -> None:
    request = _active_tool_request(_request())
    context = _explicit_context(
        wire_shape=WireShape.ANTHROPIC_MESSAGES,
        endpoint_id="anthropic",
        model_id="claude-sonnet",
        provider_id="Anthropic",
    )
    coordinator = PromptCacheCoordinator(rolling_net_threshold_tokens=0)

    plan = coordinator.plan(request, context)
    encoded = coordinator.inject(AnthropicMessagesCodec().encode(request, context), plan)
    payload = thaw_json(encoded.payload)

    assert payload["system"][-1]["cache_control"]["ttl"] == "1h"
    assert plan.anchor.decision == "economic_batching"
    assert plan.frontier.decision == "economic_advance"
    rolling_markers = [
        block["cache_control"]["ttl"]
        for message in payload["messages"]
        for block in message["content"]
        if isinstance(block, dict) and "cache_control" in block
    ]
    assert rolling_markers == ["5m"]






def test_anthropic_four_slots_prioritize_anchor_before_frontier_candidate() -> None:
    context = _explicit_context(
        wire_shape=WireShape.ANTHROPIC_MESSAGES,
        endpoint_id="anthropic",
        model_id="claude-sonnet",
        provider_id="Anthropic",
    )
    coordinator = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    first_turn = _request()
    first = coordinator.plan(first_turn, context)
    _record_success(coordinator, first, LLMUsageIR(reported=True))
    anchor_write = coordinator.plan(first_turn, context)
    _record_success(coordinator, anchor_write, LLMUsageIR(reported=True))

    second_turn = replace(
        _active_tool_request(_request(), suffix="turn-two"),
        messages=(
            first_turn.messages[0],
            first_turn.messages[1],
            replace(
                first_turn.messages[2],
                prompt_region=PromptRegionIR.SETTLED_HISTORY,
            ),
            LLMMessageIR(
                MessageRole.ASSISTANT,
                (TextPartIR("settled reply " * 900),),
                prompt_region=PromptRegionIR.SETTLED_HISTORY,
            ),
            LLMMessageIR(
                MessageRole.USER,
                (TextPartIR("turn two " * 900),),
                prompt_region=PromptRegionIR.ACTIVE_INPUT,
            ),
            *_active_tool_request(_request(), suffix="turn-two").messages[3:],
        ),
    )
    frontier_write = coordinator.plan(second_turn, context)
    assert frontier_write.anchor.decision == "economic_batching"
    assert frontier_write.frontier.decision == "economic_advance"
    _record_success(coordinator, frontier_write, LLMUsageIR(reported=True))

    both_economic = coordinator.plan(
        _extend_active_tool_request(second_turn, suffix="turn-two-more"),
        context,
    )
    assert both_economic.anchor.decision == "economic_advance"
    assert both_economic.frontier.decision == "slot_deferred"
    assert [item.label for item in both_economic.breakpoints] == [
        "stable",
        "anchor_submitted",
        "anchor_candidate",
        "frontier_submitted",
    ]
    assert [item.ttl for item in both_economic.breakpoints] == [
        "1h",
        "1h",
        "1h",
        "5m",
    ]


def test_anthropic_anchor_is_gated_then_survives_the_turn_boundary() -> None:
    request = _request()
    context = _explicit_context(
        wire_shape=WireShape.ANTHROPIC_MESSAGES,
        endpoint_id="anthropic",
        model_id="claude-sonnet",
        provider_id="Anthropic",
    )
    coordinator = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    first = coordinator.plan(request, context)
    assert first.anchor.decision == "economic_batching"
    _record_success(coordinator, first, LLMUsageIR(reported=True))

    second = coordinator.plan(request, context)
    assert second.anchor.decision == "economic_advance"
    _record_success(coordinator, second, LLMUsageIR(reported=True))

    next_request = _next_request(request)
    third = coordinator.plan(next_request, context)
    encoded = coordinator.inject(
        AnthropicMessagesCodec().encode(next_request, context),
        third,
    )
    payload = thaw_json(encoded.payload)

    assert [item.label for item in third.breakpoints] == [
        "stable",
        "anchor_submitted",
    ]
    assert third.anchor.submitted_message_id == request.messages[2].message_id
    assert third.anchor.decision == "economic_batching"
    assert sum(
        "cache_control" in block
        for block in payload["system"]
    ) == 1
    assert sum(
        "cache_control" in block
        for message in payload["messages"]
        for block in message["content"]
    ) == 1
    assert payload["messages"][-1]["content"][-1]["text"] == "dynamic reminder"
    assert "cache_control" not in payload["messages"][-1]["content"][-1]












def test_unknown_openai_compatible_provider_gets_no_unsupported_cache_fields() -> None:
    request = _request()
    context = _explicit_context(
        wire_shape=WireShape.OPENAI_COMPLETION,
        endpoint_id="compatible",
        model_id="vendor-model",
        provider_id="SomeVendor",
    )
    coordinator = PromptCacheCoordinator()

    plan = coordinator.plan(request, context)
    encoded = coordinator.inject(OpenAICompletionCodec().encode(request, context), plan)

    assert plan.dialect == PromptCacheDialect.NONE
    assert encoded.extra_body == {}


def test_cache_diagnostics_keep_only_the_latest_eight_observations() -> None:
    request = _request()
    context = _explicit_context(
        wire_shape=WireShape.OPENAI_RESPONSE,
        endpoint_id="openai",
        model_id="gpt-5.6-sol",
        provider_id="OpenAI",
    )
    coordinator = PromptCacheCoordinator()
    for _ in range(10):
        _send_evidence(coordinator, request, context)

    assert coordinator.snapshot()["observed_request_count"] == 8


def test_prompt_cache_scope_accounting_is_lru_bounded() -> None:
    context = _explicit_context(
        wire_shape=WireShape.OPENAI_RESPONSE,
        endpoint_id="openai",
        model_id="gpt-5.6-sol",
        provider_id="OpenAI",
    )
    coordinator = PromptCacheCoordinator(max_scope_count=8)
    for index in range(40):
        coordinator.plan(
            replace(_request(), logical_scope_id=f"bunshin:{index}"),
            context,
        )

    assert coordinator.snapshot()["scope_count"] == 8


def test_warm_deadline_requires_boundary_evidence_not_submission_or_aggregate_reads() -> None:
    request = _request()
    context = _explicit_context(wire_shape=WireShape.OPENAI_RESPONSE, endpoint_id="openai",
                           model_id="gpt-5.6-sol", provider_id="OpenAI")
    coordinator = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    for usage in (LLMUsageIR(reported=True), LLMUsageIR(reported=True, cached_input_tokens=8000)):
        plan = coordinator.plan(request, context)
        _record_success(coordinator, plan, usage)
        assert coordinator.snapshot()["tail"] is None
        assert not coordinator.snapshot()["confirmed_checkpoint"]
        assert not coordinator.warm_deadline_snapshot()["eligible"]
        assert coordinator.confirmed_anchor_request() == {}


def test_large_frozen_prefix_does_not_subsidize_a_tiny_new_checkpoint() -> None:
    from pal.llm.prompt_cache import _TrackStats, _evaluate_track
    from pal.llm.shapes.base import EncodedMessageSpan
    for base in (44_000, 440_000):
        plan = _evaluate_track(
            name="frontier", ttl="30m", epoch_key="turn",
            stats=_TrackStats(submitted_prefix_tokens=base),
            target=EncodedMessageSpan("new-tool-result", estimated_cache_prefix_tokens=base + 1024),
            fallback_prefix_tokens=base, minimum_prefix_tokens=1024,
            read_multiplier=0.1, write_multiplier=1.25, net_threshold_tokens=1024,
        )
        assert plan.reprocessed_delta_tokens == 1024
        assert plan.estimated_net_tokens == 1024 * (0.9 - 0.25)
        assert plan.decision == "economic_batching"
        assert not plan.candidate_message_id
        assert plan.confirmed_prefix_tokens == 0


def test_checkpoint_requires_enough_incremental_benefit_for_its_write_price() -> None:
    from pal.llm.prompt_cache import _TrackStats, _evaluate_track
    from pal.llm.shapes.base import EncodedMessageSpan
    for write_price, read_price, expected in (
        (1.25, 0.1, "economic_advance"),
        (3.0, 0.1, "economic_batching"),
        (1.25, 1.0, "economic_batching"),
    ):
        plan = _evaluate_track(
            name="frontier", ttl="30m", epoch_key="turn",
            stats=_TrackStats(submitted_prefix_tokens=44_000),
            target=EncodedMessageSpan("new-tool-result", estimated_cache_prefix_tokens=52_192),
            fallback_prefix_tokens=44_000, minimum_prefix_tokens=1024,
            read_multiplier=read_price, write_multiplier=write_price, net_threshold_tokens=1024,
        )
        assert plan.reprocessed_delta_tokens == 8192
        assert plan.decision == expected
        assert bool(plan.candidate_message_id) == (expected == "economic_advance")


def _openai_context():
    return _explicit_context(WireShape.OPENAI_RESPONSE, "openai", "gpt-6-astra", provider_id="openai")


def _usage(total, hit):
    return LLMUsageIR(input_tokens=total, cached_input_tokens=hit, reported=True, final=True,
        reported_fields=("input_tokens", "cached_input_tokens"), input_accounting="inclusive_cache")


def _send_evidence(coordinator, request, context):
    from pal.llm.cache_wire import clean_request
    from uuid import uuid4
    raw = OpenAIResponseCodec().encode(request, context)
    plan = coordinator.plan(request, context, raw)
    encoded = coordinator.inject(raw, plan)
    identity = uuid4().hex
    diagnostics = coordinator.start_attempt(plan, request=request, context=context, encoded=encoded, raw_encoded=raw, request_id=identity)
    coordinator.submit_attempt(plan, request_id=identity, diagnostics=diagnostics)
    clean = clean_request(raw)
    span = next(s for s in clean.message_spans if s.message_id == plan.breakpoints[-1].message_id)
    tail = 0
    coordinator.record_success(plan, _usage(span.estimated_cache_prefix_tokens + tail, span.estimated_cache_prefix_tokens), request_id=identity)
    return plan
