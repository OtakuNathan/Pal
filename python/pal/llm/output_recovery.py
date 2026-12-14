from __future__ import annotations

from pal.llm.context_budget import OUTPUT_LIMIT
from pal.shared.tool_protocol import ToolCallIR

from dataclasses import dataclass, replace
from typing import Any, Mapping, Protocol

from pal.llm.ir import (
    LLMFinishReason,
    LLMMessageIR,
    LLMRequestIR,
    LLMResponseDeltaKind,
    LLMResponseIR,
    LLMResponseUpdate,
    LLMUsageIR,
    MessageRole,
    MessageState,
    ReplayEnvelope,
    WireShape,
    TextPartIR,
)


OUTPUT_CONTINUATION_INSTRUCTION = (
    "Output limit reached. Continue directly from the exact point where the "
    "prior response stopped. Do not recap or apologize. Emit complete tool "
    "calls only."
)


@dataclass(frozen=True)
class OutputRecoverySettings:
    enabled: bool
    upper_limit: int
    max_continuations: int


# Values only, no policy decision: this facade translates configuration
# and caller metadata into the typed native recovery compiler input.
RecoveryPolicyInput = tuple[bool, bool, bool, bool, int, int, int, int]

RecoveryIntent = tuple[bool, bool, bool, int | None]
RecoveryRules = tuple[bool, int, int, int]


class RecoveryEndpoint(Protocol):
    @property
    def capabilities_blob(self) -> Mapping[str, Any] | None: ...
    @property
    def max_output_tokens(self) -> int | None: ...


def recovery_rules(endpoint: RecoveryEndpoint, *, default_attempts: int) -> RecoveryRules:
    capabilities = dict(endpoint.capabilities_blob or {})
    raw = capabilities.get("max_output_recovery")
    recovery = dict(raw) if isinstance(raw, Mapping) else {}
    enabled = bool(recovery.get("enabled", raw if isinstance(raw, bool) else False))
    endpoint_default = _positive_int(endpoint.max_output_tokens)
    upper = _positive_int(recovery.get("upper_limit", capabilities.get("max_output_tokens_upper_limit")))
    raw_continuations = recovery.get(
        "max_continuations",
        capabilities.get("max_output_recovery_attempts", default_attempts),
    )
    try:
        continuations = max(0, int(raw_continuations))
    except (TypeError, ValueError):
        continuations = max(0, int(default_attempts))
    # Limits above OUTPUT_LIMIT compare identically after the native
    # compiler applies its protocol ceiling. Never truncate attempt counts.
    return enabled, min(OUTPUT_LIMIT, endpoint_default or 0), min(OUTPUT_LIMIT, upper or 0), continuations


def recovery_intent(request: LLMRequestIR, authorized_output_ceiling: int | None) -> RecoveryIntent:
    explicit = request.metadata.get("max_output_recovery_enabled")
    return explicit is not None, bool(explicit), explicit is True, authorized_output_ceiling


def recovery_policy_input(
    endpoint: RecoveryEndpoint, request: LLMRequestIR, *, default_attempts: int,
    authorized_output_ceiling: int | None = None,
) -> RecoveryPolicyInput:
    enabled, endpoint_default, upper, continuations = recovery_rules(endpoint, default_attempts=default_attempts)
    present, truthy, explicit_true, ceiling = recovery_intent(request, authorized_output_ceiling)
    if ceiling is not None:
        endpoint_default = min(OUTPUT_LIMIT, ceiling)
        upper = min(upper or request.policy.max_output_tokens, ceiling)
    return enabled, present, truthy, explicit_true, request.policy.max_output_tokens, endpoint_default, min(OUTPUT_LIMIT, upper), continuations


def recovery_settings(
    endpoint: Any,
    request: LLMRequestIR,
    *,
    default_attempts: int,
) -> OutputRecoverySettings:
    capabilities = dict(getattr(endpoint, "capabilities_blob", None) or {})
    raw_recovery = capabilities.get("max_output_recovery")
    recovery = dict(raw_recovery) if isinstance(raw_recovery, Mapping) else {}
    enabled = bool(
        recovery.get(
            "enabled",
            raw_recovery if isinstance(raw_recovery, bool) else False,
        )
    )
    explicit = request.metadata.get("max_output_recovery_enabled")
    if explicit is not None:
        enabled = bool(explicit)

    endpoint_default = _positive_int(getattr(endpoint, "max_output_tokens", None))
    if (
        endpoint_default is not None
        and request.policy.max_output_tokens < min(OUTPUT_LIMIT, endpoint_default)
        and explicit is not True
    ):
        enabled = False

    upper_limit = endpoint_output_upper_limit(endpoint) or request.policy.max_output_tokens
    upper_limit = min(OUTPUT_LIMIT, max(request.policy.max_output_tokens, upper_limit))
    raw_continuations = recovery.get(
        "max_continuations",
        capabilities.get("max_output_recovery_attempts", default_attempts),
    )
    try:
        max_continuations = max(0, int(raw_continuations))
    except (TypeError, ValueError):
        max_continuations = max(0, int(default_attempts))
    return OutputRecoverySettings(
        enabled=enabled
        and (
            upper_limit > request.policy.max_output_tokens
            or max_continuations > 0
        ),
        upper_limit=upper_limit,
        max_continuations=max_continuations,
    )


def endpoint_output_upper_limit(endpoint: Any) -> int | None:
    capabilities = dict(getattr(endpoint, "capabilities_blob", None) or {})
    raw_recovery = capabilities.get("max_output_recovery")
    recovery = dict(raw_recovery) if isinstance(raw_recovery, Mapping) else {}
    return _positive_int(
        recovery.get(
            "upper_limit",
            capabilities.get("max_output_tokens_upper_limit"),
        )
    )


def with_recovery_stage(
    request: LLMRequestIR,
    *,
    stage: str,
    attempt: int,
    max_output_tokens: int,
) -> LLMRequestIR:
    return replace(
        request,
        policy=replace(
            request.policy,
            max_output_tokens=max(1, int(max_output_tokens)),
        ),
        metadata={
            **dict(request.metadata),
            "max_output_recovery_stage": str(stage),
            "max_output_recovery_attempt": max(0, int(attempt)),
        },
    )


def continuation_request(
    request: LLMRequestIR,
    truncated: LLMResponseIR,
    *,
    max_output_tokens: int,
    attempt: int,
    sanitized_message: LLMMessageIR | None = None,
    instruction_message_id: str | None = None,
) -> LLMRequestIR:
    metadata = dict(request.metadata)
    metadata.pop("prompt_budget_snapshot", None)
    candidate = replace(request, metadata=metadata)
    candidate = candidate.with_message_suffix((
        sanitized_message if sanitized_message is not None else safe_truncated_message(truncated.message),
        LLMMessageIR(
            role=MessageRole.USER,
            parts=(TextPartIR(OUTPUT_CONTINUATION_INSTRUCTION),),
            semantic_kind="output_continuation",
            **({"message_id": instruction_message_id} if instruction_message_id is not None else {}),
        ),
    ))
    return with_recovery_stage(
        candidate,
        stage="continue",
        attempt=attempt,
        max_output_tokens=max_output_tokens,
    )


def safe_truncated_response(response: LLMResponseIR) -> LLMResponseIR:
    return replace(response, message=safe_truncated_message(response.message))


def safe_truncated_message(message: LLMMessageIR) -> LLMMessageIR:
    keep_committed_tools = _has_committed_tool_items(message)
    keep_provider_replay = bool(
        message.metadata.get("preserve_replay_for_output_recovery")
    )
    # Text/reasoning-only completed material needs no protocol surgery.
    keep_provider_replay = keep_provider_replay or not message.tool_calls
    from pal.llm.replay_acceptance import repair_replay_calls

    return replace(
        message,
        parts=tuple(
            part
            for part in message.parts
            if keep_committed_tools or not isinstance(part, ToolCallIR)
        ),
        replay=(
            message.replay
            if keep_committed_tools or keep_provider_replay
            else repair_replay_calls(message.replay, set())
        ),
        state=MessageState.COMPLETE,
    )


def has_committed_tool_calls(response: LLMResponseIR) -> bool:
    return bool(response.tool_calls) and _has_committed_tool_items(response.message)


def merge_responses(
    responses: list[LLMResponseIR],
    *,
    discarded: tuple[LLMResponseIR, ...] = (),
) -> LLMResponseIR:
    if not responses:
        raise ValueError("output recovery requires at least one response")
    parts = tuple(
        part
        for index, response in enumerate(responses)
        for part in response.message.parts
        if index == len(responses) - 1
        or not isinstance(part, ToolCallIR)
    )
    usage_sources = (*discarded, *responses)
    from pal.llm.usage_normalization import sum_usage
    usage = sum_usage([item.usage for item in usage_sources])
    final = responses[-1]
    replay = _merge_replay(responses)
    return replace(
        final,
        message=replace(
            final.message,
            message_id=responses[0].message.message_id,
            parts=parts,
            replay=replay,
        ),
        usage=usage,
        attempt_ids=tuple(dict.fromkeys(a for item in usage_sources for a in item.attempt_ids)),
        provider_response_count=sum(
            item.provider_response_count for item in usage_sources
        ),
    )


def _merge_replay(responses: list[LLMResponseIR]) -> ReplayEnvelope | None:
    """Keep every accepted continuation piece; usage-only retries are excluded."""
    from pal.shared.json_values import thaw_json

    envelopes = [
        response.message.replay for response in responses
        if response.message.replay or response.message.parts or response.finish_reason != LLMFinishReason.LENGTH
    ]
    if not envelopes or all(envelope is None for envelope in envelopes):
        return None
    if any(envelope is None for envelope in envelopes):
        raise ValueError("output recovery cannot discard a partially available native continuation")
    first = envelopes[0]
    if any(not envelope.matches(wire_shape=first.wire_shape,
                                endpoint_id=first.endpoint_id,
                                model_id=first.model_id) for envelope in envelopes):
        raise ValueError("cannot merge continuation from different provider bindings")
    if len(envelopes) == 1:
        return first
    values = [thaw_json(envelope.payload) for envelope in envelopes]
    if first.wire_shape == WireShape.OPENAI_COMPLETION:
        payload = {"messages": [message for value in values
                                for message in value.get("messages", [value.get("message")])
                                if message is not None]}
    else:
        key = {
            WireShape.OPENAI_RESPONSE: "output",
            WireShape.GEMINI_INTERACTIONS: "steps",
            WireShape.ANTHROPIC_MESSAGES: "content",
        }[first.wire_shape]
        payload = {key: [item for value in values for item in value.get(key, ())]}
    return replace(first, payload=payload, source_payload={"attempts": [
        thaw_json(envelope.source_payload if envelope.source_payload is not None else envelope.payload)
        for envelope in envelopes
    ]})


def stream_recovery_updates(
    initial: LLMResponseIR,
    recovered: LLMResponseIR,
) -> tuple[LLMResponseUpdate, ...]:
    updates: list[LLMResponseUpdate] = []
    reasoning_delta = recovered.reasoning_text[len(initial.reasoning_text) :]
    text_delta = recovered.text[len(initial.text) :]
    if reasoning_delta:
        updates.append(
            LLMResponseUpdate(
                recovered,
                delta_kind=LLMResponseDeltaKind.REASONING,
                text_delta=reasoning_delta,
            )
        )
    if text_delta:
        updates.append(
            LLMResponseUpdate(
                recovered,
                delta_kind=LLMResponseDeltaKind.TEXT,
                text_delta=text_delta,
            )
        )
    initial_call_ids = {call.call_id for call in initial.tool_calls}
    for call in recovered.tool_calls:
        if call.call_id in initial_call_ids:
            continue
        updates.append(
            LLMResponseUpdate(
                recovered,
                delta_kind=LLMResponseDeltaKind.TOOL_CALL,
                tool_call=call,
            )
        )
    updates.append(
        LLMResponseUpdate(recovered, delta_kind=LLMResponseDeltaKind.STATE)
    )
    return tuple(updates)


def _has_committed_tool_items(message: LLMMessageIR) -> bool:
    raw_items = message.metadata.get("committed_items")
    if not isinstance(raw_items, (list, tuple)):
        return False
    return any(
        isinstance(item, Mapping) and str(item.get("item_kind") or "") == "tool_call"
        for item in raw_items
    )


def _positive_int(value: Any) -> int | None:
    try:
        parsed = int(value)
    except (TypeError, ValueError):
        return None
    return parsed if parsed > 0 else None
