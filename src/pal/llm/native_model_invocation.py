"""Compatibility admission and observation bridge for the native model host.

Wire ownership lives in the generation's native converter. The old projection
is a temporary proof input, never a second send or a fallback.
"""
from __future__ import annotations

from collections.abc import Callable, Iterator, Mapping
from dataclasses import dataclass, replace
from enum import StrEnum
import asyncio
import hashlib
import json
import sys
import weakref
from typing import Any, ContextManager, Generator

from pal.foundation.fd_lease import FdCapability, FdCloseOutcome, FdLease
from pal.llm.endpoint_components import EndpointCodec, LLMEndpoint
from pal.llm.ir import (
    ContentPartIR, LLMMessageIR, LLMRequestIR, LLMResponseDeltaKind, LLMResponseIR,
    LLMResponseItemKind, LLMResponseUpdate, MessageRole, MessageState, PromptRegionIR,
    ReasoningPartIR, TextPartIR, WireShape,
)
from pal.llm.native_model_service import (
    FailureKind, NativeActivity, NativeAuxKind, NativeCancelled, NativeCompactionEvidence, NativeCompactionProposal, NativeComplete, NativeCounted, NativeCountMode, NativeEndpointConfig, NativeLeftToken,
    NativeFailure, NativeItem, NativeModelError, NativeModelHost, NativeObservation, NativePollError,
    NativeReasoning, NativeText, NativeTool, SubmissionExtent,
)
from pal.llm.shapes.base import EncodedRequest
from pal.llm.serde import message_to_payload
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
    "turn_id", "user_context_blocks", "timeout_seconds", "stream_wall_timeout_seconds",
    "preferred_endpoint_id", "purpose", "compaction_policy", "compact_includes_right_tail",
    "model_hooks_already_applied", "single_compaction_attempt", "preferred_endpoint_source",
    "endpoint_fallback_policy", "projection_scope_id", "transient_history",
})
_LOCAL_MESSAGE = frozenset({"conversation_origin", "conversation_timestamp", "result_snapshots", "continuity_part_index"})
_WIRE_MESSAGE = frozenset({"committed_items", "pal_effort_update"})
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


def _sanitize_message(message: LLMMessageIR) -> LLMMessageIR:
    if set(message.metadata) - _LOCAL_MESSAGE - _WIRE_MESSAGE:
        raise _unsupported("message metadata")
    return replace(message, metadata={
        key: value for key, value in message.metadata.items() if key in _WIRE_MESSAGE
    })


@dataclass(frozen=True, slots=True)
class _LeftFingerprint:
    source: weakref.ReferenceType[LLMMessageIR]
    digest: bytes

    @classmethod
    def of(cls, message: LLMMessageIR) -> "_LeftFingerprint":
        canonical = json.dumps(message_to_payload(message), ensure_ascii=False, allow_nan=False,
                               sort_keys=True, separators=(",", ":")).encode()
        return cls(weakref.ref(message), hashlib.sha256(canonical).digest())


@dataclass(frozen=True, slots=True)
class _LeftPublication:
    token: NativeLeftToken
    source: tuple[_LeftFingerprint, ...] | None


class NativeProjectionSource(StrEnum):
    CONTIGUOUS = "contiguous"
    EFFECTIVE = "compatibility_effective"
    TABLE = "native_table"


@dataclass(frozen=True, slots=True)
class NativePreparedEvidence:
    wire_bytes: int
    left_count: int
    right_count: int
    source: NativeProjectionSource


class NativeProjectionBridge:
    """Transitional source proof, not a second history authority.

    The C++ owner owns the actual L chain and token. This facade retains
    only weak compatibility message identities and canonical digests. A
    recreated Python effective message still needs a digest until the
    native history compiler supplies its owned batch directly.
    """

    def __init__(self, host: NativeModelHost, *, direct: bool = False):
        self.host = host
        self.direct = direct
        self._entries: dict[tuple[str, str], _LeftPublication] = {}

    def retain_endpoints(self, endpoints: tuple[str, ...]) -> None:
        desired = frozenset(endpoints)
        self._entries = {key: value for key, value in self._entries.items() if key[0] in desired}

    def source_kind(self, token: NativeLeftToken | None) -> NativeProjectionSource:
        if token is None:
            return NativeProjectionSource.CONTIGUOUS
        entry = self._entries.get((token.endpoint, token.scope))
        if entry is None or entry.token != token:
            raise RuntimeError("native projection evidence lost its exact token")
        return NativeProjectionSource.TABLE if entry.source is None else NativeProjectionSource.EFFECTIVE

    def prepare(self, endpoint: str, request: LLMRequestIR) -> tuple[LLMRequestIR, NativeLeftToken | None]:
        # Only a leading stable, settled region can be an immutable L.
        # A later stable message cannot leap over a dynamic or active item.
        recipe = request.native_history_projection
        exact_recipe = self.direct and recipe is not None and recipe.source_messages is request.messages
        if exact_recipe:
            assert recipe is not None
            end = recipe.prefix_count
        else:
            end = 0
            for message in request.messages:
                if message.prompt_region not in {PromptRegionIR.STABLE_SYSTEM, PromptRegionIR.SETTLED_HISTORY}:
                    break
                end += 1
        scope = request.logical_scope_id
        if not scope:
            return replace(request, messages=tuple(_sanitize_message(m) for m in request.messages)), None
        key = endpoint, scope
        previous = self._entries.get(key)
        if not end:
            if previous is not None:
                self.host.forget_left(previous.token)
                del self._entries[key]
            return replace(request, messages=tuple(_sanitize_message(m) for m in request.messages)), None
        if exact_recipe:
            assert recipe is not None
            preamble = tuple(_sanitize_message(m) for m in request.messages[:recipe.preamble_count])
            right = tuple(_sanitize_message(m) for m in request.messages[end:])
            token = self.host.synchronize_left(endpoint, scope, preamble, recipe.batches,
                base=previous.token if previous is not None else None)
            if token.count != end:
                raise _unsupported("native history recipe extent changed")
            self._entries[key] = _LeftPublication(token, None)
            return replace(request, messages=right, native_history_projection=None), token
        left = request.messages[:end]
        right = tuple(_sanitize_message(m) for m in request.messages[end:])
        old = previous.source if previous is not None and previous.source is not None else ()
        fingerprints = tuple(
            old[i] if i < len(old) and old[i].source() is message else _LeftFingerprint.of(message)
            for i, message in enumerate(left)
        )
        prefix = (previous is None or previous.source is not None) and len(fingerprints) >= len(old) and all(
            a.digest == b.digest for a, b in zip(old, fingerprints)
        )
        if previous is not None and prefix and len(old) == len(fingerprints):
            token = previous.token
        else:
            append = previous is not None and prefix
            segment = left[len(old):] if append else left
            token = self.host.prepare_left(
                endpoint, scope, tuple(_sanitize_message(m) for m in segment),
                base=previous.token if previous is not None else None, append=append,
            )
        self._entries[key] = _LeftPublication(token, fingerprints)
        return replace(request, messages=right, native_history_projection=None), token


_RESPONSE_POLICY_FIELDS = frozenset({
    "sampling_policy", "supports_store", "supports_include", "supports_temperature",
    "supports_reasoning.context", "unsupported_request_parameters",
    "request_instruction_mode", "reasoning_context",
    # These are consumed by the bound adapter, compiler, and budget owner.
    # Prompt-cache wire controls remain independently admitted below.
    "compaction_strategy", "continuation_mode", "allow_long_context_pricing",
    "physical_context_window", "prompt_cache", "replay_endpoint_aliases",
})


def _supports_native_policy(binding: LLMEndpoint) -> bool:
    spec = binding.spec
    if binding.response_hooks.provider or binding.response_hooks.endpoint:
        return False
    if binding.context.wire_shape == WireShape.OPENAI_RESPONSE:
        return not (set(spec.capabilities_blob) - _RESPONSE_POLICY_FIELDS)
    return not (set(spec.capabilities_blob) - {"replay_endpoint_aliases"})


def _admit(binding: EndpointCodec, request: LLMRequestIR, encoded: EncodedRequest | None, *, stream: bool,
           chain: bool, split: bool = False) -> tuple[LLMEndpoint, LLMRequestIR, dict[str, Any] | None]:
    if not isinstance(binding, LLMEndpoint):
        raise _unsupported("unbound endpoint")
    spec = binding.spec
    if spec.transport != "http" or spec.auth_kind != "api_key_ref" or chain:
        raise _unsupported("endpoint access or continuation policy")
    if not _supports_native_policy(binding):
        raise _unsupported("endpoint-specific policy")
    if encoded is not None and (encoded.extra_body or encoded.applied_cache_breakpoint_message_ids):
        raise _unsupported("wire extension or explicit cache marker")
    if encoded is None:
        from pal.llm.cache_capabilities import supports_effort_updates, supports_turn_scoped_instructions
        from pal.llm.ir import ThinkingLevel
        responses = binding.context.wire_shape == WireShape.OPENAI_RESPONSE
        if (not split or binding.auth.force_stream or spec.supports_response_continuation
                or request.policy.thinking_budget_tokens is not None
                or supports_turn_scoped_instructions(binding.context.wire_shape, spec.model_id, spec.base_url, spec.capabilities_blob)
                or (not responses and (request.policy.thinking_level not in {None, ThinkingLevel.OFF}
                    or request.policy.reasoning_context is not None
                    or supports_effort_updates(binding.context.wire_shape, spec.model_id, spec.base_url, spec.capabilities_blob)))):
            raise _unsupported("native direct model policies")
    if ((request.request_instructions and binding.context.wire_shape != WireShape.OPENAI_RESPONSE)
            or set(request.metadata) - _LOCAL_REQUEST):
        raise _unsupported("request instruction or metadata")
    messages = request.messages if split else tuple(_sanitize_message(message) for message in request.messages)
    # The exact semantic JSON projection is checked by the native converter
    # before it stages a request. Only protocol framing defaults are added.
    if encoded is None:
        return binding, replace(request, messages=tuple(messages), metadata={}), None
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
    poll_fd: int | None = None

    def pull(self) -> NativeObservation:
        return self.host.next(self.number)

    async def pull_async(self) -> NativeObservation:
        if self.poll_fd is None:
            raise RuntimeError("native poll capability requires a descriptor")
        loop = asyncio.get_running_loop()
        ready = loop.create_future()
        def notify():
            if not ready.done():
                ready.set_result(None)

        # Register before admitting a native operation; on registration
        # failure no lower pull exists to abandon.
        loop.add_reader(self.poll_fd, notify)
        try:
            ticket = self.host.begin_poll(self.number)
            cancellation: asyncio.CancelledError | None = None
            cancel_error: BaseException | None = None
            while True:
                try:
                    await asyncio.shield(ready)
                except asyncio.CancelledError as exc:
                    if cancellation is None:
                        cancellation = exc
                        try:
                            self.cancel()
                        except Exception as failed:
                            cancel_error = failed
                    # The FF command owns its receipt until exact take,
                    # including during repeated task cancellation.
                    continue
                observed, error = self.host.take_poll(self.number, ticket)
                if observed is None and error is None:
                    ready = loop.create_future()
                    continue
                if cancellation is not None:
                    if error is not None:
                        cancellation.add_note(str(error))
                    if cancel_error is not None:
                        cancellation.add_note(f"native cancellation signal failed: {type(cancel_error).__name__}")
                    raise cancellation
                if error is not None:
                    if observed is not None:
                        error.add_note("native observation receipt joined after wake failure")
                    raise error
                if observed is None:
                    raise LLMProviderStartedError("native observation receipt missing")
                return observed
        finally:
            loop.remove_reader(self.poll_fd)

    def cancel(self) -> None:
        self.host.cancel(self.number)

    def close(self) -> FdCloseOutcome:
        try:
            if self.poll_fd is not None:
                self.host.close_poll(self.number)
            self.host.close_stream(self.number)
        except (NativeModelError, NativePollError):
            return FdCloseOutcome.uncertain("native model stream close unconfirmed")
        return FdCloseOutcome.detached()



@dataclass(slots=True)
class NativePull:
    """One typed observation effect. Its resource authority stays in FdLease."""
    capability: FdCapability[_Stream]
    _value: NativeObservation | None = None
    _error: BaseException | None = None

    async def execute(self) -> None:
        if self._value is not None or self._error is not None:
            raise RuntimeError("native pull effect already settled")
        try:
            self._value = await self.capability.call_async(lambda resource: resource.pull_async())
        except asyncio.CancelledError:
            raise
        except Exception as exc:
            self._error = exc

    def result(self) -> NativeObservation:
        if self._error is not None:
            raise self._error
        if self._value is None:
            raise RuntimeError("native pull effect resumed without its joined receipt")
        return self._value


@dataclass(frozen=True, slots=True)
class NativeDelay:
    seconds: float

    async def execute(self) -> None:
        await asyncio.sleep(self.seconds)


NativeUpdate = LLMResponseUpdate | NativePull
NativeProgramItem = NativeUpdate | NativeDelay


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


def _native_config(bound: LLMEndpoint, request: LLMRequestIR) -> NativeEndpointConfig:
    key = bound.auth.resolve()
    spec = bound.spec
    header, prefix = _AUTH[bound.context.wire_shape]
    scope = hashlib.sha256(
        b"\0".join(value.encode() for value in (spec.endpoint_id, spec.base_url, key))
    ).hexdigest()
    options: dict[str, Any] = {}
    from pal.llm.replay_compatibility import REPLAY_BINDINGS_KEY
    from pal.llm.compaction import native_origin
    target = (spec.wire_shape, spec.endpoint_id, spec.model_id)
    # This metadata is supplied by the runtime compiler from the loaded
    # registry. Canonicalize its order and drop the implicit exact identity
    # so ordinary requests do not change their generation configuration.
    bindings = request.metadata.get(REPLAY_BINDINGS_KEY, ())
    if not isinstance(bindings, (list, tuple)):
        raise _unsupported("replay binding policy")
    accepted: set[tuple[str, str, str]] = set()
    for binding in bindings:
        if (not isinstance(binding, (list, tuple)) or len(binding) != 3
                or not all(isinstance(value, str) and value.strip() for value in binding)):
            raise _unsupported("replay binding policy")
        identity = (binding[0], binding[1], binding[2])
        if identity[0] == spec.wire_shape and identity != target:
            accepted.add(identity)
    compatible = sorted(accepted)
    if compatible:
        options["replay_bindings"] = compatible
        aliases = spec.capabilities_blob.get("replay_endpoint_aliases", {})
        origin = native_origin(spec)
        accepted_aliases = sorted({
            identity[1] for identity in compatible
            if identity[2] == spec.model_id and aliases.get(identity[1]) == origin
        })
        if accepted_aliases:
            options["replay_aliases"] = accepted_aliases
    if bound.adapter is not None:
        if bound.adapter.input_counter is not None:
            options["count_input"] = True
        if bound.adapter.compaction_strategy == "openai_responses":
            options["compact"] = True
    if bound.context.wire_shape == WireShape.OPENAI_RESPONSE:
        from pal.llm.cache_capabilities import supports_effort_updates, supports_response_instructions
        from pal.llm.ir import ThinkingLevel
        from pal.llm.shapes.base import request_parameter_supported
        context = bound.context
        options.update(
            native_origin=native_origin(spec),
            effort_updates=supports_effort_updates(context.wire_shape, spec.model_id, spec.base_url, spec.capabilities_blob),
            thinking_levels=spec.thinking_levels_blob,
            instructions=supports_response_instructions(context.wire_shape, context.capabilities),
            reasoning_context=request_parameter_supported(context, "reasoning.context"),
            send_store=request_parameter_supported(context, "store"),
            send_include=request_parameter_supported(context, "include"),
            send_temperature=request_parameter_supported(context, "temperature", thinking_level=ThinkingLevel.OFF),
            sampling_policy=context.capabilities.get("sampling_policy") or "standard",
        )
    return NativeEndpointConfig(spec.endpoint_id, spec.model_id, spec.base_url, spec.wire_shape,
                                scope, ((header, prefix + key),), options=options)


def iterate_native_auxiliary(
    host: NativeModelHost, binding: EndpointCodec, request: LLMRequestIR, *,
    kind: NativeAuxKind, mode: NativeCountMode = NativeCountMode.GENERATION,
    target: int = 0, timeout_seconds: float = 180.0, control: LLMStreamControl | None,
    admission: Callable[[LLMEndpoint], ContextManager[None]], poll: bool,
    projection_bridge: NativeProjectionBridge | None,
) -> Generator[NativePull, None, NativeCounted | NativeCompactionProposal | NativeCompactionEvidence]:
    if not isinstance(binding, LLMEndpoint) or binding.adapter is None:
        raise _unsupported("unbound native auxiliary endpoint")
    spec = binding.spec
    if (spec.transport != "http" or spec.auth_kind != "api_key_ref" or not _supports_native_policy(binding)):
        raise _unsupported("native auxiliary endpoint-specific policy")
    if (kind is NativeAuxKind.COUNT and binding.adapter.input_counter is None
            or kind in (NativeAuxKind.COMPACT, NativeAuxKind.DESCRIBE_COMPACT)
            and binding.adapter.compaction_strategy != "openai_responses"):
        raise _unsupported("native auxiliary operation")
    if ((request.request_instructions and binding.context.wire_shape != WireShape.OPENAI_RESPONSE)
            or set(request.metadata) - _LOCAL_REQUEST):
        raise _unsupported("native auxiliary request instruction or metadata")
    if kind is NativeAuxKind.COMPACT:
        from pal.llm.cache_policy import resolve_mode
        context = replace(binding.context, capabilities={**binding.context.capabilities,
            "prompt_cache": request.metadata.get("cache_policy_selection", binding.context.capabilities.get("prompt_cache", {}))})
        if resolve_mode(context) == "explicit":
            raise _unsupported("native compact explicit cache controls")
    if control is not None:
        control.raise_if_cancelled()
    with admission(binding):
        native_request = replace(request, metadata={})
        left = None
        if projection_bridge is not None:
            native_request, left = projection_bridge.prepare(spec.endpoint_id, native_request)
        else:
            native_request = replace(native_request, messages=tuple(_sanitize_message(m) for m in native_request.messages),
                                     native_history_projection=None)
        receipt = host.prepare_auxiliary(spec.endpoint_id, native_request, kind=kind, mode=mode, target=target,
            timeout_ms=int(timeout_seconds * 1000), config=_native_config(binding, request), poll=poll, left=left)
    if isinstance(receipt, (NativeCounted, NativeCompactionEvidence)):
        if control is not None:
            control.raise_if_cancelled()
        return receipt
    try:
        resource = _Stream(host, receipt.stream_id, receipt.poll_fd)
        owner = FdLease(resource_kind="llm.native.auxiliary", _resource=resource,
                        closer_sync=lambda x: x.close(), hard_closer_sync=lambda x: x.close())
        capability = owner.acquire(operation_id="llm.auxiliary", interrupt=lambda x, reason: x.cancel())
    except BaseException:
        if receipt.poll_fd is not None:
            host.close_poll(receipt.stream_id)
        host.close_stream(receipt.stream_id)
        raise
    is_bound = False
    try:
        if control is not None:
            control.bind(capability)
            is_bound = True
        while True:
            if control is not None:
                control.raise_if_cancelled()
            if poll:
                effect = NativePull(capability)
                yield effect
                value = effect.result()
            else:
                value = capability.call_sync(lambda x: x.pull())
            if control is not None:
                control.raise_if_cancelled()
            if isinstance(value, NativeActivity):
                if control is not None:
                    if value.http_status is not None and 200 <= value.http_status < 300:
                        control.mark_provider_started()
                    elif value.http_status is None and control.provider_started:
                        control.touch_network()
            elif isinstance(value, NativeCounted) and kind is NativeAuxKind.COUNT:
                return value
            elif isinstance(value, NativeCompactionProposal) and kind is NativeAuxKind.COMPACT:
                return value
            elif isinstance(value, NativeCancelled):
                raise LLMStreamCancelledError("native auxiliary cancelled")
            elif isinstance(value, NativeFailure):
                raise _failure(value)
            else:
                raise LLMProviderStartedError("invalid native auxiliary observation")
    finally:
        try:
            primary = sys.exc_info()[1]
            outcome = capability.release_sync(reuse=False)
            if outcome is not None and not outcome.is_detached:
                if primary is None:
                    raise LLMProviderStartedError("native auxiliary stream close unconfirmed")
                primary.add_note("native auxiliary stream close unconfirmed")
        finally:
            if is_bound and control is not None:
                control.unbind(capability)


def iterate_native_model(
    host: NativeModelHost, binding: EndpointCodec, request: LLMRequestIR, encoded: EncodedRequest | None,
    *, stream: bool, timeout_seconds: float, response_id: str, chain: bool,
    control: LLMStreamControl | None, on_head: Callable[[int, int], None],
    on_prepared: Callable[[NativePreparedEvidence], None],
    admission: Callable[[LLMEndpoint], ContextManager[None]], poll: bool = False,
    projection_bridge: NativeProjectionBridge | None = None,
) -> Iterator[NativeUpdate]:
    bound, native_request, proof = _admit(binding, request, encoded, stream=stream, chain=chain,
                                           split=projection_bridge is not None)
    if control is not None:
        control.raise_if_cancelled()
    with admission(bound):
        left = None
        source = NativeProjectionSource.CONTIGUOUS
        if projection_bridge is not None:
            native_request, left = projection_bridge.prepare(bound.spec.endpoint_id, native_request)
            source = projection_bridge.source_kind(left)
        spec = bound.spec
        config = _native_config(bound, request)
        receipt = host.generate(spec.endpoint_id, native_request, response_id, stream=stream,
                                timeout_ms=int(timeout_seconds * 1000), expected_wire=proof, config=config, poll=poll, left=left)
    try:
        on_prepared(NativePreparedEvidence(receipt.wire_bytes, left.count if left is not None else 0,
                                           len(native_request.messages), source))
        resource = _Stream(host, receipt.stream_id, receipt.poll_fd)
        owner = FdLease(resource_kind="llm.native.model", _resource=resource,
                        closer_sync=lambda x: x.close(), hard_closer_sync=lambda x: x.close())
        capability = owner.acquire(operation_id="llm.model", interrupt=lambda x, reason: x.cancel())
    except BaseException:
        if receipt.poll_fd is not None:
            host.close_poll(receipt.stream_id)
        host.close_stream(receipt.stream_id)
        raise
    is_bound = False
    parts: list[ContentPartIR] = []
    committed: dict[str, LLMResponseItemKind] = {}
    calls: dict[str, ToolCallIR] = {}
    accepted = False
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
            if poll:
                effect = NativePull(capability)
                yield effect
                value = effect.result()
            else:
                value = capability.call_sync(lambda x: x.pull())
            if control is not None:
                control.raise_if_cancelled()
            if isinstance(value, NativeActivity):
                if value.http_status is not None:
                    accepted = 200 <= value.http_status < 300
                    if control is not None and accepted:
                        control.mark_provider_started()
                    on_head(value.http_status, receipt.wire_bytes)
                elif control is not None and accepted:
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
