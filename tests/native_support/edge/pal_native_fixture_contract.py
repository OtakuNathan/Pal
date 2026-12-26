"""Common offline endpoint and capability declarations for both resident hosts."""

from dataclasses import dataclass
import json
from typing import Any

from pal.execution.contracts import CapabilityDescriptor
from pal.execution.tool_facade import (
    EffectKind, Idempotency, InvocationMode, LifecycleAccess, PagingMode,
    RetryPolicy, ToolExecutionSemantics, ToolGuidance,
)
from pal.llm.models import LLMEndpointModel
from pal.shared import (BoundCapabilityAction, CompleteResult, EffectOutcome, FailedResult,
    MountedSubtreeHandle, RejectedResult, RetryDirective, SINGLETON_TARGET)


def endpoint_model(wire: str) -> LLMEndpointModel:
    providers = {"openai_completion": "openai", "anthropic_messages": "anthropic"}
    if wire not in providers:
        raise ValueError(f"unknown fixture wire shape: {wire!r}")
    return LLMEndpointModel(
        endpoint_id="reference-offline", provider=providers[wire],
        model_id="reference-offline-model", display_name="Reference offline endpoint",
        wire_shape=wire, base_url="https://offline.invalid/v1", auth_kind="api_key_ref",
        credential_ref="reference-offline", context_window=200_000, max_output_tokens=8_192,
        thinking_levels_blob=["off"], default_thinking_level="off", supports_tools=True,
        supports_streaming=True, supports_vision=False, input_modalities_blob=["text"],
        output_modalities_blob=["text"], priority=0, enabled=True, capabilities_blob={},
    )


_EXECUTION = dict(
    lifecycle_access=LifecycleAccess.SHARED, invocation_mode=InvocationMode.DIRECT,
    effect_kind=EffectKind.EXTERNAL_READ, idempotency=Idempotency.NON_IDEMPOTENT,
    retry_policy=RetryPolicy.NEVER_AUTOMATIC, paging=PagingMode.NEVER,
)


@dataclass
class FixtureToolHandle:
    mounted_subtree: MountedSubtreeHandle


def fixture_tool_handle(
    records: Any, invoke_sync: Any, invoke_async: Any, *, legacy_reference: bool = False,
) -> FixtureToolHandle:
    """Publish the same fixture schemas through each host's real Execution registry."""
    # The two pinned Python references predate the explicit scheduling
    # flag. Their strict schemas reject it. Keep the current declaration
    # explicit and let either validator reject any other mismatch.
    execution = (
        ToolExecutionSemantics(**_EXECUTION) if legacy_reference
        else ToolExecutionSemantics(is_parallel_safe=False, **_EXECUTION)
    )
    subtree = MountedSubtreeHandle(module_id="reference::fixture_tools")
    for record in records:
        name = str(record["name"])
        descriptor = CapabilityDescriptor(
            name=name, aliases=(name,), canonical_path=f"reference_tool_{name}",
            family="fixture", source="reference", target_id=SINGLETON_TARGET,
            guidance=ToolGuidance(
                purpose=str(record.get("description") or ""),
                use_when="the verified offline fixture schedules this call",
                do_not_use_when="outside the isolated reference replay",
            ),
            execution=execution, mcp_input_schema=dict(record["input_schema"]),
            metadata={"mcp": {"kind": "tool"}}, module_id="reference",
        )
        subtree.descriptors.append(descriptor)
        subtree.bound_actions.append(BoundCapabilityAction(
            canonical_path=descriptor.canonical_path, target_id=SINGLETON_TARGET,
            descriptor=descriptor,
            callable=lambda call, alias=name: invoke_sync(alias, call),
            async_callable=lambda call, alias=name: invoke_async(alias, call),
        ))
        subtree.bound_action_keys.append((descriptor.canonical_path, SINGLETON_TARGET))
        subtree.search_record_ids.append(name)
    return FixtureToolHandle(subtree)


def fixture_tool_result(response: Any) -> CompleteResult | FailedResult | RejectedResult:
    """The external fixture body, not a replacement for Execution's result owner."""
    if response.get("outcome") == "rejected":
        message = str(response["message"])
        return RejectedResult(kind="rejected", error_code=str(response["error_code"]),
                              error=message, retry=RetryDirective.DO_NOT_RETRY, llm_text=message)
    if response.get("outcome") == "uncertain":
        return FailedResult(kind="failed", error_code="transport",
            error="tool issue lost its confirmation; the effect is uncertain",
            effect=EffectOutcome.UNKNOWN, retry=RetryDirective.RECONCILE_FIRST,
            llm_text="tool issue lost its confirmation; do not repeat the effect")
    if response.get("outcome") == "return":
        return CompleteResult(output=response.get("value"), effect=EffectOutcome.APPLIED,
            llm_text=json.dumps(response.get("value"), ensure_ascii=False, sort_keys=True))
    return FailedResult(kind="failed", error_code=str(response.get("error_code") or "handler_failed"),
        error=str(response.get("message") or "scripted handler failed"), effect=EffectOutcome.APPLIED,
        retry=RetryDirective.NEVER_AUTOMATIC,
        llm_text=str(response.get("message") or "scripted handler failed"))
