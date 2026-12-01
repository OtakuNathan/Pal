"""Compatibility admission and observation bridge for the native model host.

Wire ownership lives in the generation's native converter. The old projection
is a temporary proof input, never a second send or a fallback.
"""
from __future__ import annotations

from collections.abc import Callable, Iterator, Mapping
from dataclasses import dataclass, replace
import hashlib
import sys
from typing import Any, ContextManager

from pal.foundation.fd_lease import FdCloseOutcome, FdLease
from pal.llm.endpoint_components import EndpointCodec, LLMEndpoint
from pal.llm.ir import (
    ContentPartIR, LLMMessageIR, LLMRequestIR, LLMResponseDeltaKind, LLMResponseIR,
    LLMResponseItemKind, LLMResponseUpdate, MessageRole, MessageState,
    ReasoningPartIR, TextPartIR, WireShape,
)
from pal.llm.native_model_service import (
    FailureKind, NativeActivity, NativeCancelled, NativeComplete, NativeEndpointConfig,
    NativeFailure, NativeItem, NativeModelError, NativeModelHost, NativeObservation,
    NativeReasoning, NativeText, NativeTool, SubmissionExtent,
)
from pal.llm.shapes.base import EncodedRequest
from pal.llm.transport_contracts import (
    LLMHTTPTransportError, LLMProviderStartedError, LLMStreamCancelledError,
    LLMStreamControl,
)
from pal.shared import LLMFinishReason
from pal.shared.json_values import thaw_json
from pal.shared.tool_protocol import ToolCallIR

# These fields are consumed by the owner, prompt compiler or accounting, not
# the provider codec. Unknown fields are refused until explicitly audited.
_LOCAL_REQUEST = frozenset({
    "_pal_replay_compatible_bindings", "artifact_scope_key", "artifact_turn_id",
    "cache_policy_selection", "cache_policy_snapshot", "context_candidates",
    "continuity_id", "developer_sections", "failure_context", "fragment_sections",
    "history_states", "history_visibility", "llm_capabilities", "llm_round_index",
    "prompt_cache_scope_id", "prompt_ir", "prompt_log_enabled", "reminder_sections",
    "runtime_reminder_text", "system_sections", "task_id", "think_levels",
    "turn_id", "user_context_blocks",
})
_LOCAL_MESSAGE = frozenset({"conversation_origin", "conversation_timestamp", "result_snapshots"})
_AUTH = {
    WireShape.OPENAI_COMPLETION: ("Authorization", "Bearer "),
    WireShape.OPENAI_RESPONSE: ("Authorization", "Bearer "),
    WireShape.ANTHROPIC_MESSAGES: ("x-api-key", ""),
    WireShape.GEMINI_INTERACTIONS: ("x-goog-api-key", ""),
}
_ITEM_KINDS = (
    LLMResponseItemKind.MESSAGE, LLMResponseItemKind.REASONING,
    LLMResponseItemKind.TOOL_CALL, LLMResponseItemKind.UNKNOWN,
)


def _unsupported(reason: str) -> NativeModelError:
    return NativeModelError(NativeFailure(FailureKind.UNSUPPORTED, SubmissionExtent.NOT_SUBMITTED, reason))


def _admit(binding: EndpointCodec, request: LLMRequestIR, encoded: EncodedRequest, *, stream: bool,
           chain: bool) -> tuple[LLMEndpoint, LLMRequestIR, dict[str, Any]]:
    if not isinstance(binding, LLMEndpoint):
        raise _unsupported("unbound endpoint")
    spec = binding.spec
    if spec.transport != "http" or spec.auth_kind != "api_key_ref" or chain:
        raise _unsupported("endpoint access or continuation policy")
    if spec.capabilities_blob or binding.response_hooks.provider or binding.response_hooks.endpoint:
        raise _unsupported("endpoint-specific policy")
    if encoded.extra_body or encoded.applied_cache_breakpoint_message_ids:
        raise _unsupported("wire extension or explicit cache marker")
    if request.request_instructions or set(request.metadata) - _LOCAL_REQUEST:
        raise _unsupported("request instruction or metadata")
    messages = []
    for message in request.messages:
        if set(message.metadata) - _LOCAL_MESSAGE - {"committed_items"}:
            raise _unsupported("message metadata")
        messages.append(replace(message, metadata={
            key: value for key, value in message.metadata.items() if key == "committed_items"
        }))
    # The exact semantic JSON projection is checked by the native converter
    # before it stages a request. Only protocol framing defaults are added.
    proof = thaw_json(encoded.payload)
    if stream:
        proof["stream"] = True
        if spec.wire_shape == WireShape.OPENAI_COMPLETION:
            proof["stream_options"] = {"include_usage": True}
    elif proof.get("stream") is False:
        proof.pop("stream")
    return binding, replace(request, messages=tuple(messages), metadata={}), proof


@dataclass(frozen=True, slots=True)
class _Stream:
    host: NativeModelHost
    number: int

    def pull(self) -> NativeObservation:
        return self.host.next(self.number)

    def cancel(self) -> None:
        self.host.cancel(self.number)

    def close(self) -> FdCloseOutcome:
        try:
            self.host.close_stream(self.number)
        except NativeModelError:
            return FdCloseOutcome.uncertain("native model stream close unconfirmed")
        return FdCloseOutcome.detached()


def _failure(value: NativeFailure) -> BaseException:
    native = NativeModelError(value)
    if value.http_status is not None:
        payload = value.provider_detail if isinstance(value.provider_detail, Mapping) else {}
        error = LLMHTTPTransportError(payload, status=value.http_status)
        error.args = (f"native provider HTTP {value.http_status}",)
        error.__cause__ = native
        return error
    if value.extent != SubmissionExtent.NOT_SUBMITTED:
        error = LLMProviderStartedError(str(native))
        error.__cause__ = native
        return error
    return native


def iterate_native_model(
    host: NativeModelHost, binding: EndpointCodec, request: LLMRequestIR, encoded: EncodedRequest,
    *, stream: bool, timeout_seconds: float, response_id: str, chain: bool,
    control: LLMStreamControl | None, on_head: Callable[[int, int], None],
    admission: Callable[[LLMEndpoint], ContextManager[None]],
) -> Iterator[LLMResponseUpdate]:
    bound, native_request, proof = _admit(binding, request, encoded, stream=stream, chain=chain)
    if control is not None:
        control.raise_if_cancelled()
    with admission(bound):
        key = bound.auth.resolve()
        spec = bound.spec
        header, prefix = _AUTH[bound.context.wire_shape]
        scope = hashlib.sha256(
            b"\0".join(value.encode() for value in (spec.endpoint_id, spec.base_url, key))
        ).hexdigest()
        config = NativeEndpointConfig(
            spec.endpoint_id, spec.model_id, spec.base_url, spec.wire_shape, scope,
            ((header, prefix + key),),
        )
        receipt = host.generate(spec.endpoint_id, native_request, response_id, stream=stream,
                                timeout_ms=int(timeout_seconds * 1000), expected_wire=proof, config=config)
    try:
        resource = _Stream(host, receipt.stream_id)
        owner = FdLease(resource_kind="llm.native.model", _resource=resource,
                        closer_sync=lambda x: x.close(), hard_closer_sync=lambda x: x.close())
        capability = owner.acquire(operation_id="llm.model", interrupt=lambda x, reason: x.cancel())
    except BaseException:
        host.close_stream(receipt.stream_id)
        raise
    is_bound = False
    parts: list[ContentPartIR] = []
    committed: dict[str, LLMResponseItemKind] = {}
    calls: dict[str, ToolCallIR] = {}
    def preview() -> LLMResponseIR:
        return LLMResponseIR(LLMMessageIR(
            MessageRole.ASSISTANT, tuple(parts), message_id=response_id,
            state=MessageState.IN_PROGRESS, metadata={"committed_items": [
                {"item_id": item_id, "item_kind": kind.value}
                for item_id, kind in committed.items()
            ]},
        ), LLMFinishReason.TOOL_CALLS if calls else LLMFinishReason.STOP)

    try:
        if control is not None:
            control.bind(capability)
            is_bound = True
        while True:
            if control is not None:
                control.raise_if_cancelled()
            value = capability.call_sync(lambda x: x.pull())
            if control is not None:
                control.raise_if_cancelled()
            if isinstance(value, NativeActivity):
                if value.http_status is not None:
                    if control is not None:
                        control.mark_provider_started()
                    on_head(value.http_status, receipt.wire_bytes)
                elif control is not None:
                    control.touch_network()
            elif isinstance(value, NativeText):
                if parts and isinstance(parts[-1], TextPartIR):
                    parts[-1] = TextPartIR(parts[-1].text + value.text)
                else:
                    parts.append(TextPartIR(value.text))
                yield LLMResponseUpdate(preview(), LLMResponseDeltaKind.TEXT, text_delta=value.text)
            elif isinstance(value, NativeReasoning):
                if parts and isinstance(parts[-1], ReasoningPartIR) and parts[-1].redacted == value.redacted:
                    parts[-1] = ReasoningPartIR(parts[-1].text + value.text, value.redacted)
                else:
                    parts.append(ReasoningPartIR(value.text, value.redacted))
                yield LLMResponseUpdate(preview(), LLMResponseDeltaKind.REASONING, text_delta=value.text)
            elif isinstance(value, NativeTool):
                previous = calls.get(value.call.call_id)
                if previous is not None:
                    if previous != value.call:
                        raise LLMProviderStartedError("native tool call changed after observation")
                    continue
                calls[value.call.call_id] = value.call
                parts.append(value.call)
                yield LLMResponseUpdate(preview(), LLMResponseDeltaKind.TOOL_CALL, tool_call=value.call)
            elif isinstance(value, NativeItem):
                kind = _ITEM_KINDS[value.kind]
                previous_kind = committed.get(value.item_id)
                if previous_kind is not None:
                    if previous_kind != kind:
                        raise LLMProviderStartedError("native item changed kind")
                    continue
                call = calls.get(value.tool_call_id) if value.tool_call_id else None
                if kind == LLMResponseItemKind.TOOL_CALL and call is None:
                    raise LLMProviderStartedError("native tool item missing typed call")
                committed[value.item_id] = kind
                yield LLMResponseUpdate(preview(), LLMResponseDeltaKind.ITEM_COMMITTED,
                                        item_id=value.item_id, item_kind=kind, tool_call=call)
            elif isinstance(value, NativeComplete):
                yield LLMResponseUpdate(value.response, LLMResponseDeltaKind.STATE)
                return
            elif isinstance(value, NativeCancelled):
                raise LLMStreamCancelledError("native model cancelled")
            elif isinstance(value, NativeFailure):
                raise _failure(value)
            else:
                raise LLMProviderStartedError("invalid native model observation")
    finally:
        try:
            primary = sys.exc_info()[0]
            outcome = capability.release_sync(reuse=False)
            if outcome is not None and not outcome.is_detached and primary is None:
                raise LLMProviderStartedError("native model stream close unconfirmed")
        finally:
            if is_bound and control is not None:
                control.unbind(capability)
