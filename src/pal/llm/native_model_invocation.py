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
import select
import time
import sys
import weakref
from typing import Any, Callable, ContextManager, Generator

from pal.foundation.fd_lease import FdCapability, FdCloseOutcome, FdLease
from pal.llm.endpoint_components import EndpointCodec, LLMEndpoint, NativeCodecFence
from pal.llm.ir import (
    ContentPartIR, ImagePartIR, InstructionScopeIR, authored_tool_context, LLMMessageIR, LLMRequestIR, LLMResponseDeltaKind, LLMResponseIR,
    LLMResponseItemKind, LLMResponseUpdate, MessageRole, MessageState, PromptRegionIR, NativeHistoryProjection, NativeProjectedMessages, NativeRightMessages, NativeAssistantDelta, NativeTerminalParts, NativePreviewParts, NativePreviewReceipt, NativePreviewMetadata, NativePresentationUpdate,
    ReasoningPartIR, TextPartIR, ThinkingLevel, WireShape,
)
from pal.llm.native_message_envelope import NativeMessageEnvelopeError, native_message_shell
from pal.llm.response_evidence import NativeProviderEvidence
from pal.llm.native_diagnostic_values import NativeDiagnosticFrames
from pal.llm.cache_policy import NativeAnthropicPolicy
from pal.llm.native_anthropic_evidence import NativeAnthropicSettlement, NativeKeepaliveToken
from pal.llm.native_model_service import NativeCarrierSettlement, NativeCacheLifetime, NativeBindingPolicy, NativeSelectionTransaction, NativeHistoryAdmission
from pal.llm.native_model_service import (
    AccessPauseReceipt, BudgetCode, FailureKind, NativeBudgetError, NativeActivity, NativeAttemptOpened, NativeAttemptRejected, NativeAuxKind, NativeBudgetPlan, NativeCancelled, NativeCompactionEvidence, NativeCompactDescription, NativeCompactionProposal, NativeComplete, NativeCounted, NativeSourceTier, NativeCompactCount, CompactCountQuery, OwnedCompactQuery, OwnedSuccessorQuery, NativeCountMode, NativeEndpointConfig, EndpointConfiguration, NativeLeftToken,
    CompactDescriptionInput, NativeCompactProgramResult, NativeFailure, NativeInputLayout, NativeItem, NativeKeepaliveCompleted, NativeModelError, NativeModelHost, NativeStreamReceipt, NativeObservation, NativePollError, NativeDelayTicket, NativeDelayOutcome, PollCode,
    NativeReasoning, NativeText, NativeTool, SubmissionExtent, read_native_preview, read_native_preview_commits, NativeCacheMarkerEvidence, NativeWireDescription, NativeAnthropicEvidence, NativeGenerationCacheScope, NativeGenerationContext,
)
from pal.llm.request_contracts import NativeGenerationInput
from pal.llm.shapes.base import EncodedRequest, ShapeContext
from pal.llm.serde import semantic_message_to_payload
from pal.llm.transport_contracts import (
    LLMHTTPTransportError, LLMProviderStartedError, LLMStreamCancelledError, LLMTransportError,
    LLMStreamControl,
)
from pal.shared import LLMFinishReason
from pal.shared.json_values import thaw_json
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

# Only these legacy aliases contribute to the model protocol. The metadata
# dictionary itself belongs to the trusted IR/history owner, not the shape.
_WIRE_MESSAGE = frozenset({"committed_items", "pal_effort_update", "preserve_replay_for_output_recovery"})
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


def _invalid_model_context(message: LLMMessageIR) -> bool:
    # A claimed tool-context identity still requires its exact provenance.
    # Arbitrary owner annotations never create protocol authority.
    if message.semantic_kind in {"reference", "runtime_context_skill"} and (
            "source_tool_call_id" in message.metadata or "source_tool_name" in message.metadata):
        return not authored_tool_context(message)
    if message.semantic_kind == "runtime_generated_closure":
        return (message.role is not MessageRole.ASSISTANT or message.replay is not None
                or len(message.parts) != 1 or not isinstance(message.parts[0], TextPartIR)
                or message.metadata.get("pal_authored", True) is not True)
    return (message.semantic_kind == "runtime_context_artifact"
            and (message.role is not MessageRole.USER or message.replay is not None))


def _sanitize_message(message: LLMMessageIR, *, marker_evidence: bool = False) -> LLMMessageIR:
    if authored_tool_context(message):
        return replace(message, metadata={})
    if _invalid_model_context(message):
        raise _unsupported("invalid authored context identity")
    metadata = {key: value for key, value in message.metadata.items() if key in _WIRE_MESSAGE}
    if marker_evidence and message.metadata.get("continuity_part_index") == 0:
        metadata["continuity_part_index"] = 0
    return replace(message, metadata=metadata)


def _sanitize_right(messages: tuple[LLMMessageIR, ...] | NativeRightMessages, *,
                    marker_evidence: bool = False) -> tuple[LLMMessageIR, ...] | NativeRightMessages:
    if isinstance(messages, NativeRightMessages):
        # The active pin was already normalized by its native owner. The
        # compatibility reader maps the raw pin only if explicitly requested.
        return NativeRightMessages(messages.batch, tuple(_sanitize_message(m, marker_evidence=marker_evidence) for m in messages.tail),
                                   lambda: tuple(_sanitize_message(m, marker_evidence=marker_evidence) for m in messages._materialize()))
    return tuple(_sanitize_message(m, marker_evidence=marker_evidence) for m in messages)


@dataclass(frozen=True, slots=True)
class _LeftFingerprint:
    source: weakref.ReferenceType[LLMMessageIR]
    digest: bytes
    native_identity: tuple[int | None, ...] = ()

    @classmethod
    def of(cls, message: LLMMessageIR, *, pinned: bool = False) -> "_LeftFingerprint":
        # The old effective-IR compatibility route can hold independent
        # response pins. Fingerprint only authored fields and exact owner
        # identity; the source's weak reference prevents address reuse from
        # becoming a false proof. Native table recipes never need this path.
        try:
            selected = native_message_shell(message) if pinned else None
        except NativeMessageEnvelopeError as exc:
            raise _unsupported(str(exc)) from exc
        authored = selected.message if selected is not None else message
        def identity(value: object | None) -> tuple[int | None, ...]:
            if isinstance(value, tuple):
                return tuple(item for child in value for item in identity(child))
            return (id(value) if value is not None else None,)
        owners = identity(selected.pins) if selected is not None else ()
        canonical = json.dumps(semantic_message_to_payload(authored), ensure_ascii=False, allow_nan=False,
                               sort_keys=True, separators=(",", ":")).encode()
        return cls(weakref.ref(message), hashlib.sha256(canonical).digest(), owners)

    def matches(self, other: "_LeftFingerprint") -> bool:
        if self.digest != other.digest or self.native_identity != other.native_identity:
            return False
        if not self.native_identity:
            return True
        # Holding both source values locally proves the capsule identities
        # are still live. A dead alias must conservatively republish L.
        first, second = self.source(), other.source()
        return first is not None and second is not None


@dataclass(frozen=True, slots=True)
class _LeftPublication:
    token: NativeLeftToken
    source: tuple[_LeftFingerprint, ...] | None


class NativeProjectionSource(StrEnum):
    CONTIGUOUS = "contiguous"
    EFFECTIVE = "compatibility_effective"
    TABLE = "native_table"
    RETAINED_RECOVERY = "native_retained_recovery"


@dataclass(frozen=True, slots=True)
class NativePreparedEvidence:
    wire_bytes: int
    left_count: int
    right_count: int
    source: NativeProjectionSource
    markers: NativeCacheMarkerEvidence | None = None
    left: NativeLeftToken | None = None
    wire_description: NativeWireDescription | None = None
    anthropic: NativeAnthropicEvidence | None = None
    current_generation: bool = True


@dataclass(frozen=True, slots=True)
class NativeRetainedPrefix:
    """Exact prior generation's read authority; never publishes an old L."""
    token: NativeLeftToken | None

    def prepare(self, endpoint: str, request: LLMRequestIR, *, marker_evidence: bool) -> tuple[LLMRequestIR, NativeProjectionSource]:
        token = self.token
        recipe = request.native_history_projection
        if token is not None:
            if (token.endpoint != endpoint or token.scope != request.logical_scope_id or not 0 < token.count <= len(request.messages)
                    or recipe is not None and recipe.prefix_count != token.count):
                raise _unsupported("retained native prefix binding changed")
            messages = recipe.right_messages() if recipe is not None else tuple(request.messages[token.count:])
            source = NativeProjectionSource.TABLE if recipe is not None else NativeProjectionSource.EFFECTIVE
        else:
            if recipe is not None and recipe.prefix_count:
                raise _unsupported("retained native prefix omitted its token")
            messages = recipe.right_messages() if recipe is not None else request.messages
            source = NativeProjectionSource.CONTIGUOUS
        if not isinstance(messages, (tuple, NativeRightMessages)):
            raise _unsupported("retained native prefix layout changed")
        return replace(request, messages=_sanitize_right(messages, marker_evidence=marker_evidence), native_history_projection=None), source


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

    def _left_layout(self, request: LLMRequestIR) -> tuple[int, NativeHistoryProjection | None]:
        recipe = request.native_history_projection
        if not request.logical_scope_id:
            return 0, None
        if self.direct and recipe is not None and recipe.source_messages is request.messages:
            return recipe.prefix_count, recipe
        end = 0
        for message in request.messages:
            if message.prompt_region not in {PromptRegionIR.STABLE_SYSTEM, PromptRegionIR.SETTLED_HISTORY}:
                break
            end += 1
        return end, None

    def prepare(self, endpoint: str, request: LLMRequestIR) -> tuple[LLMRequestIR, NativeLeftToken | None]:
        if self.direct and isinstance(request.messages, NativeRightMessages):
            return replace(request, messages=_sanitize_right(request.messages, marker_evidence=self.host.supports_marker_evidence), native_history_projection=None), None
        end, recipe = self._left_layout(request)
        right = recipe.right_messages() if recipe is not None else tuple(request.messages[end:])
        wire = replace(request, messages=_sanitize_right(right, marker_evidence=self.host.supports_marker_evidence), native_history_projection=None)
        left = self._publish_left(endpoint, request, end, recipe) if request.logical_scope_id else None
        return wire, left

    def measured_left(self, endpoint: str, request: LLMRequestIR) -> tuple[NativeLeftToken | None, int]:
        if not request.logical_scope_id or isinstance(request.messages, NativeRightMessages):
            return None, 0
        end, recipe = self._left_layout(request)
        return self._publish_left(endpoint, request, end, recipe), 0 if recipe is not None else end

    def _publish_left(self, endpoint: str, request: LLMRequestIR, end: int,
                      recipe: NativeHistoryProjection | None) -> NativeLeftToken | None:
        scope = request.logical_scope_id
        key = endpoint, scope
        previous = self._entries.get(key)
        if not end:
            if previous is not None:
                self.host.forget_left(previous.token)
                del self._entries[key]
            return None
        if recipe is not None:
            preamble = (recipe.frozen_preamble if recipe.frozen_preamble is not None and recipe.frozen_preamble.wire_handle is not None
                        else tuple(_sanitize_message(m, marker_evidence=self.host.supports_marker_evidence) for m in request.messages[:recipe.preamble_count]))
            token = self.host.synchronize_left(endpoint, scope, preamble, recipe.batches,
                base=previous.token if previous is not None else None, recipe=recipe)
            if token.count != end:
                raise _unsupported("native history recipe extent changed")
            self._entries[key] = _LeftPublication(token, None)
            return token
        left = request.messages[:end]
        old = previous.source if previous is not None and previous.source is not None else ()
        fingerprints = tuple(
            old[i] if i < len(old) and old[i].source() is message else _LeftFingerprint.of(message, pinned=self.host.supports_pinned_message_slots)
            for i, message in enumerate(left)
        )
        prefix = (previous is None or previous.source is not None) and len(fingerprints) >= len(old) and all(
            a.matches(b) for a, b in zip(old, fingerprints)
        )
        if previous is not None and prefix and len(old) == len(fingerprints):
            token = previous.token
        else:
            append = previous is not None and prefix
            segment = left[len(old):] if append else left
            token = self.host.prepare_left(
                endpoint, scope, tuple(_sanitize_message(m, marker_evidence=self.host.supports_marker_evidence) for m in segment),
                base=previous.token if previous is not None else None, append=append,
            )
        self._entries[key] = _LeftPublication(token, fingerprints)
        return token


_LOCAL_POLICY_FIELDS = frozenset({
    "replay_endpoint_aliases", "max_output_recovery", "max_output_recovery_attempts",
    "max_output_tokens_upper_limit", "prompt_cache", "allow_long_context_pricing",
    "physical_context_window", "request_instruction_mode", "native_model",
})

_RESPONSE_POLICY_FIELDS = _LOCAL_POLICY_FIELDS | frozenset({
    "sampling_policy", "supports_store", "supports_include", "supports_temperature",
    "supports_reasoning.context", "unsupported_request_parameters",
    "request_instruction_mode", "reasoning_context",
    # These are consumed by the bound adapter, compiler, and budget owner.
    # Prompt-cache wire controls remain independently admitted below.
    "compaction_strategy", "continuation_mode", "allow_long_context_pricing",
    "physical_context_window", "prompt_cache", "replay_endpoint_aliases",
})


def native_subscription_account(binding: EndpointCodec) -> str | None:
    """Cold image selection; the model image validates and owns actual authorization."""
    from pal.llm.chatgpt import API_URL, PROFILE
    spec = binding.spec
    if (spec.auth_kind != "oauth" or spec.transport != "websocket"
            or binding.context.wire_shape is not WireShape.OPENAI_RESPONSE
            or spec.base_url.rstrip("/") != API_URL or spec.capabilities_blob.get("access_profile") != PROFILE):
        return None
    service, separator, account = spec.credential_ref.partition(":")
    return account if separator and service == "pal.chatgpt" and account.strip() == account and account else None


def native_subscription_available(host: NativeModelHost) -> bool:
    return host.supports_subscription_access and host.secret_store_configured


def _native_model_assembly(binding: EndpointCodec) -> str | None:
    hooks = binding.response_hooks
    # A manifest-backed native hook is an explicit equivalence declaration.
    # An endpoint override is never silently substituted by a built-in image.
    if hooks.endpoint is not None:
        return None
    if hooks.native_assembly and binding.context.wire_shape in hooks.native_shapes:
        return hooks.native_assembly
    if native_subscription_account(binding) is not None and hooks.provider is None:
        return "chatgpt_assembly"
    # Cold image selection only; the resident and HTTP transport do not
    # decide which provider continuation policy to execute.
    if (hooks.provider is None and binding.context.wire_shape is WireShape.GEMINI_INTERACTIONS
            and binding.spec.supports_response_continuation):
        return "gemini_assembly"
    return None


def _native_access_image(binding: EndpointCodec) -> bool:
    image = binding.spec.native_model
    return _native_model_assembly(binding) == "chatgpt_assembly" or (
        image is not None and "subscription_access" in image.features)


def _native_continuation_image(binding: EndpointCodec) -> bool:
    image = binding.spec.native_model
    return _native_model_assembly(binding) == "gemini_assembly" or (
        image is not None and "response_continuation" in image.features)


def _supports_native_policy(binding: LLMEndpoint, *, shape_policy: bool = False) -> bool:
    spec = binding.spec
    hooks = binding.response_hooks
    if (hooks.provider or hooks.endpoint or hooks.native_assembly) and not (shape_policy and _native_model_assembly(binding)):
        return False
    if binding.context.wire_shape == WireShape.OPENAI_RESPONSE:
        allowed = _RESPONSE_POLICY_FIELDS
        if shape_policy and native_subscription_account(binding) is not None:
            allowed = allowed | {"access_profile"}
        return not (set(spec.request_capabilities) - allowed)
    if not shape_policy and binding.context.capabilities.get("sampling_policy") is not None:
        return False
    common = _LOCAL_POLICY_FIELDS
    if shape_policy:
        common = common | {"sampling_policy", "supports_temperature", "unsupported_request_parameters"}
    if shape_policy and binding.context.wire_shape == WireShape.GEMINI_INTERACTIONS and spec.capabilities_blob.get("continuation_mode") in {"full", "auto"}:
        common = common | {"continuation_mode"}
    return not (set(spec.request_capabilities) - common)


def _native_request_instructions(binding: LLMEndpoint, root_instructions: bool) -> bool:
    from pal.llm.cache_capabilities import supports_request_instructions
    context = binding.context
    if context.wire_shape != WireShape.OPENAI_RESPONSE and not root_instructions:
        return False
    return supports_request_instructions(context.wire_shape, context.model_id, context.base_url, context.capabilities)


class NativeRouteReason(StrEnum):
    DIRECT = "direct"
    ACCESS = "endpoint_access"
    EXTENSION = "provider_or_model_extension"
    WIRE_POLICY = "wire_policy"
    REQUEST = "request_features"
    HISTORY = "history_features"


def native_history_admission(host: NativeModelHost, binding: EndpointCodec, policy: NativeBindingPolicy) -> NativeHistoryAdmission:
    if policy.cold is not None:
        return policy.cold.history
    if isinstance(binding.codec, NativeCodecFence) and not (binding.spec.capabilities_blob.get("stub") or binding.spec.base_url.startswith("stub://")):
        raise LLMTransportError("native endpoint omitted its cold history policy")
    shape = binding.context.wire_shape
    image = _native_model_assembly(binding)
    return NativeHistoryAdmission(
        host.supports_vision_projection and binding.spec.supports_vision,
        host.supports_anthropic_scope and bool(policy.wire_options.get("turn_scoped_instructions")),
        bool(policy.wire_options.get("effort_updates")) and (
            shape is WireShape.OPENAI_RESPONSE or (shape is WireShape.ANTHROPIC_MESSAGES and host.supports_anthropic_scope)),
        bool(image and binding.response_hooks.native_omits_unsigned_reasoning),
        bool(image and binding.response_hooks.native_private_recovery_replay),
        bool(policy.wire_options.get("instructions")),
        host.supports_shape_policy and shape is WireShape.ANTHROPIC_MESSAGES,
        shape is WireShape.OPENAI_RESPONSE,
    )


class NativeRouteAdmission:
    """Pre-submission capability selection, not recovery from a failed send.

    Known unported shape/extension policy is routed to the compatibility
    encoder *before* a native model operation is prepared. Strict native
    preparation delegates request/history semantics to the native budget
    owner; its route selection checks only the endpoint/profile compatibility
    boundary. The explicit legacy inspection keeps the Python semantic
    checks for comparison and direct compatibility calls.
    """

    @staticmethod
    def select(binding: EndpointCodec, request: LLMRequestIR | None, *, root_instructions: bool = False,
               shape_policy: bool = False, anthropic_scope: bool = False, automatic_cache: bool = False,
               response_markers: bool = False, completion_markers: bool = False, anthropic_economics: bool = False,
               gemini_evidence: bool = False, generation_context: bool = False,
               subscription_access: bool = False, vision_projection: bool = False,
               native_binding: NativeBindingPolicy | None = None, check_semantics: bool = True) -> NativeRouteReason:
        if not isinstance(binding, LLMEndpoint):
            return NativeRouteReason.ACCESS
        spec = binding.spec
        vision = vision_projection and spec.supports_vision
        subscription = (subscription_access and shape_policy and native_subscription_account(binding) is not None
                        and _native_access_image(binding))
        if not subscription and (spec.transport != "http" or spec.auth_kind != "api_key_ref" or binding.auth.force_stream or (
                spec.supports_response_continuation and not (shape_policy and _native_continuation_image(binding)))):
            return NativeRouteReason.ACCESS
        if not _supports_native_policy(binding, shape_policy=shape_policy):
            return NativeRouteReason.EXTENSION
        adapter = binding.adapter
        if adapter is not None and (adapter.hook.adjust_messages is not None or adapter.hook.adjust_tools is not None
                                    or adapter.hook.developer_instructions or adapter.hook.cache_profile_ref):
            return NativeRouteReason.EXTENSION
        from pal.llm.cache_capabilities import (CacheProfileError, supports_effort_updates,
                                               supports_turn_scoped_instructions)
        from pal.llm.cache_policy import native_cache_affinity, native_response_marker_policy, native_completion_marker_policy, native_anthropic_policy, request_cache_context
        context = binding.context
        responses = context.wire_shape == WireShape.OPENAI_RESPONSE
        if context.wire_shape is WireShape.GEMINI_INTERACTIONS and not gemini_evidence:
            return NativeRouteReason.WIRE_POLICY
        scoped_route = (bool(native_binding.wire_options.get("turn_scoped_instructions")) if native_binding is not None else
                        supports_turn_scoped_instructions(context.wire_shape,spec.model_id,spec.base_url,spec.capabilities_blob))
        effort_route = (bool(native_binding.wire_options.get("effort_updates")) if native_binding is not None else
                        supports_effort_updates(context.wire_shape,spec.model_id,spec.base_url,spec.capabilities_blob))
        scoped = anthropic_scope and scoped_route
        effort = ((responses and (native_binding is None or effort_route))
                  or (anthropic_scope and context.wire_shape == WireShape.ANTHROPIC_MESSAGES and effort_route))
        if ((scoped_route and not scoped)
                or (not responses and ((not shape_policy and any(level != "off" for level in spec.thinking_levels_blob))
                    or (effort_route and not effort)))):
            return NativeRouteReason.WIRE_POLICY
        if native_binding is not None:
            if (native_binding.marker is not None and not (response_markers if responses else completion_markers)
                    or native_binding.economic is not None and not anthropic_economics):
                return NativeRouteReason.WIRE_POLICY
        else:
            try:
                context = request_cache_context(context, request.metadata if request is not None else {})
                if (native_cache_affinity(context, automatic=automatic_cache) is None
                        and not (automatic_cache and ((response_markers and native_response_marker_policy(context) is not None)
                            or (completion_markers and native_completion_marker_policy(context) is not None)
                            or (anthropic_economics and native_anthropic_policy(context) is not None)))):
                    return NativeRouteReason.WIRE_POLICY
            except CacheProfileError:
                return NativeRouteReason.WIRE_POLICY
        if request is None:
            return NativeRouteReason.DIRECT
        if spec.supports_response_continuation:
            legacy_scope = "" if request.logical_scope_id else request.metadata.get("prompt_cache_scope_id") or ""
            if not isinstance(legacy_scope, str):
                return NativeRouteReason.WIRE_POLICY
            if not generation_context and (request.metadata.get("purpose") == "memory_compaction_engine" or legacy_scope):
                return NativeRouteReason.WIRE_POLICY
        if not check_semantics:
            return NativeRouteReason.DIRECT
        policy = request.policy
        if (policy.thinking_selection != "configured"
                or (policy.thinking_budget_tokens is not None and not (shape_policy and context.wire_shape == WireShape.ANTHROPIC_MESSAGES))
                or policy.tool_choice not in {"auto", "omit", "required", "none"}
                or (request.request_instructions and not (bool(native_binding.wire_options.get("instructions")) if native_binding is not None else
                    _native_request_instructions(binding, root_instructions)))
                or (not responses and (policy.reasoning_context is not None
                    or (not shape_policy and policy.thinking_level not in {None, ThinkingLevel.OFF})))):
            return NativeRouteReason.REQUEST
        from pal.llm.replay_compatibility import REPLAY_BINDINGS_KEY
        accepted = {(context.wire_shape.value, spec.endpoint_id, spec.model_id)}
        bindings = request.metadata.get(REPLAY_BINDINGS_KEY, ())
        if not isinstance(bindings, (tuple, list)):
            return NativeRouteReason.REQUEST
        for item in bindings:
            if isinstance(item, (tuple, list)) and len(item) == 3 and all(isinstance(field, str) for field in item):
                accepted.add((item[0], item[1], item[2]))
        # Messages with unsigned reasoning are projected exactly as the
        # portable DeepSeek adapter did (text and calls, not synthesized
        # thinking signatures). Other model images retain strict proof.
        unbound_reasoning_ok = bool(_native_model_assembly(binding) and binding.response_hooks.native_omits_unsigned_reasoning)
        def message_ok(message: LLMMessageIR) -> bool:
            if authored_tool_context(message):
                message = replace(message, metadata={})
            if (message.state != MessageState.COMPLETE or (message.instruction_scope != InstructionScopeIR.PERSISTENT and not scoped)
                    or _invalid_model_context(message)):
                return False
            if "pal_effort_update" in message.metadata and not effort:
                return False
            replay = message.replay
            if "preserve_replay_for_output_recovery" in message.metadata:
                if (not (_native_model_assembly(binding) and binding.response_hooks.native_private_recovery_replay)
                        or message.metadata["preserve_replay_for_output_recovery"] is not True
                        or message.role is not MessageRole.ASSISTANT or replay is None
                        or (replay.wire_shape.value, replay.endpoint_id, replay.model_id)
                            != (context.wire_shape.value, spec.endpoint_id, spec.model_id)
                        or message.prompt_region in {PromptRegionIR.STABLE_SYSTEM, PromptRegionIR.SETTLED_HISTORY}):
                    return False
            if replay is not None and (replay.wire_shape.value, replay.endpoint_id, replay.model_id) not in accepted:
                # An opaque incompatibility is reported by the replay guard;
                # nonopaque history may need the legacy semantic projection.
                return False
            if isinstance(message.parts, NativeTerminalParts):
                facts = message.parts.receipt.pin.response_part_facts()
                if facts is not None:
                    image, reasoning = facts
                    return not image and (not reasoning or replay is not None or unbound_reasoning_ok)
            return all(isinstance(part, (TextPartIR, ToolCallIR, ToolResultIR))
                       or (vision and message.role is MessageRole.USER and isinstance(part, ImagePartIR))
                       or (isinstance(part, ReasoningPartIR) and (replay is not None or unbound_reasoning_ok)) for part in message.parts)

        def facts_ok(facts) -> bool:
            return not ((facts.has_image and not vision) or (facts.unbound_reasoning and not unbound_reasoning_ok) or (facts.effort_update and not effort) or (facts.scoped_instruction and not scoped)
                        or any(identity not in accepted for identity in facts.replay_bindings))

        recipe = request.native_history_projection
        if recipe is not None and recipe.source_messages is request.messages:
            if ((recipe.frozen_preamble is None or not recipe.frozen_preamble.plain_instruction)
                    and not all(message_ok(message) for message in request.messages[:recipe.preamble_count])):
                return NativeRouteReason.HISTORY
            offset = recipe.preamble_count
            for batch in recipe.batches[:recipe.series_offset]:
                count = len(batch.message_ids)
                facts = batch.facts
                if facts is not None:
                    if not facts_ok(facts):
                        return NativeRouteReason.HISTORY
                elif not all(message_ok(message) for message in request.messages[offset:offset + count]):
                    # Older optional ABI declaration: no native facts.
                    return NativeRouteReason.HISTORY
                offset += count
            if recipe.settled_series is not None and not facts_ok(recipe.settled_series.facts):
                return NativeRouteReason.HISTORY
            messages = recipe.right_messages()
        else:
            messages = request.messages
        if isinstance(messages, NativeRightMessages):
            facts = messages.batch.facts
            if facts is None or not facts_ok(facts):
                return NativeRouteReason.HISTORY
            messages = messages.tail
        return NativeRouteReason.DIRECT if all(message_ok(message) for message in messages) else NativeRouteReason.HISTORY


def _admit(binding: EndpointCodec, request: LLMRequestIR, encoded: EncodedRequest | None, *, stream: bool,
           chain: bool, split: bool = False, retained: bool = False, root_instructions: bool = False,
           shape_policy: bool = False, anthropic_scope: bool = False,
           subscription_access: bool = False, native_binding: NativeBindingPolicy | None = None) -> tuple[LLMEndpoint, LLMRequestIR, dict[str, Any] | None]:
    if not isinstance(binding, LLMEndpoint):
        raise _unsupported("unbound endpoint")
    spec = binding.spec
    if isinstance(binding.codec, NativeCodecFence):
        if native_binding is None or chain or encoded is not None or not split:
            raise _unsupported("strict native invocation requires its bound semantic surface")
        # The image owns access/shape validation. Preserve the exact input
        # pin and do not run a second compatibility compiler here.
        return binding, request, None
    subscription = (subscription_access and shape_policy and native_subscription_account(binding) is not None
                    and _native_access_image(binding))
    if chain or (subscription and (encoded is not None or not stream or not split)) or (
            not subscription and (spec.transport != "http" or spec.auth_kind != "api_key_ref")):
        raise _unsupported("endpoint access or continuation policy")
    if not _supports_native_policy(binding, shape_policy=shape_policy):
        raise _unsupported("endpoint-specific policy")
    if encoded is not None and (encoded.extra_body or encoded.applied_cache_breakpoint_message_ids):
        raise _unsupported("wire extension or explicit cache marker")
    if encoded is None:
        from pal.llm.cache_capabilities import supports_effort_updates, supports_turn_scoped_instructions
        from pal.llm.ir import ThinkingLevel
        responses = binding.context.wire_shape == WireShape.OPENAI_RESPONSE
        scoped_route=(bool(native_binding.wire_options.get("turn_scoped_instructions")) if native_binding is not None else
                      supports_turn_scoped_instructions(binding.context.wire_shape,spec.model_id,spec.base_url,spec.capabilities_blob))
        effort_route=(bool(native_binding.wire_options.get("effort_updates")) if native_binding is not None else
                      supports_effort_updates(binding.context.wire_shape,spec.model_id,spec.base_url,spec.capabilities_blob))
        if (not split or (binding.auth.force_stream and not subscription)
                or (spec.supports_response_continuation and not (subscription or (shape_policy and _native_continuation_image(binding))))
                or (request.policy.thinking_budget_tokens is not None and not (shape_policy and binding.context.wire_shape == WireShape.ANTHROPIC_MESSAGES))
                or (scoped_route and not anthropic_scope)
                or (not responses and ((not shape_policy and request.policy.thinking_level not in {None, ThinkingLevel.OFF})
                    or request.policy.reasoning_context is not None
                    or (effort_route and not anthropic_scope)))):
            raise _unsupported("native direct model policies")
    if request.request_instructions and not (bool(native_binding.wire_options.get("instructions")) if native_binding is not None else
                                             _native_request_instructions(binding,root_instructions)):
        raise _unsupported("request instructions")
    if retained and split and encoded is None:
        return binding, request, None
    messages = request.messages if split else tuple(_sanitize_message(message) for message in request.messages)
    # The exact semantic JSON projection is checked by the native converter
    # before it stages a request. Only protocol framing defaults are added.
    if encoded is None:
        return binding, replace(request, messages=messages, metadata={}), None
    proof = thaw_json(encoded.payload)
    if stream:
        proof["stream"] = True
        if spec.wire_shape == WireShape.OPENAI_COMPLETION:
            proof["stream_options"] = {"include_usage": True}
    elif proof.get("stream") is False:
        proof.pop("stream")
    return binding, replace(request, messages=messages, metadata={}), proof


@dataclass(slots=True)
class _Stream:
    host: NativeModelHost
    number: int
    poll_fd: int | None = None
    presentation_id: str | None = None
    closed: bool = False

    def rebind_presentation(self, response_id: str) -> None:
        if self.presentation_id is None or not response_id:
            raise LLMTransportError("native presentation rebind unavailable")
        self.presentation_id = response_id

    def pull(self) -> NativeObservation:
        return self.host.next(self.number)

    def pull_polled(self) -> NativeObservation:
        """Synchronous edge for the same FF receipt program, not a second pull."""
        if self.poll_fd is None or self.presentation_id is not None:
            raise RuntimeError("native synchronous poll requires an observation descriptor")
        poll = select.poll()
        poll.register(self.poll_fd, select.POLLIN)
        ticket = self.host.begin_poll(self.number)
        interrupted: BaseException | None = None
        cancel_error: Exception | None = None
        while True:
            try:
                poll.poll()
            except KeyboardInterrupt as exc:
                if interrupted is None:
                    interrupted = exc
                    try:
                        self.cancel()
                    except Exception as failed:
                        cancel_error = failed
                continue
            observed, error = self.host.take_poll(self.number, ticket)
            if observed is None and error is None:
                continue
            if interrupted is not None:
                if error is not None:
                    raise error from interrupted
                if cancel_error is not None:
                    raise cancel_error from interrupted
                raise interrupted
            if error is not None:
                if observed is not None:
                    error.add_note("native observation receipt joined after wake failure")
                raise error
            if observed is None:
                raise LLMProviderStartedError("native observation receipt missing")
            return observed

    async def pull_async(self) -> NativeObservation | NativePresentationUpdate:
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
            ticket = self.host.begin_poll(self.number, presentation=self.presentation_id is not None)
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
                if self.presentation_id is None:
                    observed, error = self.host.take_poll(self.number, ticket)
                else:
                    observed, error = self.host.take_presentation_poll(self.number, ticket, self.presentation_id)
                if observed is None and error is None:
                    ready = loop.create_future()
                    continue
                if cancellation is not None:
                    if error is not None:
                        raise error from cancellation
                    if cancel_error is not None:
                        raise cancel_error from cancellation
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

    def accept(self) -> NativeAnthropicSettlement | None:
        if self.closed:
            raise LLMProviderStartedError("native generation already closed")
        if self.poll_fd is not None:
            self.host.close_poll(self.number)
            self.poll_fd = None
        result = self.host.accept_stream(self.number)
        self.closed = True
        return result

    def close(self) -> FdCloseOutcome:
        if self.closed:
            return FdCloseOutcome.detached()
        try:
            if self.poll_fd is not None:
                self.host.close_poll(self.number)
                self.poll_fd = None
            self.host.close_stream(self.number)
            self.closed = True
        except (NativeModelError, NativePollError):
            return FdCloseOutcome.uncertain("native model stream close unconfirmed")
        return FdCloseOutcome.detached()



@dataclass(slots=True)
class NativeGenerationSettlement:
    """Exact joined generation authority, handed off only after native completion."""
    capability: FdCapability[_Stream]
    settled: bool = False

    def finish(self, accepted: bool) -> NativeAnthropicSettlement | NativeCarrierSettlement | None:
        if self.settled:
            raise LLMProviderStartedError("native generation acceptance already settled")
        self.settled = True
        try:
            return self.capability.call_sync(lambda stream: stream.accept()) if accepted else None
        finally:
            outcome = self.capability.release_sync(reuse=False)
            if outcome is not None and not outcome.is_detached:
                raise LLMProviderStartedError("native generation settlement close unconfirmed")


@dataclass(slots=True)
class NativePull:
    """One typed observation effect. Its resource authority stays in FdLease."""
    capability: FdCapability[_Stream]
    _value: NativeObservation | NativePresentationUpdate | None = None
    _error: BaseException | None = None

    def execute_sync(self) -> None:
        if self._value is not None or self._error is not None:
            raise RuntimeError("native pull effect already settled")
        try:
            self._value = self.capability.call_sync(lambda resource: resource.pull_polled())
        except Exception as exc:
            self._error = exc

    async def execute(self) -> None:
        if self._value is not None or self._error is not None:
            raise RuntimeError("native pull effect already settled")
        try:
            self._value = await self.capability.call_async(lambda resource: resource.pull_async())
        except asyncio.CancelledError:
            raise
        except Exception as exc:
            self._error = exc

    def result(self) -> NativeObservation | NativePresentationUpdate:
        if self._error is not None:
            raise self._error
        if self._value is None:
            raise RuntimeError("native pull effect resumed without its joined receipt")
        return self._value


@dataclass(slots=True)
class _DelayResource:
    host: NativeModelHost
    ticket: NativeDelayTicket
    joined: bool = False

    def cancel(self) -> None:
        if not self.joined:
            self.host.cancel_delay(self.ticket)

    def take(self) -> NativeDelayOutcome:
        try:
            value = self.host.take_delay(self.ticket)
        except NativePollError as exc:
            # An IO outcome is consumed by the native owner; BUSY is not.
            if exc.code is PollCode.IO:
                self.joined = True
            raise
        self.joined = True
        return value

    def wait(self) -> NativeDelayOutcome:
        poll = select.poll()
        poll.register(self.ticket.fd, select.POLLIN)
        poll.poll()
        return self.take()

    async def wait_async(self) -> NativeDelayOutcome:
        loop = asyncio.get_running_loop()
        ready = loop.create_future()
        def notify():
            if not ready.done():
                ready.set_result(None)
        loop.add_reader(self.ticket.fd, notify)
        cancellation: asyncio.CancelledError | None = None
        cancel_error: Exception | None = None
        try:
            while True:
                try:
                    await asyncio.shield(ready)
                    break
                except asyncio.CancelledError as exc:
                    if cancellation is None:
                        cancellation = exc
                        try:
                            self.cancel()
                        except Exception as failed:
                            cancel_error = failed
        finally:
            # Remove the reader before take releases the descriptor.
            loop.remove_reader(self.ticket.fd)
        value = self.take()
        if cancellation is not None:
            if cancel_error is not None:
                raise cancel_error from cancellation
            raise cancellation
        return value

    def close(self) -> FdCloseOutcome:
        # Emergency cleanup only (registration/binding failure before wait).
        # Cancel first and join the exact native receipt before releasing.
        if not self.joined:
            try:
                self.cancel()
                self.wait()
            except (NativePollError, OSError):
                if not self.joined:
                    return FdCloseOutcome.uncertain("native retry delay join unconfirmed")
                raise
        return FdCloseOutcome.detached()


@dataclass(frozen=True, slots=True)
class NativeDelay:
    seconds: float
    host: NativeModelHost | None = None
    control: LLMStreamControl | None = None

    def _resource(self) -> _DelayResource:
        assert self.host is not None
        return _DelayResource(self.host, self.host.begin_delay(round(self.seconds * 1000)))

    def _check(self, result: NativeDelayOutcome) -> None:
        if self.control is not None:
            self.control.raise_if_cancelled()
        if result is NativeDelayOutcome.CANCELLED:
            raise LLMStreamCancelledError("native retry delay cancelled")

    def execute_sync(self) -> None:
        if self.host is None or not self.host.supports_retry_delay:
            time.sleep(self.seconds)
            return
        resource = self._resource()
        try:
            self._check(resource.wait())
        finally:
            outcome = resource.close()
            if not outcome.is_detached:
                raise LLMTransportError("native retry delay close unconfirmed")

    async def execute(self) -> None:
        if self.host is None or not self.host.supports_retry_delay:
            await asyncio.sleep(self.seconds)
            return
        resource = self._resource()
        owner = FdLease(resource_kind="llm.native.retry_delay", _resource=resource,
                        closer_sync=lambda x: x.close(), hard_closer_sync=lambda x: x.close())
        capability = owner.acquire(operation_id="llm.retry_delay", interrupt=lambda x, reason: x.cancel())
        bound = False
        try:
            if self.control is not None:
                self.control.bind(capability)
                bound = True
            self._check(await capability.call_async(lambda x: x.wait_async()))
        finally:
            if bound:
                assert self.control is not None
                self.control.unbind(capability)
            outcome = capability.release_sync(reuse=False)
            if outcome is not None and not outcome.is_detached:
                raise LLMTransportError("native retry delay close unconfirmed")


NativeUpdate = LLMResponseUpdate | NativePresentationUpdate | NativePull | NativeAttemptRejected
NativeProgramItem = NativeUpdate | NativeDelay


def materialize_presentation(update: NativePresentationUpdate) -> LLMResponseIR:
    """Only failure/recovery compatibility paths reconstruct a partial IR."""
    receipt = update.preview
    message = LLMMessageIR(MessageRole.ASSISTANT, NativePreviewParts(receipt, read_native_preview),
                           message_id=update.response_id, state=MessageState.IN_PROGRESS,
                           metadata=NativePreviewMetadata(receipt, read_native_preview_commits))
    return LLMResponseIR(message, update.finish_reason, attempt_ids=(update.response_id,))


def _failure(value: NativeFailure) -> Exception:
    native = NativeModelError(value)
    if value.access is not None:
        from pal.llm.chatgpt import PROFILE, ChatGPTError
        access = value.access
        if access.profile == "api_key_ref" and access.code == "credential_unavailable":
            from pal.llm.credentials import LLMCredentialUnavailableError
            error = LLMCredentialUnavailableError("native endpoint has no usable credential")
            error.__cause__ = native
            return error
        if access.profile == PROFILE:
            paused = None if access.pause is AccessPauseReceipt.NOT_REQUIRED else access.pause is AccessPauseReceipt.PERSISTED
            error = ChatGPTError(access.code, status=access.status, param=access.parameter,
                                 request_id=access.request_id, diagnostic=value.diagnostic, pause_persisted=paused)
            error.__cause__ = native
            return error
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


def _sampling_option(value: object) -> str:
    # "supported" is the documented endpoint spelling of the image's
    # standard sampler. Unknown spellings still reach mount validation.
    if value is None or value == "supported":
        return "standard"
    if not isinstance(value, str):
        raise _unsupported("sampling policy")
    return value


def _native_policy_selection(binding: EndpointCodec, metadata: Mapping[str, Any]) -> Mapping[str, Any] | None:
    from pal.llm.cache_policy import CacheProfileError
    selection = metadata.get("cache_policy_selection")
    if selection is None:
        snapshot = metadata.get("cache_policy_snapshot")
        if isinstance(snapshot, Mapping) and isinstance(entry := snapshot.get(binding.spec.endpoint_id), Mapping):
            selection = entry.get("policy")
    if selection is not None and not isinstance(selection, Mapping):
        raise CacheProfileError("cache policy selection must be an object")
    return selection


def native_policy_capabilities(binding: EndpointCodec, metadata: Mapping[str, Any]) -> Mapping[str, Any]:
    caps = binding.spec.request_capabilities
    selection = _native_policy_selection(binding, metadata)
    return caps if selection is None else {**caps, "prompt_cache": selection}


def native_binding_policy(host: NativeModelHost, binding: EndpointCodec, metadata: Mapping[str, Any], *,
                          minimum: int = 1024, threshold: int = 1024,
                          require_hook: bool = True, observe_cold: bool = False,
                          default_recovery_attempts: int = 3) -> NativeBindingPolicy:
    from pal.llm.cache_policy import CacheProfileError
    assembly = _native_model_assembly(binding)
    strict = isinstance(binding.codec, NativeCodecFence)
    hooks = binding.response_hooks
    # Metadata/selection queries do not execute a response hook. Generation
    # must have its exact declared image, never silently use the default.
    if strict and require_hook and (hooks.provider or hooks.endpoint or hooks.native_assembly) and assembly is None:
        raise CacheProfileError("native provider hook has no image for this endpoint shape")
    # Stub endpoints are explicit local test fixtures, never provider routes.
    stub = bool(binding.spec.capabilities_blob.get("stub")) or binding.spec.base_url.startswith("stub://")
    return host.bound_binding_policy(binding.spec, assembly or "default_assembly",
        selection=_native_policy_selection(binding, metadata), minimum=minimum, threshold=threshold,
        strict_endpoint=strict and not stub, observe_cold=observe_cold,
        default_recovery_attempts=default_recovery_attempts)


def native_observer_context(binding: EndpointCodec, metadata: Mapping[str, Any], policy: NativeBindingPolicy) -> ShapeContext:
    from pal.llm.cache_capabilities import PromptCacheCapabilities, PromptCacheDialect
    dialect = PromptCacheDialect(policy.dialect)
    return replace(binding.context, capabilities=native_policy_capabilities(binding, metadata),
        native_cache_binding=PromptCacheCapabilities(dialect.value,
          dialect if policy.mode in {"explicit", "hybrid"} else PromptCacheDialect.NONE,
          dialect if policy.mode == "implicit" else PromptCacheDialect.NONE))


def native_cache_lifetime(host: NativeModelHost, binding: EndpointCodec, context: ShapeContext,
                          requested_ttls: tuple[str, ...]) -> NativeCacheLifetime:
    spec = binding.spec
    options = context.capabilities.get("prompt_cache") or {}
    return host.cache_lifetime(_native_model_assembly(binding) or "default_assembly",
        provider=context.provider_id, model=context.model_id, shape=context.wire_shape.value,
        url=spec.base_url, auth=spec.auth_kind, transport=spec.transport, requested_ttls=requested_ttls,
        reminder_ttl=options.get("reminder_ttl_seconds"), general=options.get("protocol") == "general")


def native_paid_keepalive_supported(host: NativeModelHost, binding: EndpointCodec, ttls: tuple[str, ...]) -> bool:
    if host.owns_cache_lifetime:
        return native_cache_lifetime(host,binding,binding.context,ttls).paid is not None
    from pal.llm.cache_capabilities import keepalive_profile
    return keepalive_profile(binding.spec,ttls) is not None


def anthropic_keepalive_supported(host: NativeModelHost, binding: EndpointCodec) -> bool:
    return (binding.context.wire_shape is WireShape.ANTHROPIC_MESSAGES
            and host.supports_anthropic_keepalive_host and host.supports_anthropic_compact_claim
            and native_paid_keepalive_supported(host,binding,("1h",)))


def marker_keepalive_supported(host: NativeModelHost, binding: EndpointCodec) -> bool:
    return (host.supports_retained_marker_keepalive and host.secret_store_configured
            and isinstance(binding, LLMEndpoint) and binding.context.wire_shape is WireShape.OPENAI_RESPONSE
            and native_paid_keepalive_supported(host,binding,("30m",)))


def invoke_native_anthropic_keepalive(
    host: NativeModelHost, binding: LLMEndpoint, token: NativeKeepaliveToken, *,
    timeout_seconds: float, control: LLMStreamControl,
    current: Callable[[], bool], admission: Callable[[LLMEndpoint], ContextManager[None]],
    on_evidence: Callable[[NativeProviderEvidence], None],
) -> bool:
    """Open the exact accepted carrier; never invoke the request compiler."""
    control.raise_if_cancelled()
    with admission(binding):
        if not current():
            raise _unsupported("native keepalive carrier expired or retired")
        receipt = host.prepare_keepalive(binding.spec.endpoint_id, token, timeout_ms=int(timeout_seconds * 1000))
    try:
        resource = _Stream(host, receipt.stream_id, receipt.poll_fd)
        owner = FdLease(resource_kind="llm.native.keepalive", _resource=resource,
                        closer_sync=lambda x: x.close(), hard_closer_sync=lambda x: x.close())
        capability = owner.acquire(operation_id="llm.keepalive", interrupt=lambda x, reason: x.cancel())
    except BaseException:
        host.close_stream(receipt.stream_id)
        raise
    bound = False
    accepted = False
    try:
        control.bind(capability)
        bound = True
        if not current():
            raise _unsupported("native keepalive carrier expired or retired before pull")
        while True:
            control.raise_if_cancelled()
            value = capability.call_sync(lambda stream: stream.pull())
            control.raise_if_cancelled()
            if isinstance(value, NativeActivity):
                if value.evidence is not None:
                    on_evidence(value.evidence)
                if value.http_status is not None:
                    accepted = 200 <= value.http_status < 300
                    if accepted:
                        control.mark_provider_started()
                elif accepted:
                    control.touch_network()
            elif isinstance(value, NativeKeepaliveCompleted):
                on_evidence(value.evidence)
                return accepted
            elif isinstance(value, NativeFailure):
                if value.evidence is not None:
                    on_evidence(value.evidence)
                raise _failure(value)
            elif isinstance(value, NativeCancelled):
                raise LLMStreamCancelledError("native keepalive cancelled")
            else:
                raise LLMProviderStartedError("unexpected native keepalive observation")
    finally:
        try:
            outcome = capability.release_sync(reuse=False)
            if outcome is not None and not outcome.is_detached:
                raise LLMProviderStartedError("native keepalive stream close unconfirmed")
        finally:
            if bound:
                control.unbind(capability)


def _bound_native_config(host: NativeModelHost, bound: LLMEndpoint, request: LLMRequestIR, *,
                         key: str, key_access: dict[str,str] | None, account: str | None,
                         anthropic_policy: NativeAnthropicPolicy | None) -> EndpointConfiguration:
    """Cold data-only mount; provider wire flags are declared by the model image."""
    from pal.llm.cache_policy import binding_affinity,binding_marker,binding_economic
    from pal.llm.replay_compatibility import REPLAY_BINDINGS_KEY
    spec=bound.spec
    policy=native_binding_policy(host,bound,request.metadata,
        minimum=anthropic_policy.minimum if anthropic_policy else 1024,
        threshold=anthropic_policy.threshold if anthropic_policy else 1024)
    economic=binding_economic(policy)
    marker=binding_marker(policy,bound.context.wire_shape)
    if anthropic_policy is not None and economic != anthropic_policy:
        raise _unsupported("native endpoint policy changed before mount")
    affinity=binding_affinity(policy)
    options=thaw_json(policy.wire_options)
    if key_access is not None:
        options["api_key_access"]=key_access
    options["vision"]=bool(spec.supports_vision)
    if account is not None:
        options.update(access_account=account,generation_transport="websocket",
            continuation_mode=spec.capabilities_blob.get("continuation_mode","auto"))
    if bound.context.wire_shape is not WireShape.GEMINI_INTERACTIONS:
        options["cache_affinity"]={"kind":affinity.kind.value,"profile":affinity.profile}
    if economic is not None:
        options["anthropic_cache_policy"]=economic.wire()
        options["anthropic_cache_binding"]=economic.generation
        if anthropic_keepalive_supported(host,bound):
            options["anthropic_keepalive"]=True
    if marker is not None:
        options["cache_marker_policy"]={"mode":marker.mode,"gateway":marker.gateway,"lookup_limit":marker.lookup_limit}
        if marker.mode=="explicit" and marker_keepalive_supported(host,bound):
            options["response_keepalive"]=True
        if marker.mode=="explicit" and not marker.gateway and policy.route.compact == "openai_responses":
            compact_scope=str(request.metadata.get("prompt_cache_scope_id") or "pal:resident") if not request.logical_scope_id else "pal:resident"
            options["compact_cache_marker_policy"]={"lookup_limit":marker.lookup_limit,"profile":marker.affinity.profile,"empty_scope":compact_scope}
    if "effort_updates" in options:
        options.update(native_origin=host.route_identity(spec),thinking_levels=spec.thinking_levels_blob)
    bindings=request.metadata.get(REPLAY_BINDINGS_KEY,())
    if not isinstance(bindings,(list,tuple)):
        raise _unsupported("replay binding policy")
    exact=[]
    for item in bindings:
        if not isinstance(item,(list,tuple)) or len(item)!=3 or not all(isinstance(field,str) and field.strip() for field in item):
            raise _unsupported("replay binding policy")
        exact.append(tuple(item))
    target=(spec.wire_shape,spec.endpoint_id,spec.model_id)
    compatible=sorted({identity for identity in exact if identity[0]==spec.wire_shape and identity!=target})
    if compatible:
        options["replay_bindings"]=compatible
        aliases=spec.capabilities_blob.get("replay_endpoint_aliases",{})
        origin=host.route_identity(spec)
        accepted=sorted({identity[1] for identity in compatible if identity[2]==spec.model_id and aliases.get(identity[1])==origin})
        if accepted:
            options["replay_aliases"]=accepted
    if policy.route.counter is not None:
        options["count_input"] = True
    if policy.route.compact == "openai_responses":
        options["compact"] = True
    image=spec.native_model
    if image is not None and image.options:
        options["assembly_options"]=thaw_json(image.options)
    identity=("native-model-binding",json.dumps(options,sort_keys=True,ensure_ascii=False,allow_nan=False,separators=(",",":")))
    cached=host.cached_endpoint_plan(spec.endpoint_id,bound.lineage_generation,key,tuple(exact),identity)
    if cached is not None:
        return cached
    scope=hashlib.sha256(b"\0".join(value.encode() for value in (spec.endpoint_id,spec.base_url,key))).hexdigest()
    config=NativeEndpointConfig(spec.endpoint_id,spec.model_id,spec.base_url.rstrip("/") if account is not None else spec.base_url,
        spec.wire_shape,scope,(),options=options,model_assembly=_native_model_assembly(bound) or "default_assembly",
        common_strategy=image.common_strategy if image is not None else "common_strategies")
    return host.remember_endpoint_plan(config,bound.lineage_generation,key,tuple(exact),identity)


def _native_config(host: NativeModelHost, bound: LLMEndpoint, request: LLMRequestIR, *, auxiliary: bool = False,
                   anthropic_policy: NativeAnthropicPolicy | None = None) -> EndpointConfiguration:
    spec = bound.spec
    account = native_subscription_account(bound)
    native_key = account is None and spec.auth_kind == "api_key_ref" and host.supports_api_key_access and host.secret_store_configured
    key_access: dict[str, str] | None = None
    if account is not None:
        if auxiliary or not native_subscription_available(host) or not _native_access_image(bound):
            raise _unsupported("native subscription access binding")
        # Only a stable profile identity is cached. The model image resolves
        # and rotates actual tokens inside its transactional native owner.
        key = "subscription:" + account
    elif native_key:
        # The compiler supplies identity, never key material. The bound
        # model image resolves the environment or encrypted store once.
        from pal.llm.credentials import LLMCredentialUnavailableError
        reference = str(spec.credential_ref or "").strip()
        if not reference:
            raise LLMCredentialUnavailableError("native endpoint has no credential reference")
        service, separator, account_name = reference.partition(":")
        service = service.strip()
        if not separator or not service:
            service, account_name = reference, "api-key"
        header, prefix = _AUTH[bound.context.wire_shape]
        key_access = {"environment": reference, "service": service, "account": account_name.strip() or "api-key",
                      "header": header, "prefix": prefix}
        key = f"api-key-ref:{host.credential_generation}:{reference}"
    else:
        key = bound.auth.resolve()
    if isinstance(bound.codec,NativeCodecFence):
        return _bound_native_config(host,bound,request,key=key,key_access=key_access,account=account,anthropic_policy=anthropic_policy)
    from pal.llm.replay_compatibility import REPLAY_BINDINGS_KEY
    bindings = request.metadata.get(REPLAY_BINDINGS_KEY, ())
    from pal.llm.cache_policy import NativeCacheAffinity, native_cache_affinity, native_response_marker_policy, native_completion_marker_policy, request_cache_context
    affinity = NativeCacheAffinity()
    affinity_identity: tuple[str, ...] = affinity.identity
    bind_affinity = host.supports_automatic_cache
    cache_context = request_cache_context(bound.context, request.metadata)
    shared_marker_mount = host.shares_marker_aux_mount
    marker_policy = native_response_marker_policy(cache_context) if host.supports_marker_evidence and (shared_marker_mount or not auxiliary) else None
    if not auxiliary and host.supports_completion_provider_evidence and host.supports_completion_wire_diagnostics:
        marker_policy = marker_policy or native_completion_marker_policy(cache_context)
    compact_policy = native_response_marker_policy(cache_context) if ((shared_marker_mount or auxiliary) and host.supports_compact_cache_markers
        and bound.adapter is not None and bound.adapter.compaction_strategy == "openai_responses") else None
    if compact_policy is not None and (compact_policy.mode != "explicit" or compact_policy.gateway):
        compact_policy = None
    compact_scope = (str(request.metadata.get("prompt_cache_scope_id") or "pal:resident") if not request.logical_scope_id else "pal:resident") if compact_policy is not None else ""
    if bind_affinity:
        selected = anthropic_policy.affinity if anthropic_policy is not None else marker_policy.affinity if marker_policy is not None else native_cache_affinity(cache_context, automatic=True)
        if selected is None:
            # Count and description never inherit generation cache controls.
            # A separate operation-specific shape policy applies only to actual
            # standalone compact, leaving earlier count wire unchanged.
            if not auxiliary:
                raise _unsupported("native automatic cache policy")
            bind_affinity = False
            affinity_identity = (("auxiliary_compact_markers", *compact_policy.identity, compact_scope)
                                 if compact_policy is not None else ("auxiliary_unbound", ""))
        else:
            affinity = selected
            affinity_identity = anthropic_policy.identity if anthropic_policy is not None else marker_policy.identity if marker_policy is not None else affinity.identity
            if compact_policy is not None:
                affinity_identity = (*affinity_identity, "compact_markers", compact_scope)
    heartbeat = anthropic_policy is not None and anthropic_keepalive_supported(host, bound)
    marker_heartbeat = marker_policy is not None and marker_policy.mode == "explicit" and marker_keepalive_supported(host,bound)
    if heartbeat:
        affinity_identity = (*affinity_identity, "anthropic-keepalive")
    if marker_heartbeat:
        affinity_identity = (*affinity_identity, "response-keepalive")
    if host.retains_mount_plan:
        cached = host.cached_endpoint_plan(spec.endpoint_id, bound.lineage_generation, key, bindings, affinity_identity)
        if cached is not None:
            return cached
    header, prefix = _AUTH[bound.context.wire_shape]
    scope = hashlib.sha256(
        b"\0".join(value.encode() for value in (spec.endpoint_id, spec.base_url, key))
    ).hexdigest()
    options: dict[str, Any] = {}
    if key_access is not None:
        options["api_key_access"] = key_access
    if host.supports_vision_projection:
        options["vision"] = bool(spec.supports_vision)
    if account is not None:
        options.update(access_account=account, generation_transport="websocket",
                       continuation_mode=bound.context.capabilities.get("continuation_mode", "auto"))
    if bind_affinity and bound.context.wire_shape != WireShape.GEMINI_INTERACTIONS:
        options["cache_affinity"] = {"kind": affinity.kind.value, "profile": affinity.profile}
    if anthropic_policy is not None:
        options["anthropic_cache_policy"] = anthropic_policy.wire()
        if heartbeat:
            options["anthropic_keepalive"] = True
        if host.supports_anthropic_scope_retirement:
            options["anthropic_cache_binding"] = anthropic_policy.generation
    if marker_policy is not None:
        options["cache_marker_policy"] = {"mode": marker_policy.mode, "gateway": marker_policy.gateway, "lookup_limit": marker_policy.lookup_limit}
        if marker_heartbeat:
            options["response_keepalive"] = True
    if compact_policy is not None:
        options["compact_cache_marker_policy"] = {"lookup_limit": compact_policy.lookup_limit,
            "profile": compact_policy.affinity.profile, "empty_scope": compact_scope}
    target = (spec.wire_shape, spec.endpoint_id, spec.model_id)
    # This metadata is supplied by the runtime compiler from the loaded
    # registry. Canonicalize its order and drop the implicit exact identity
    # so ordinary requests do not change their generation configuration.
    if not isinstance(bindings, (list, tuple)):
        raise _unsupported("replay binding policy")
    accepted: set[tuple[str, str, str]] = set()
    exact_bindings: list[tuple[str, str, str]] = []
    for binding in bindings:
        if (not isinstance(binding, (list, tuple)) or len(binding) != 3
                or not all(isinstance(value, str) and value.strip() for value in binding)):
            raise _unsupported("replay binding policy")
        identity = (binding[0], binding[1], binding[2])
        exact_bindings.append(identity)
        if identity[0] == spec.wire_shape and identity != target:
            accepted.add(identity)
    compatible = sorted(accepted)
    if compatible:
        options["replay_bindings"] = compatible
        aliases = spec.capabilities_blob.get("replay_endpoint_aliases", {})
        origin = host.route_identity(spec)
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
        from pal.llm.shapes.base import request_parameter_declared, request_parameter_supported
        context = bound.context
        options.update(
            native_origin=host.route_identity(spec),
            effort_updates=supports_effort_updates(context.wire_shape, spec.model_id, spec.base_url, spec.capabilities_blob),
            thinking_levels=spec.thinking_levels_blob,
            instructions=supports_response_instructions(context.wire_shape, context.capabilities),
            reasoning_context=request_parameter_supported(context, "reasoning.context"),
            send_store=request_parameter_supported(context, "store"),
            send_include=request_parameter_supported(context, "include"),
            send_temperature=(request_parameter_declared(context, "temperature") if host.supports_shape_policy
                              else request_parameter_supported(context, "temperature", thinking_level=ThinkingLevel.OFF)),
        )
        if host.supports_marker_evidence:
            from pal.llm.cache_capabilities import supports_suffix_instructions
            options["instructions_are_suffix"] = supports_suffix_instructions(context.wire_shape, spec.model_id, spec.base_url)
        if not host.supports_shape_policy:
            options["sampling_policy"] = _sampling_option(context.capabilities.get("sampling_policy"))
    else:
        if host.supports_root_instructions:
            options["instructions"] = _native_request_instructions(bound, True)
        if host.supports_shape_policy:
            from pal.llm.shapes.base import request_parameter_declared
            context = bound.context
            options["send_temperature"] = request_parameter_declared(context, "temperature")
            if context.wire_shape in {WireShape.ANTHROPIC_MESSAGES, WireShape.GEMINI_INTERACTIONS}:
                options["temperature_with_reasoning"] = context.capabilities.get("supports_temperature") is True
            if context.wire_shape == WireShape.GEMINI_INTERACTIONS:
                options["store"] = context.capabilities.get("continuation_mode") != "full"
    if host.supports_anthropic_scope and bound.context.wire_shape == WireShape.ANTHROPIC_MESSAGES:
        from pal.llm.cache_capabilities import supports_turn_scoped_instructions, supports_effort_updates
        options.update(
            turn_scoped_instructions=supports_turn_scoped_instructions(spec.wire_shape, spec.model_id, spec.base_url, spec.capabilities_blob),
            effort_updates=supports_effort_updates(spec.wire_shape, spec.model_id, spec.base_url, spec.capabilities_blob),
            thinking_levels=spec.thinking_levels_blob,
            native_origin=host.route_identity(spec),
        )
    if host.supports_shape_policy and spec.capabilities_blob.get("sampling_policy") is not None:
        options["sampling_policy"] = _sampling_option(spec.capabilities_blob["sampling_policy"])
    image = spec.native_model
    if image is not None and image.options:
        options["assembly_options"] = thaw_json(image.options)
    config = NativeEndpointConfig(spec.endpoint_id, spec.model_id, spec.base_url.rstrip("/") if account is not None else spec.base_url, spec.wire_shape,
                                  scope, () if account is not None or key_access is not None else ((header, prefix + key),), options=options,
                                  model_assembly=_native_model_assembly(bound) or "default_assembly",
                                  common_strategy=image.common_strategy if image is not None else "common_strategies")
    return (host.remember_endpoint_plan(config, bound.lineage_generation, key, tuple(exact_bindings), affinity_identity)
            if host.retains_mount_plan else config)


def commit_native_selection(host: NativeModelHost, binding: EndpointCodec, observed: str | None,
                             level: str, digest: str, generation: int) -> NativeSelectionTransaction:
    return host.commit_selection(_native_model_assembly(binding) or "default_assembly", binding.spec,
                                  observed, level, digest, generation)


def apply_native_user_selection(host: NativeModelHost, binding: EndpointCodec) -> str:
    # Cold image selection is data composition, not a provider access decision.
    return host.user_selected(_native_model_assembly(binding) or "default_assembly", binding.spec)


def resume_native_subscription(host: NativeModelHost, binding: LLMEndpoint) -> None:
    # Compatibility spelling for an explicit user selection; no dummy mount.
    apply_native_user_selection(host, binding)


def _measured_layout(endpoint: str, request: LLMRequestIR, bridge: NativeProjectionBridge | None, *,
                     publish_left: bool = True) -> tuple[NativeLeftToken | None, NativeInputLayout]:
    left, skip = bridge.measured_left(endpoint, request) if publish_left and bridge is not None and bridge.direct else (None, 0)
    recipe = request.native_history_projection
    right = request.messages.right if isinstance(request.messages, NativeProjectedMessages) else request.messages
    active = right.batch.handle if isinstance(right, NativeRightMessages) else None
    preamble = ""
    leading: tuple[object, ...] = ()
    if recipe is not None and left is None:
        # Unscoped requests have no model-lane L publication. Keep the same
        # logical order using the existing wire pins and the authored preamble.
        prefix: tuple[object, ...] = ()
        if recipe.frozen_preamble is not None and recipe.frozen_preamble.wire_handle is not None:
            prefix = (recipe.frozen_preamble.wire_handle,)
        elif recipe.preamble_count:
            preamble = json.dumps([semantic_message_to_payload(_sanitize_message(m, marker_evidence=bridge is not None and bridge.host.supports_marker_evidence))
                                   for m in request.messages[:recipe.preamble_count]],
                                  ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        leading = (bridge.host.stable_pins(recipe.batches, recipe=recipe, prefix=prefix, raw=False)
                   if bridge is not None else (*prefix, *(batch.handle for batch in recipe.batches)))
    return left, NativeInputLayout(skip, preamble, leading, active)


def _open_retained_count(host: NativeModelHost, binding: LLMEndpoint, request: LLMRequestIR,
                         plan: NativeBudgetPlan, bridge: NativeProjectionBridge | None, timeout_ms: int, poll: bool,
                         anthropic_policy: NativeAnthropicPolicy | None = None):
    left, layout = _measured_layout(binding.spec.endpoint_id, request, bridge)
    return host.open_retained_count(request, plan, _native_config(host, binding, request, auxiliary=True, anthropic_policy=anthropic_policy), timeout_ms=timeout_ms, poll=poll,
                                    left=left, skip=layout.skip, preamble=layout.preamble, leading=layout.leading, active=layout.active)


def describe_native_compact_pair(
    host: NativeModelHost, binding: EndpointCodec, attempt: int,
    source: tuple[LLMRequestIR, NativeGenerationInput],
    pending: tuple[LLMRequestIR, NativeGenerationInput] | None,
    *, control: LLMStreamControl, admission: Callable[[LLMEndpoint], ContextManager[None]],
    projection_bridge: NativeProjectionBridge,
) -> None:
    if not isinstance(binding, LLMEndpoint) or not projection_bridge.direct:
        raise _unsupported("native compact descriptions require admitted retained input")
    bound = binding
    def input(value: tuple[LLMRequestIR, NativeGenerationInput]) -> CompactDescriptionInput:
        request, seed = value
        if seed.source() is not request or seed.endpoint != bound.spec.endpoint_id:
            raise NativeBudgetError(BudgetCode.INVALID, "native compact description input changed")
        # The two descriptions coexist. Publishing a second L token on the
        # same scope would retire the first. Carry detached prefix pins from
        # the admitted measurements instead of changing the resident L.
        left, layout = _measured_layout(bound.spec.endpoint_id, request, projection_bridge, publish_left=False)
        config = _native_config(host, bound, request, auxiliary=True)
        return request, seed, config, left, layout
    control.raise_if_cancelled()
    with admission(bound):
        host.describe_compact_pair(attempt, input(source), input(pending) if pending is not None else None)
    control.raise_if_cancelled()


def advance_native_compact_program(
    host: NativeModelHost, binding: EndpointCodec, attempt: int,
    measured: tuple[LLMRequestIR, NativeGenerationInput] | None, *, start: bool, submit: bool, timeout_ms: int,
    control: LLMStreamControl, admission: Callable[[LLMEndpoint], ContextManager[None]],
    projection_bridge: NativeProjectionBridge, poll: bool,
) -> NativeCompactProgramResult:
    if not isinstance(binding, LLMEndpoint) or not projection_bridge.direct:
        raise _unsupported("native compact program requires admitted retained input")
    control.raise_if_cancelled()
    value = None
    with admission(binding):
        if measured is not None:
            request, seed = measured
            if seed.source() is not request or seed.endpoint != binding.spec.endpoint_id:
                raise NativeBudgetError(BudgetCode.INVALID, "native compact program input changed")
            left, layout = _measured_layout(binding.spec.endpoint_id, request, projection_bridge, publish_left=False)
            value = (request, seed, _native_config(host, binding, request, auxiliary=True), left, layout)
        return host.advance_compact_program(attempt, value, timeout_ms=timeout_ms, start=start, submit=submit, poll=poll)


def iterate_native_auxiliary(
    host: NativeModelHost, binding: EndpointCodec, request: LLMRequestIR, *,
    kind: NativeAuxKind, mode: NativeCountMode = NativeCountMode.GENERATION,
    target: int = 0, timeout_seconds: float = 180.0, control: LLMStreamControl | None,
    admission: Callable[[LLMEndpoint], ContextManager[None]], poll: bool,
    projection_bridge: NativeProjectionBridge | None, budget_plan: NativeBudgetPlan | None = None,
    measured_input: NativeGenerationInput | None = None, compact_count: CompactCountQuery | None = None, owned_compact: OwnedCompactQuery | None = None,
    owned_successor: OwnedSuccessorQuery | None = None,
    on_compact_prepared: Callable[[int | None], None] | None = None,
    anthropic_policy: NativeAnthropicPolicy | None = None,
    opening: Callable[[], NativeStreamReceipt] | None = None,
) -> Generator[NativePull, None, NativeCounted | NativeSourceTier | NativeCompactCount | NativeCompactionProposal | NativeCompactionEvidence | NativeCompactDescription]:
    if not isinstance(binding, LLMEndpoint) or binding.adapter is None:
        raise _unsupported("unbound native auxiliary endpoint")
    spec = binding.spec
    strict = isinstance(binding.codec, NativeCodecFence)
    policy = native_binding_policy(host, binding, request.metadata) if strict else None
    if (spec.transport != "http" or spec.auth_kind != "api_key_ref" or
            (not strict and not _supports_native_policy(binding, shape_policy=host.supports_shape_policy))):
        raise _unsupported("native auxiliary endpoint-specific policy")
    counter = policy.route.counter if policy is not None else binding.adapter.input_counter
    compact = policy.route.compact if policy is not None else binding.adapter.compaction_strategy
    if (kind is NativeAuxKind.COUNT and counter is None
            or kind in (NativeAuxKind.COMPACT, NativeAuxKind.DESCRIBE_COMPACT) and compact != "openai_responses"):
        raise _unsupported("native auxiliary operation")
    if request.request_instructions and not (bool(policy.wire_options.get("instructions")) if policy is not None else
                                             _native_request_instructions(binding,host.supports_root_instructions)):
        raise _unsupported("native auxiliary request instructions")
    if kind is NativeAuxKind.COMPACT:
        from pal.llm.cache_policy import native_response_marker_policy, resolve_mode, request_cache_context
        from pal.llm.cache_policy import binding_marker
        context = request_cache_context(binding.context, request.metadata) if policy is None else None
        if (policy.mode if policy is not None else resolve_mode(context)) == "explicit":
            markers = binding_marker(policy,binding.context.wire_shape) if policy is not None else native_response_marker_policy(context)
            if not (host.supports_compact_cache_markers and markers is not None and not markers.gateway):
                raise _unsupported("native compact explicit cache controls")
    if (compact_count is not None or owned_compact is not None) and measured_input is None:
        raise NativeBudgetError(BudgetCode.INVALID, "compact count requires retained input")
    if control is not None:
        control.raise_if_cancelled()
    with admission(binding):
        if opening is not None:
            receipt = opening()
        elif owned_successor is not None:
            if (kind is not NativeAuxKind.COUNT or mode is not NativeCountMode.GENERATION or target
                    or measured_input is not None or budget_plan is not None or compact_count is not None or owned_compact is not None):
                raise NativeBudgetError(BudgetCode.INVALID, "invalid owned successor opening")
            attempt, context = owned_successor
            receipt = host.open_owned_successor(attempt, context, _native_config(host, binding, request, auxiliary=True, anthropic_policy=anthropic_policy),
                timeout_ms=int(timeout_seconds * 1000), poll=poll)
        elif measured_input is not None:
            if (budget_plan is not None or measured_input.source() is not request or measured_input.endpoint != spec.endpoint_id
                    or projection_bridge is None or not projection_bridge.direct):
                raise NativeModelError(NativeFailure(FailureKind.INVALID_REQUEST, SubmissionExtent.NOT_SUBMITTED,
                                                     "retained auxiliary request binding changed"))
            left, layout = _measured_layout(spec.endpoint_id, request, projection_bridge)
            receipt = host.prepare_auxiliary(spec.endpoint_id, request, kind=kind, mode=mode, target=target,
                timeout_ms=int(timeout_seconds * 1000), config=_native_config(host, binding, request, auxiliary=True, anthropic_policy=anthropic_policy), poll=poll, left=left,
                measured_input=measured_input, layout=layout, compact_count=compact_count, owned_compact=owned_compact)
        elif budget_plan is not None and budget_plan.source is not None:
            if (kind is not NativeAuxKind.COUNT or mode is not NativeCountMode.GENERATION or target
                    or budget_plan.source() is not request):
                raise NativeBudgetError(BudgetCode.INVALID, "invalid retained generation count")
            receipt = _open_retained_count(host, binding, request, budget_plan, projection_bridge,
                                           int(timeout_seconds * 1000), poll, anthropic_policy)
        else:
            native_request = replace(request, metadata={})
            left = None
            if projection_bridge is not None:
                native_request, left = projection_bridge.prepare(spec.endpoint_id, native_request)
            else:
                native_request = replace(native_request, messages=_sanitize_right(native_request.messages)
                    if isinstance(native_request.messages, NativeRightMessages) else tuple(_sanitize_message(m) for m in native_request.messages),
                                         native_history_projection=None)
            receipt = host.prepare_auxiliary(spec.endpoint_id, native_request, kind=kind, mode=mode, target=target,
                timeout_ms=int(timeout_seconds * 1000), config=_native_config(host, binding, request, auxiliary=True, anthropic_policy=anthropic_policy), poll=poll, left=left, budget_plan=budget_plan)
    if isinstance(receipt, (NativeCounted, NativeSourceTier, NativeCompactCount, NativeCompactionEvidence, NativeCompactDescription)):
        if control is not None:
            control.raise_if_cancelled()
        return receipt
    return (yield from drain_native_auxiliary(host, receipt, kind=kind, mode=mode, poll=poll, control=control,
        compact_result=compact_count is not None or owned_successor is not None, on_compact_prepared=on_compact_prepared))


def drain_native_auxiliary(
    host: NativeModelHost, receipt: NativeStreamReceipt, *, kind: NativeAuxKind,
    mode: NativeCountMode = NativeCountMode.GENERATION, poll: bool, control: LLMStreamControl | None,
    compact_result: bool = False, on_compact_prepared: Callable[[int | None], None] | None = None,
) -> Generator[NativePull, None, NativeCounted | NativeSourceTier | NativeCompactCount | NativeCompactionProposal]:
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
        if kind is NativeAuxKind.COMPACT and on_compact_prepared is not None:
            on_compact_prepared(receipt.compact_marker_count)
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
            elif isinstance(value, NativeCompactCount) and compact_result:
                return value
            elif isinstance(value, NativeSourceTier) and kind is NativeAuxKind.COUNT and mode is NativeCountMode.COMPACT_SOURCE_PRICE:
                return value
            elif isinstance(value, NativeCounted) and kind is NativeAuxKind.COUNT and mode is not NativeCountMode.COMPACT_SOURCE_PRICE and not compact_result:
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


def join_native_recovery_count(
    host: NativeModelHost, receipt: NativeStreamReceipt, *, poll: bool, control: LLMStreamControl | None,
) -> Generator[NativePull, None, None]:
    """Drain and physically join one owner-admitted count.

    The native binding, not the application, records/counts failures and
    decides whether a conservative probe result may authorize generation.
    """
    try:
        resource = _Stream(host, receipt.stream_id, receipt.poll_fd)
        owner = FdLease(resource_kind="llm.native.recovery_count", _resource=resource,
                        closer_sync=lambda x: x.close(), hard_closer_sync=lambda x: x.close())
        capability = owner.acquire(operation_id="llm.recovery_count", interrupt=lambda x, reason: x.cancel())
    except BaseException:
        if receipt.poll_fd is not None:
            host.close_poll(receipt.stream_id)
        host.close_stream(receipt.stream_id)
        raise
    bound = False
    try:
        if control is not None:
            control.bind(capability)
            bound = True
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
                continue
            if isinstance(value, (NativeCounted, NativeFailure, NativeCancelled)):
                return
            raise LLMProviderStartedError("invalid native recovery count observation")
    finally:
        try:
            primary = sys.exc_info()[1]
            outcome = capability.release_sync(reuse=False)
            if outcome is not None and not outcome.is_detached:
                if primary is None:
                    raise LLMProviderStartedError("native recovery count close unconfirmed")
                primary.add_note("native recovery count close unconfirmed")
        finally:
            if bound and control is not None:
                control.unbind(capability)


def iterate_native_model(
    host: NativeModelHost, binding: EndpointCodec, request: LLMRequestIR, encoded: EncodedRequest | None,
    *, stream: bool, timeout_seconds: float, response_id: str, chain: bool,
    control: LLMStreamControl | None, on_head: Callable[[int, int], None],
    on_prepared: Callable[[NativePreparedEvidence], None],
    admission: Callable[[LLMEndpoint], ContextManager[None]], poll: bool = False,
    projection_bridge: NativeProjectionBridge | None = None, generation_input: NativeGenerationInput | None = None,
    presentation: bool = False,
    on_evidence: Callable[[NativeProviderEvidence], None] | None = None,
    on_parent_head: Callable[[int, int, bool], None] | None = None,
    on_socket_send: Callable[[int, bool], None] | None = None,
    on_socket_frame: Callable[[], None] | None = None,
    retained_prefix: NativeRetainedPrefix | None = None,
    anthropic_policy: NativeAnthropicPolicy | None = None,
    on_settlement: Callable[[NativeGenerationSettlement], None] | None = None,
    keepalive_requested: bool = False,
    compact_token: NativeKeepaliveToken | None = None,
    on_failure_frames: Callable[[NativeDiagnosticFrames | None], None] | None = None,
    retry_limit: int = 1, retry_entropy: int = 0,
    on_retry_opened: Callable[[str, NativePreparedEvidence], None] | None = None,
    retain_recovery_binding: bool = False, recovery_permit: object | None = None,
) -> Iterator[NativeUpdate]:
    if retry_limit > 1 and (on_retry_opened is None or not poll or encoded is not None or compact_token is not None):
        raise LLMTransportError("native logical retry requires a prepared semantic observer")
    if (keepalive_requested or compact_token is not None) and not (
            (anthropic_policy is not None and anthropic_keepalive_supported(host,binding)) or
            (anthropic_policy is None and marker_keepalive_supported(host,binding))):
        raise _unsupported("native keepalive authority")
    if compact_token is not None and not keepalive_requested:
        raise _unsupported("native compact claim requires capture")
    if (anthropic_policy is not None or keepalive_requested) and (on_settlement is None or encoded is not None or not host.supports_anthropic_acceptance):
        raise _unsupported("native Anthropic acceptance authority")
    if presentation and (not poll or not host.presents_native_updates):
        raise LLMTransportError("native presentation requires its admitted poll projection")
    if retained_prefix is not None and (encoded is not None or generation_input is not None or projection_bridge is not None or chain):
        raise _unsupported("conflicting retained generation prefix")
    recovery = recovery_permit is not None
    if recovery:
        if not isinstance(binding, LLMEndpoint) or not host.owns_recovery_requests or encoded is not None or retained_prefix is not None:
            raise _unsupported("native retained recovery binding")
        bound, native_request, proof = binding, request, None
    else:
        policy=(native_binding_policy(host,binding,request.metadata)
                if isinstance(binding.codec,NativeCodecFence) else None)
        bound, native_request, proof = _admit(binding, request, encoded, stream=stream, chain=chain,
                                               split=projection_bridge is not None or retained_prefix is not None, retained=generation_input is not None,
                                               root_instructions=host.supports_root_instructions, shape_policy=host.supports_shape_policy,
                                               anthropic_scope=host.supports_anthropic_scope,
                                               subscription_access=native_subscription_available(host),native_binding=policy)
    if control is not None:
        control.raise_if_cancelled()
    spec = bound.spec
    if generation_input is not None and (generation_input.source() is not request or generation_input.endpoint != spec.endpoint_id
            or encoded is not None or projection_bridge is None or not projection_bridge.direct):
        raise NativeModelError(NativeFailure(FailureKind.INVALID_REQUEST, SubmissionExtent.NOT_SUBMITTED,
                                             "retained generation request binding changed"))
    with admission(bound):
        left = None
        layout = NativeInputLayout()
        if recovery:
            source = NativeProjectionSource.RETAINED_RECOVERY
            right_count = 0  # replaced by the exact native opened receipt
        elif retained_prefix is not None:
            native_request, source = retained_prefix.prepare(spec.endpoint_id, native_request, marker_evidence=host.supports_marker_evidence)
            left = retained_prefix.token
            right_count = len(native_request.messages)
        else:
            if generation_input is not None and projection_bridge is not None:
                left, layout = _measured_layout(spec.endpoint_id, request, projection_bridge)
                right_count = len(request.messages) - (left.count if left is not None else 0)
            else:
                if projection_bridge is not None:
                    native_request, left = projection_bridge.prepare(spec.endpoint_id, native_request)
                right_count = len(native_request.messages)
            source = projection_bridge.source_kind(left) if projection_bridge is not None else NativeProjectionSource.CONTIGUOUS
        context = NativeGenerationContext.from_request(request) if spec.supports_response_continuation else None
        if context == NativeGenerationContext():
            context = None
        anchor_context = (bool(request.metadata.get("transient_history")),
                          {key: value for key, value in request.metadata.items() if key != "failure_context"},
                          anthropic_policy is not None or keepalive_requested) if (
                              isinstance(bound.codec, NativeCodecFence) and on_settlement is not None) else None
        scope = NativeGenerationCacheScope(str(request.metadata.get("turn_id") or request.metadata.get("artifact_turn_id") or ""),
            str(request.metadata.get("turn_id", "")), keepalive_requested, compact_token, anchor_context) if (
                anthropic_policy is not None or keepalive_requested or anchor_context is not None) else None
        try:
            if recovery_permit is not None:
                if not host.owns_recovery_requests or proof is not None or compact_token is not None:
                    raise _unsupported("native retained recovery request authority")
                receipt = host.generate_recovery(recovery_permit, response_id, stream=stream,
                    timeout_ms=int(timeout_seconds * 1000), poll=poll, cache_scope=scope, context=context)
            else:
                receipt = host.generate(spec.endpoint_id, native_request, response_id, stream=stream, timeout_ms=int(timeout_seconds * 1000),
                                        expected_wire=proof, config=_native_config(host, bound, request, anthropic_policy=anthropic_policy), poll=poll, left=left,
                                        generation_input=generation_input, layout=layout, context=context,
                                        retry_limit=retry_limit, retry_entropy=retry_entropy,
                                        retain_recovery_binding=retain_recovery_binding, cache_scope=scope)
        except NativeModelError as exc:
            if exc.failure.access is not None:
                raise _failure(exc.failure) from exc
            raise
    try:
        current_generation = True
        left_count = left.count if left is not None else 0
        if recovery:
            projection = receipt.recovery_projection
            if projection is None:
                raise LLMTransportError("native recovery projection receipt unavailable")
            left, left_count, right_count, current_generation = projection.left, projection.left_count, projection.right_count, projection.active_generation
        if not receipt.retry_pending:
            on_prepared(NativePreparedEvidence(receipt.wire_bytes, left_count,
                                               right_count, source, receipt.markers, left, receipt.wire_description, receipt.anthropic, current_generation))
        elif retry_limit <= 1:
            raise LLMTransportError("unexpected logical retry admission")
        resource = _Stream(host, receipt.stream_id, receipt.poll_fd, response_id if presentation else None)
        owner = FdLease(resource_kind="llm.native.model", _resource=resource,
                        closer_sync=lambda x: x.close(), hard_closer_sync=lambda x: x.close())
        capability = owner.acquire(operation_id="llm.model", interrupt=lambda x, reason: x.cancel())
    except BaseException:
        if receipt.poll_fd is not None:
            host.close_poll(receipt.stream_id)
        host.close_stream(receipt.stream_id)
        raise
    is_bound = False
    handed_off = False
    parts: list[ContentPartIR] = []
    committed: dict[str, LLMResponseItemKind] = {}
    calls: dict[str, ToolCallIR] = {}
    accepted = False
    delta_sequence = 0
    origin_response_id = response_id
    attempt_index = 0
    awaiting_retry = False
    prepared_bytes = receipt.wire_bytes
    def preview(receipt: NativePreviewReceipt | None) -> LLMResponseIR:
        view = NativePreviewParts(receipt, read_native_preview) if receipt is not None else tuple(parts)
        metadata: Mapping[str, Any]
        if receipt is not None and receipt.committed_count is not None:
            metadata = NativePreviewMetadata(receipt, read_native_preview_commits)
            has_calls = receipt.has_tool_calls
        else:
            metadata = {"committed_items": [
                {"item_id": item_id, "item_kind": kind.value}
                for item_id, kind in committed.items()
            ]}
            has_calls = bool(calls)
        return LLMResponseIR(LLMMessageIR(
            MessageRole.ASSISTANT, view, message_id=response_id,
            state=MessageState.IN_PROGRESS, metadata=metadata,
        ), LLMFinishReason.TOOL_CALLS if has_calls else LLMFinishReason.STOP)

    def preview_update(kind: LLMResponseDeltaKind, value: NativeText | NativeReasoning | NativeTool | NativeItem,
                       **fields: Any) -> LLMResponseUpdate:
        nonlocal delta_sequence
        delta_sequence += 1
        if value.preview is not None and value.preview.sequence != delta_sequence:
            raise LLMProviderStartedError("native preview sequence changed")
        response = preview(value.preview)
        delta = NativeAssistantDelta(value.pin, delta_sequence, response.message) if value.pin is not None else None
        return LLMResponseUpdate(response, kind, native_delta=delta, **fields)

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
            if isinstance(value, NativeAttemptRejected):
                expected_id = origin_response_id if value.index == 0 else f"{origin_response_id}-retry-{value.index}"
                expected_index = attempt_index + (1 if awaiting_retry else 0)
                if (retry_limit <= 1 or value.index != expected_index or value.index >= retry_limit
                        or value.response_id != expected_id or accepted or delta_sequence
                        or value.delay_ms == 0 and not awaiting_retry):
                    raise LLMProviderStartedError("invalid logical retry rejection receipt")
                attempt_index = value.index
                response_id = value.response_id
                awaiting_retry = True
                yield value
                if not value.delay_ms:
                    raise _failure(value.failure)
                continue
            if isinstance(value, NativeAttemptOpened):
                expected_index = attempt_index + 1
                if (retry_limit <= 1 or not awaiting_retry or value.index != expected_index or value.index >= retry_limit
                        or value.response_id != f"{origin_response_id}-retry-{value.index}" or accepted or delta_sequence
                        or on_retry_opened is None):
                    raise LLMProviderStartedError("invalid logical retry opening receipt")
                if (value.anthropic is not None and host.supports_anthropic_ledger_observation
                        and value.anthropic.observation is None):
                    raise LLMTransportError("native retry Anthropic ledger observation missing")
                attempt_index = value.index
                response_id = value.response_id
                awaiting_retry = False
                prepared_bytes = value.wire_bytes
                if presentation:
                    capability.call_sync(lambda current: current.rebind_presentation(response_id))
                on_retry_opened(response_id, NativePreparedEvidence(value.wire_bytes, left.count if left is not None else 0,
                                    right_count, source, value.markers, left, value.wire_description, value.anthropic))
                continue
            if isinstance(value, NativeActivity):
                if value.evidence is not None and on_evidence is not None:
                    on_evidence(value.evidence)
                if value.http_status is not None:
                    accepted = 200 <= value.http_status < 300
                    if control is not None and accepted:
                        control.mark_provider_started()
                    wire_bytes = value.wire_bytes if value.wire_bytes is not None else prepared_bytes
                    if value.wire_bytes is not None and on_parent_head is not None:
                        on_parent_head(value.http_status, wire_bytes, value.previous_parent)
                    else:
                        on_head(value.http_status, wire_bytes)
                elif value.wire_bytes is not None:
                    # A physically joined WebSocket send is submission
                    # evidence, not a fictitious HTTP response status.
                    accepted = True
                    if control is not None:
                        control.mark_provider_started()
                    if on_socket_send is not None:
                        on_socket_send(value.wire_bytes, value.previous_parent)
                elif value.first_socket_frame:
                    if on_socket_frame is not None:
                        on_socket_frame()
                    if control is not None:
                        control.touch_network()
                elif control is not None and accepted:
                    control.touch_network()
            elif isinstance(value, NativePresentationUpdate):
                if not presentation or value.response_id != response_id or value.preview.sequence != delta_sequence + 1:
                    raise LLMProviderStartedError("native presentation sequence changed")
                delta_sequence += 1
                yield value
            elif isinstance(value, NativeText):
                if presentation:
                    raise LLMProviderStartedError("native presentation projection changed")
                if value.preview is None:
                    if parts and isinstance(parts[-1], TextPartIR):
                        parts[-1] = TextPartIR(parts[-1].text + value.text)
                    else:
                        parts.append(TextPartIR(value.text))
                yield preview_update(LLMResponseDeltaKind.TEXT, value, text_delta=value.text)
            elif isinstance(value, NativeReasoning):
                if presentation:
                    raise LLMProviderStartedError("native presentation projection changed")
                if value.preview is None:
                    if parts and isinstance(parts[-1], ReasoningPartIR) and parts[-1].redacted == value.redacted:
                        parts[-1] = ReasoningPartIR(parts[-1].text + value.text, value.redacted)
                    else:
                        parts.append(ReasoningPartIR(value.text, value.redacted))
                yield preview_update(LLMResponseDeltaKind.REASONING, value, text_delta=value.text)
            elif isinstance(value, NativeTool):
                if presentation:
                    raise LLMProviderStartedError("native presentation projection changed")
                if value.preview is None or value.preview.committed_count is None:
                    previous = calls.get(value.call.call_id)
                    if previous is not None:
                        if previous != value.call:
                            raise LLMProviderStartedError("native tool call changed after observation")
                        continue
                    calls[value.call.call_id] = value.call
                if value.preview is None:
                    parts.append(value.call)
                yield preview_update(LLMResponseDeltaKind.TOOL_CALL, value, tool_call=value.call)
            elif isinstance(value, NativeItem):
                if presentation:
                    raise LLMProviderStartedError("native presentation projection changed")
                kind = _ITEM_KINDS[value.kind]
                if value.preview is not None and value.preview.committed_count is not None:
                    call = value.linked_call
                else:
                    previous_kind = committed.get(value.item_id)
                    if previous_kind is not None:
                        if previous_kind != kind:
                            raise LLMProviderStartedError("native item changed kind")
                        continue
                    call = calls.get(value.tool_call_id) if value.tool_call_id else None
                    committed[value.item_id] = kind
                if kind == LLMResponseItemKind.TOOL_CALL and call is None:
                    raise LLMProviderStartedError("native tool item missing typed call")
                yield preview_update(LLMResponseDeltaKind.ITEM_COMMITTED, value,
                                     item_id=value.item_id, item_kind=kind, tool_call=call)
            elif isinstance(value, NativeComplete):
                if value.evidence is not None and on_evidence is not None:
                    on_evidence(value.evidence)
                if value.response.finish_reason is LLMFinishReason.ERROR and on_failure_frames is not None:
                    on_failure_frames(value.diagnostic_frames)
                if on_settlement is not None and value.response.finish_reason is not LLMFinishReason.ERROR:
                    assert on_settlement is not None
                    on_settlement(NativeGenerationSettlement(capability))
                    handed_off = True
                yield LLMResponseUpdate(value.response, LLMResponseDeltaKind.STATE)
                return
            elif isinstance(value, NativeCancelled):
                raise LLMStreamCancelledError("native model cancelled")
            elif isinstance(value, NativeFailure):
                if value.evidence is not None and on_evidence is not None:
                    on_evidence(value.evidence)
                if on_failure_frames is not None:
                    on_failure_frames(value.diagnostic_frames)
                raise _failure(value)
            else:
                raise LLMProviderStartedError("invalid native model observation")
    finally:
        try:
            if not handed_off:
                outcome = capability.release_sync(reuse=False)
                if outcome is not None and not outcome.is_detached:
                    raise LLMProviderStartedError("native model stream close unconfirmed")
        finally:
            if is_bound and control is not None:
                control.unbind(capability)
