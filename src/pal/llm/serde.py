from __future__ import annotations

from pal.shared.result_snapshot import ResultSnapshotRef
from pal.foundation.native_ir_pin import NativeIRPin

import json
from typing import Any, Callable, Iterable, Mapping

from pal.llm.ir import (
    InstructionScopeIR, GenerationPolicyIR, ThinkingLevel,
    ArtifactRefPartIR,
    ImagePartIR,
    LLMFinishReason,
    LLMMessageIR,
    LLMRequestIR,
    LLMResponseIR,
    LLMUsageIR,
    MessageRole,
    MessageState,
    NativeReplayPayload,
    NativeTerminalParts,
    PromptRegionIR,
    ReasoningPartIR,
    ReplayEnvelope,
    TextPartIR,
    WireShape,
)
from pal.shared.json_values import thaw_json
from pal.shared.tool_protocol import (
    ToolCallIR,
    ToolDefinitionIR,
    ToolResultIR,
    EffectOutcome,
)


def request_to_payload(request: LLMRequestIR) -> dict[str, Any]:
    """Canonical value envelope for a native request/shape converter.

    Not the provider wire format or a new durable checkpoint schema.
    """
    return request_envelope(request, request.messages, request.tools)


def request_from_payload(payload: Mapping[str, Any]) -> LLMRequestIR:
    """Decode the exact canonical semantic envelope at a process boundary.

    Durable message readers tolerate old records; RPC admission must not.
    No provider payload, native pin, extra field or coercion grants authority.
    The caller separately binds endpoint access, replay and scope authority.
    """
    canonical = lambda value: json.dumps(value, sort_keys=True, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    try:
        policy = payload["policy"]
        if not isinstance(policy, Mapping) or type(policy["max_output_tokens"]) is not int:
            raise ValueError("invalid output budget")
        messages = payload["messages"]
        tools = payload["tools"]
        if not isinstance(messages, list) or not isinstance(tools, list):
            raise ValueError("invalid semantic inventory")
        request = LLMRequestIR(
            tuple(message_from_payload(message) for message in messages),
            tuple(ToolDefinitionIR(tool["name"], tool["description"], tool["input_schema"]) for tool in tools),
            GenerationPolicyIR(
                policy["max_output_tokens"], temperature=policy["temperature"],
                thinking_level=ThinkingLevel(policy["thinking_level"]) if policy["thinking_level"] is not None else None,
                thinking_budget_tokens=policy["thinking_budget_tokens"], tool_choice=policy["tool_choice"],
                thinking_selection=policy["thinking_selection"], reasoning_context=policy["reasoning_context"],
            ),
            model_hint=payload["model_hint"], logical_scope_id=payload["logical_scope_id"],
            metadata=payload["metadata"], request_instructions=payload["request_instructions"],
        )
        if (type(request.model_hint) not in {str, type(None)} or type(request.request_instructions) is not str
                or type(request.policy.tool_choice) is not str
                or (request.policy.temperature is not None and type(request.policy.temperature) not in {float, int})
                or any(type(tool.name) is not str or type(tool.description) is not str for tool in request.tools)
                or canonical(request_to_payload(request)) != canonical(dict(payload))):
            raise ValueError("noncanonical semantic request")
    except (AttributeError, KeyError, TypeError, ValueError, OverflowError, RecursionError):
        # No untrusted semantic contents in the diagnostic.
        raise ValueError("invalid canonical semantic request") from None
    return request


def request_envelope(request: LLMRequestIR, messages: Iterable[LLMMessageIR],
                     tools: tuple[ToolDefinitionIR, ...], *, retained_policy: bool = False) -> dict[str, Any]:
    """Encode a legacy record, including its owner data outside the model view."""
    return _request_envelope(request, messages, tools, message_to_payload, thaw_json(request.metadata),
                             retained_policy=retained_policy)


def semantic_request_envelope(request: LLMRequestIR, messages: Iterable[LLMMessageIR],
                              tools: tuple[ToolDefinitionIR, ...], *, retained_policy: bool = False) -> dict[str, Any]:
    """Encode selected model input without request owner data or response diagnostics."""
    return _request_envelope(request, messages, tools, semantic_message_to_payload, {},
                             retained_policy=retained_policy)


def _request_envelope(request: LLMRequestIR, messages: Iterable[LLMMessageIR],
                      tools: tuple[ToolDefinitionIR, ...], encode_message: Callable[[LLMMessageIR], dict[str, Any]],
                      owner_metadata: dict[str, Any], *, retained_policy: bool) -> dict[str, Any]:
    policy = request.policy
    if retained_policy:
        fields = {"temperature": policy.temperature, "tool_choice": policy.tool_choice}
    else:
        fields = {"max_output_tokens": policy.max_output_tokens, "temperature": policy.temperature,
                  "thinking_level": policy.thinking_level.value if policy.thinking_level is not None else None,
                  "thinking_budget_tokens": policy.thinking_budget_tokens, "tool_choice": policy.tool_choice,
                  "thinking_selection": policy.thinking_selection, "reasoning_context": policy.reasoning_context}
    return {
        "messages": [encode_message(message) for message in messages],
        "tools": [{"name": tool.name, "description": tool.description,
                   "input_schema": thaw_json(tool.input_schema)} for tool in tools],
        "policy": fields,
        "model_hint": request.model_hint, "logical_scope_id": request.logical_scope_id,
        # The empty field is required by the old envelope format only.
        "metadata": owner_metadata, "request_instructions": request.request_instructions,
    }


def response_to_payload(response: LLMResponseIR) -> dict[str, Any]:
    return {
        "message": message_to_payload(response.message),
        "finish_reason": response.finish_reason.value,
        "usage": dict(response.usage.__dict__),
        "provider_response_count": response.provider_response_count,
        "provider_generation_id": response.provider_generation_id,
        "returned_model": response.returned_model,
        "actual_provider": response.actual_provider,
        "service_tier": response.service_tier,
        "reasoning_context": response.reasoning_context,
        "attempt_ids": list(response.attempt_ids),
    }


def response_from_payload(payload: Mapping[str, Any]) -> LLMResponseIR:
    return _response_from_payload(payload, None)


def response_from_native_facts(payload: Mapping[str, Any], replay: ReplayEnvelope,
                               pin: NativeIRPin, parts: NativeTerminalParts | None = None) -> LLMResponseIR:
    """Construct the facade once from an exact native semantic receipt."""
    message_payload = payload.get("message")
    if (not isinstance(message_payload, Mapping) or "replay" not in message_payload
            or message_payload["replay"] is not None
            or type(replay.payload) is not NativeReplayPayload or replay.payload.receipt.pin is not pin):
        raise ValueError("invalid native response facts receipt")
    if parts is not None and (parts.receipt.pin is not pin or message_payload.get("parts") != []
                              or message_payload.get("role") != "assistant" or message_payload.get("state") != "complete"):
        raise ValueError("invalid native terminal parts facts")
    message = _message_from_payload(message_payload, replay, parts)
    object.__setattr__(message, "native_response_pin", pin)
    return _response_from_payload(payload, message)


def _response_from_payload(payload: Mapping[str, Any], message: LLMMessageIR | None) -> LLMResponseIR:
    usage = dict(payload.get("usage") or {})
    raw_provider_response_count = payload.get("provider_response_count")
    return LLMResponseIR(
        message=message if message is not None else message_from_payload(dict(payload.get("message") or {})),
        finish_reason=LLMFinishReason(str(payload.get("finish_reason") or "error")),
        usage=LLMUsageIR(**{key: usage[key] for key in LLMUsageIR.__dataclass_fields__ if key in usage}),
        provider_generation_id=str(payload.get("provider_generation_id") or ""),
        returned_model=str(payload.get("returned_model") or ""),
        actual_provider=str(payload.get("actual_provider") or ""),
        service_tier=str(payload.get("service_tier") or ""),
        reasoning_context=str(payload.get("reasoning_context") or ""),
        attempt_ids=tuple(payload.get("attempt_ids") or ()),
        provider_response_count=(
            1
            if raw_provider_response_count is None
            else int(raw_provider_response_count)
        ),
    )


def message_to_payload(message: LLMMessageIR) -> dict[str, Any]:
    """Explicit durable/legacy record export, including detached owner diagnostics."""
    value = semantic_message_to_payload(message)
    if message.provider_diagnostics is not None:
        value["metadata"]["provider_response_metadata"] = thaw_json(message.provider_diagnostics)
    return value


def semantic_message_to_payload(message: LLMMessageIR) -> dict[str, Any]:
    return {
        "role": message.role.value,
        "parts": [part_to_payload(item) for item in message.parts],
        "message_id": message.message_id,
        "state": message.state.value,
        "semantic_kind": message.semantic_kind,
        "prompt_region": message.prompt_region.value,
        "replay": (
            {
                "wire_shape": message.replay.wire_shape.value,
                "endpoint_id": message.replay.endpoint_id,
                "model_id": message.replay.model_id,
                "payload": thaw_json(message.replay.payload),
                "source_payload": (
                    thaw_json(message.replay.source_payload)
                    if message.replay.source_payload is not None else None
                ),
            }
            if message.replay
            else None
        ),
        "metadata": thaw_json(message.metadata),
        **({"instruction_scope": message.instruction_scope.value} if message.instruction_scope != InstructionScopeIR.PERSISTENT else {}),
    }


def message_from_payload(payload: Mapping[str, Any]) -> LLMMessageIR:
    replay_payload = payload.get("replay")
    replay = None
    if isinstance(replay_payload, Mapping):
        replay = ReplayEnvelope(
            wire_shape=WireShape(str(replay_payload.get("wire_shape") or "")),
            endpoint_id=str(replay_payload.get("endpoint_id") or ""),
            model_id=str(replay_payload.get("model_id") or ""),
            payload=dict(replay_payload.get("payload") or {}),
            source_payload=replay_payload.get("source_payload"),
        )
    return _message_from_payload(payload, replay)


def _message_from_payload(payload: Mapping[str, Any], replay: ReplayEnvelope | None,
                          native_parts: NativeTerminalParts | None = None) -> LLMMessageIR:
    return LLMMessageIR(
        role=MessageRole(str(payload.get("role") or "user")),
        parts=native_parts if native_parts is not None else tuple(part_from_payload(item) for item in payload.get("parts") or ()),
        message_id=str(payload.get("message_id") or ""),
        state=MessageState(str(payload.get("state") or "complete")),
        semantic_kind=str(payload.get("semantic_kind") or ""),
        prompt_region=PromptRegionIR(
            str(payload.get("prompt_region") or "unspecified")
        ),
        replay=replay,
        metadata=dict(payload.get("metadata") or {}),
        instruction_scope=InstructionScopeIR(payload.get("instruction_scope") or "persistent"),
    )


def part_to_payload(part: Any) -> dict[str, Any]:
    if isinstance(part, TextPartIR):
        return {"kind": "text", "text": part.text}
    if isinstance(part, ImagePartIR):
        return {"kind": "image", "source": part.source, "media_type": part.media_type}
    if isinstance(part, ArtifactRefPartIR):
        return {
            "kind": "artifact_ref",
            "artifact_id": part.artifact_id,
            "artifact_kind": part.kind,
            "file_name": part.file_name,
            "summary": part.summary,
            "status": part.status,
            "available_actions": list(part.available_actions),
        }
    if isinstance(part, ReasoningPartIR):
        return {"kind": "reasoning", "text": part.text, "redacted": part.redacted}
    if isinstance(part, ToolCallIR):
        return {"kind": "tool_call", "call_id": part.call_id, "name": part.name, "arguments": thaw_json(part.arguments)}
    if isinstance(part, ToolResultIR):
        return {
            "kind": "tool_result", "call_id": part.call_id, "name": part.name,
            "content": part.content, "ok": part.ok, "status": part.status,
            "structured": thaw_json(part.structured) if part.structured is not None else None,
            # Runtime-only truth. Provider shape codecs deliberately ignore it.
            "context_delivery": (
                thaw_json(part.context_delivery)
                if part.context_delivery is not None
                else None
            ),
            "replay_result_ref": part.replay_result_ref,
            "snapshot_refs": [ref.to_dict() for ref in part.snapshot_refs],
            **({"effect": part.effect.value} if part.effect is not None else {}),
        }
    raise TypeError(f"unsupported LLM IR part: {type(part).__name__}")


def part_from_payload(payload: Mapping[str, Any]) -> Any:
    kind = str(payload.get("kind") or "")
    if kind == "text":
        return TextPartIR(str(payload.get("text") or ""))
    if kind == "image":
        return ImagePartIR(str(payload.get("source") or ""), str(payload.get("media_type") or "") or None)
    if kind == "artifact_ref":
        return ArtifactRefPartIR(
            artifact_id=str(payload.get("artifact_id") or ""),
            kind=str(payload.get("artifact_kind") or ""),
            file_name=str(payload.get("file_name") or ""),
            summary=str(payload.get("summary") or ""),
            status=str(payload.get("status") or ""),
            available_actions=tuple(str(item) for item in payload.get("available_actions") or ()),
        )
    if kind == "reasoning":
        return ReasoningPartIR(str(payload.get("text") or ""), bool(payload.get("redacted")))
    if kind == "tool_call":
        call_id = str(payload.get("call_id") or "").strip()
        if not call_id:
            raise ValueError("serialized tool call is missing call_id")
        return ToolCallIR(
            name=str(payload.get("name") or ""), arguments=dict(payload.get("arguments") or {}),
            call_id=call_id,
        )
    if kind == "tool_result":
        return ToolResultIR(
            call_id=str(payload.get("call_id") or ""), name=str(payload.get("name") or ""),
            content=str(payload.get("content") or ""), ok=bool(payload.get("ok", True)),
            status=str(payload.get("status") or "ok"),
            structured=dict(payload["structured"]) if isinstance(payload.get("structured"), Mapping) else None,
            context_delivery=(
                dict(payload["context_delivery"])
                if isinstance(payload.get("context_delivery"), Mapping)
                else None
            ),
            replay_result_ref=str(payload.get("replay_result_ref") or ""),
            snapshot_refs=tuple(ResultSnapshotRef.from_dict(item) for item in payload.get("snapshot_refs", ())),
            effect=EffectOutcome(payload["effect"]) if payload.get("effect") is not None else None,
        )
    raise ValueError(f"unknown LLM IR part kind: {kind}")
