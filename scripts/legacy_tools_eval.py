"""Historical Python runner for offline fixture comparisons only."""
from __future__ import annotations

import json
from typing import Any

from pal.eval_tools import EvalCase, _matches_output, _score_case, _target_alias
from pal.llm.contracts import collect_generation

from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

from pal.shared.tool_protocol import new_tool_call

from pal.llm.conversions import message_ir_from_dict, tool_definition_ir_from_dict
from pal.llm.ir import (
    GenerationPolicyIR,
    LLMMessageIR,
    LLMRequestIR,
    MessageRole,
)
from pal.llm.serde import message_to_payload


def _effective_alias(call: ToolCallIR) -> str:
    return _target_alias(call.name, call.args)


async def _run_case(
    *,
    case: EvalCase,
    repetition: int,
    model: str | None,
    temperature: float,
    reasoning: str,
    tool_contracts: list[dict[str, Any]],
    llm_runtime: Any,
    execution_runtime: Any,
    endpoint_id: str | None = None,
    max_output_tokens: int = 1024,
) -> dict[str, Any]:
    messages: list[LLMMessageIR] = [
        message_ir_from_dict({
            "role": "system",
            "content": (
                "Complete the task with the available tools. Use exact aliases. "
                "Indirect tools must be discovered and invoked with call_tool. "
                "Follow retry/effect guidance and never retry an unknown non-idempotent effect."
            ),
        }),
        message_ir_from_dict({"role": "user", "content": case.prompt}),
    ]
    calls: list[dict[str, Any]] = []
    actual_endpoint_ids: list[str] = []
    actual_model_ids: list[str] = []
    seed_call_trace: dict[str, Any] | None = None
    if case.seed_call is not None:
        seeded_tool_call = new_tool_call(
            name=str(case.seed_call.get("name") or ""),
            args=dict(case.seed_call.get("args") or {}),
        )
        seeded_result = await execution_runtime.execute_tool_async(
            seeded_tool_call,
            turn_id=f"eval:{case.case_id}:{repetition}:seed",
        )
        seeded_invocation = getattr(seeded_result, "invocation_result", None)
        seed_call_trace = {
            "provider_alias": seeded_tool_call.name,
            "effective_alias": _effective_alias(seeded_tool_call),
            "args": dict(seeded_tool_call.args),
            "result_kind": str(getattr(seeded_invocation, "kind", "") or ""),
            "status": seeded_result.status,
            "effect": _enum_value(getattr(seeded_invocation, "effect", "")),
            "retry": _enum_value(getattr(seeded_invocation, "retry", "")),
        }
        # This call was made by the evaluator, not by this model. Supply its
        # actual rejection as fixture context rather than inventing assistant
        # tool history (which may require provider-owned reasoning/signatures).
        messages.append(message_ir_from_dict({
            "role": "user",
            "content": "Evaluator seed call: " + json.dumps(case.seed_call, ensure_ascii=False)
                + "\nObserved result:\n" + seeded_result.llm_text,
        }))
    usage_rows: list[dict[str, Any]] = []
    truncated = False
    for round_index in range(case.max_rounds):
        metadata: dict[str, Any] = {
            "eval": "tools",
            "case_id": case.case_id,
            "repetition": repetition,
            "think_level": reasoning,
        }
        if endpoint_id is not None:
            metadata.update({
                "preferred_endpoint_id": endpoint_id,
                "preferred_endpoint_source": "tools_eval",
                "endpoint_fallback_policy": "none",
            })
        outcome = await collect_generation(llm_runtime.generate(
            LLMRequestIR(
                messages=tuple(messages),
                policy=GenerationPolicyIR(max_output_tokens=max_output_tokens, temperature=temperature),
                model_hint=model,
                tools=tuple(tool_definition_ir_from_dict(item) for item in tool_contracts),
                metadata=metadata,
            )
        ))
        usage = getattr(outcome.response, "usage", None)
        usage_rows.append({
            **{key: int(getattr(usage, key, 0) or 0) for key in (
                "input_tokens", "output_tokens", "cached_input_tokens", "uncached_input_tokens",
                "cache_write_input_tokens", "reasoning_tokens")},
            "reported": bool(getattr(usage, "reported", False)),
            "reasoning_tokens_reported": bool(getattr(usage, "reasoning_tokens_reported", False)),
            "request_chars": len(json.dumps([message_to_payload(message) for message in messages], ensure_ascii=False)),
            "tool_result_chars": 0,
        })
        truncated |= _enum_value(outcome.response.finish_reason) in {"length", "max_tokens", "compact_required"}
        actual_endpoint_id = str(getattr(outcome, "preferred_endpoint_id", None) or "").strip()
        actual_model_id = str(getattr(outcome, "preferred_model_id", None) or "").strip()
        if actual_endpoint_id:
            actual_endpoint_ids.append(actual_endpoint_id)
        if actual_model_id:
            actual_model_ids.append(actual_model_id)
        tool_calls = list(outcome.tool_calls or [])
        if not tool_calls:
            messages.append(outcome.response.message)
            break
        results = []
        for tool_call in tool_calls:
            result = await execution_runtime.execute_tool_async(tool_call, turn_id=f"eval:{case.case_id}:{repetition}")
            invocation = getattr(result, "invocation_result", None)
            kind = str(getattr(invocation, "kind", "") or "")
            effective_alias = _effective_alias(tool_call)
            calls.append(
                {
                    "round": round_index + 1,
                    "provider_alias": tool_call.name,
                    "effective_alias": effective_alias,
                    "args": dict(tool_call.args),
                    "result_kind": kind,
                    "status": result.status,
                    "ok": bool(getattr(result, "ok", kind not in {"rejected", "failed"})),
                    "output_matches": _matches_output(getattr(result, "structured", None), case.expected_output)
                        if effective_alias == case.expected_alias else True,
                    "effect": _enum_value(getattr(invocation, "effect", "")),
                    "retry": _enum_value(getattr(invocation, "retry", "")),
                }
            )
            results.append(result)
            usage_rows[-1]["tool_result_chars"] += len(result.llm_text)
        messages.append(outcome.response.message)
        messages.extend(_eval_tool_result_message(call, result) for call, result in zip(tool_calls, results))
    return _score_case(
        case=case, repetition=repetition, calls=calls, seed_call_trace=seed_call_trace,
        usage_rows=usage_rows, truncated=truncated, actual_endpoint_ids=actual_endpoint_ids,
        actual_model_ids=actual_model_ids, messages=[message_to_payload(item) for item in messages],
    )


def _eval_tool_result_message(call: ToolCallIR, result: Any) -> LLMMessageIR:
    return LLMMessageIR(
        role=MessageRole.TOOL,
        parts=(
            ToolResultIR(
                call_id=call.call_id,
                name=call.name,
                content=str(getattr(result, "llm_text", "") or getattr(result, "text", "")),
                ok=bool(getattr(result, "ok", False)),
                status=str(getattr(result, "status", "") or "error"),
                structured=(
                    dict(result.structured)
                    if isinstance(getattr(result, "structured", None), dict)
                    else None
                ),
            ),
        ),
    )


def _enum_value(value: Any) -> str:
    return str(getattr(value, "value", value) or "")
