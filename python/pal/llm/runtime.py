from __future__ import annotations

from pal.foundation.diagnostics import diagnostic_text, diagnostic_reason, exception_report, exception_reason

import asyncio
import hashlib
import json
import logging
import random
import sqlite3
import time
import sys
from collections.abc import AsyncGenerator, Callable, Generator, Iterator, Mapping
from contextlib import aclosing, suppress
from contextvars import ContextVar
from dataclasses import dataclass, field, replace
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Literal, TypeVar, overload

from pal.llm.contracts import (
    LLMGenerationResult,
    LLMPreflightAdvice,
    LLMMetadata,
    LLMTurnSettings,
    LLMCompactionPlan,
    LLMPreflightRequest,
    LLMService,
    LLMProjectionPort,
)
from pal.llm.credentials import LLMCredentialUnavailableError
from pal.llm.endpoint_factory import build_default_endpoint_invoker
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.native_model_invocation import _failure as native_failure_exception, NativeDelay, NativePull, NativeProgramItem, materialize_presentation, join_native_recovery_count, drain_native_auxiliary, native_binding_policy, native_history_admission, NativeRouteReason
from pal.llm.native_model_service import GenerationCallAction, GenerationCallCode, NativeSwitchAdviceError, SwitchAssessmentStage, NativeSelectionTransaction, NativeSelectionCode, NativeCatalogReceipt, NativeCatalogCode, CatalogEndpointFacts, CatalogueCandidateRow, NativeHistoryAdmission, CatalogPolicyRequest, NativeReplayGuard, NativeEndpointPresentation
from pal.llm.native_settings import NativeRuntimeSettingsRepository, NativeSettingsError, SettingsCode, SettingsExtent, EffortBatchPort, EffortDeclaration, SelectionReceipt
from pal.llm.native_endpoint_catalog import NativeLLMEndpointRepository
from pal.llm.native_replay_catalogue import NativeReplayCatalogueView, same_frozen_config_json
from pal.llm.native_model_service import RecoveryAction, NativeRecoveryBudgetReceipt, NativeRecoveryProposal, NativeRecoveryFinished, NativeGenerationSettled, NativeStreamReceipt, NativeAttemptRejected, NativeBoundaryValue, ReplayGuard, without_replay_payload, CompactAction, CompactStep, NativeCompactAdmission, NativeCompactAdmissionError, NativeCompactPreparation, NativeCompactSuccessorContext, NativeCompactNeedPending, NativeCompactSubmitReady, NativeCompactFinished, CompactControl, CompactCountStage, OwnedCompactOp, NativeCompactCount, RequestPolicyCode, RequestPolicyValue, RequestPolicyDecision, RetainedPolicyDecision, BudgetCode, BudgetCountAction, NativeBudgetLimits, NativeCatalogueBudgetLimits, BudgetLimits, NativeBudgetReceipt, NativeBudgetCounted, NativeBudgetPlan, FailureKind, LeftCode, NativeAuxKind, NativeBudgetError, NativeCompactionEvidence, NativeCompactDescription, NativeCompactionProposal, NativeCounted, NativeSourceTier, NativeCountMode, NativeLeftError, NativeModelError, NativeModelHost, NativeRoutePolicy, NativeModelMountError, NativePollError, SubmissionExtent
from pal.llm.invocation_contracts import CacheTurnInvokerPort, KeepaliveInvokerPort, LLMEndpointInvokerPort, ManagedEndpointInvokerPort, SemanticRequestInvokerPort, SemanticCompactInvokerPort, SemanticRetryInvokerPort, SemanticGenerationInvokerPort
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.request_contracts import NativeGenerationInput, NativeUsagePrefix, LLMPreparedPlan, PreparedLLMRequest, LLMProgressEvent, NativeSwitchPrompt
from pal.llm.ir import (
    GenerationPolicyIR,
    ImagePartIR,
    LLMFinishReason,
    LLMMessageIR,
    LLMRequestIR,
    LLMResponseIR,
    LLMResponseDeltaKind,
    LLMResponseUpdate,
    NativePresentationUpdate,
    MessageRole,
    MessageState,
    NativeRightMessages,
    NativeProjectedMessages,
    NativeTerminalParts,
    NativePreviewParts,
    NativeReplayPayload,
    NativeCompactBatch,
    NativeCompactOutput,
    NativeCompactMarker,
    NativeSealedCompactMarker,
    NativeCompactPrefix,
    NativeCompactPayload,
    TextPartIR,
    ThinkingLevel,
    WireShape,
    request_has_image_input,
)
from pal.llm.prompt_cache import CacheProfileError
from pal.llm.replay_compatibility import REPLAY_BINDINGS_KEY, accepts_replay, compatible_replay_bindings
from pal.llm.projection_contracts import (
    EndpointBinding,
    LogicalSessionId,
    ProjectionSendReceipt,
)
from pal.llm.projection_session import EndpointProjectionSession
from pal.llm.model_hooks import ModelHook, ModelHookRegistry
from pal.llm.context_budget import (
    OUTPUT_LIMIT, UsageBoundary, message_fingerprint,
    physical_window, provider_input_maximum, standard_input_limit,
)
from pal.llm.model_adapter import BoundModelAdapter, ModelAdapter, bind_model_adapter
from pal.llm.endpoint_components import compile_endpoint_codec
from pal.llm.invocation_contracts import ModelAdapterInvokerPort
from pal.llm.ir import ReplayEnvelope
from pal.llm.compaction import (NATIVE_WINDOW_KEY, is_native_window, native_origin, request_has_native_window,
                                validate_native_window, PremiumCompactionError)
from pal.llm.models import LLMEndpointModel
from pal.llm.output_recovery import (
    continuation_request,
    has_committed_tool_calls,
    endpoint_output_upper_limit,
    merge_responses,
    recovery_settings,
    recovery_policy_input,
    recovery_intent,
    recovery_rules,
    safe_truncated_response,
    stream_recovery_updates,
    with_recovery_stage,
)
from pal.llm.repository import LLMEndpointRepository
from pal.llm.settings_contracts import ModelSelectionSettingsPort
from pal.llm.response_hooks import (
    ProviderResponseHookError,
    ProviderResponseHookRegistry,
)
from pal.llm.usage import LLMUsageLedger
from pal.llm.native_usage import NativeUsageLedger
from pal.llm.chatgpt import QUOTA_CODE, exception_error, is_chatgpt
from pal.llm.shapes.base import ShapeDecodeError
from pal.llm.transport import (
    RequestSubmission,
    LLMEndpointSpecStaleError,
    LLMProviderStartedError,
    LLMStreamControl,
    LLMStreamCancelledError,
    LLMTransportError,
)
from pal.shared import LLMPreflightStatus
from pal.shared.json_values import thaw_json
from pal.shared.tool_protocol import ToolCallIR


_DEFAULT_TIMEOUT_SECONDS = 600.0
_CALL_EVENT_SINK: ContextVar[Callable[[dict[str, Any]], None] | None] = ContextVar(
    "llm_call_event_sink", default=None,
)


class LLMEndpointInvocationError(RuntimeError):
    pass


class LLMEndpointResponseError(LLMEndpointInvocationError):
    def __init__(self, message: str, *, public_reason: str = "") -> None:
        super().__init__(message)
        self.public_reason = public_reason


class LLMRequestPreparationError(LLMEndpointInvocationError):
    pass


# Native IR enum order. Zero is the absent value on the Portal contract.
_POLICY_LEVELS = (None, *ThinkingLevel)
_POLICY_CONTEXTS = (None, "auto", "current_turn", "all_turns")


def _compact_step(step: CompactStep, *expected: CompactAction) -> tuple[CompactAction, int]:
    action, target, detail = step
    if action == CompactAction.REFUSED:
        raise LLMRequestPreparationError(detail)
    if action not in expected:
        raise LLMRequestPreparationError("Native compact admission returned an unexpected action")
    return CompactAction(action), target


# Advice caches are independent from generation usage boundaries and each
# other. An empty budget scope intentionally never retains stable facts.
_SWITCH_HISTORY_SCOPE = "pal:control:model-switch:history"


@dataclass(frozen=True)
class ModelSwitchAdvice:
    compact_required: bool
    target_input_budget: int = 0
    reserved_output_tokens: int = 0


@dataclass
class EndpointResolver:
    repository: LLMEndpointRepository | NativeLLMEndpointRepository | None = None
    endpoints: tuple[LLMEndpointModel | LLMEndpointSpec, ...] = ()

    def __post_init__(self) -> None:
        if self.endpoints:
            self.endpoints = tuple(self.endpoints)
            self._validate()
        else:
            self.refresh()

    def candidate(self) -> tuple[LLMEndpointModel | LLMEndpointSpec, ...]:
        candidate = tuple(self.repository.list_enabled()) if self.repository is not None else self.endpoints
        for endpoint in candidate:
            LLMEndpointSpec.from_value(endpoint)
        return candidate

    def publish(self, candidate: tuple[LLMEndpointModel | LLMEndpointSpec, ...]) -> None:
        self.endpoints = candidate

    def refresh(self) -> tuple[LLMEndpointModel | LLMEndpointSpec, ...]:
        # Prepare the entire new inventory before publishing it.
        self.publish(self.candidate())
        return self.endpoints

    def lookup(self, identity: str, *, requires_vision: bool = False) -> LLMEndpointModel | LLMEndpointSpec | None:
        endpoint = next((item for item in self.endpoints if item.endpoint_id == identity), None)
        return endpoint if endpoint is not None and (not requires_vision or bool(endpoint.supports_vision)) else None

    def output_limit(self, identity: str) -> int | None:
        endpoint = self.lookup(identity)
        if endpoint is None:
            return None
        if endpoint.max_output_tokens is not None:
            return int(endpoint.max_output_tokens)
        return int(endpoint.context_window) if endpoint.context_window is not None else None

    def output_budget(self, identity: str, requested: int | None, fallback: int | None) -> int:
        limit = self.output_limit(identity)
        if requested is not None:
            if requested < 1:
                raise ValueError("Requested output budget must be positive")
            return min(requested, limit or OUTPUT_LIMIT, OUTPUT_LIMIT)
        if limit is not None:
            return min(limit, OUTPUT_LIMIT)
        if fallback is None:
            raise AttributeError("runtime configuration has no fallback_max_output_tokens")
        return min(fallback, OUTPUT_LIMIT)

    def _validate(self) -> None:
        for endpoint in self.endpoints:
            LLMEndpointSpec.from_value(endpoint)

    def enabled(
        self,
        *,
        preferred_endpoint_id: str | None = None,
        include_remaining: bool = True,
    ) -> list[LLMEndpointModel | LLMEndpointSpec]:
        items = list(self.endpoints)
        ordered: list[LLMEndpointModel | LLMEndpointSpec] = []
        seen: set[str] = set()
        for endpoint_id in (preferred_endpoint_id,):
            normalized = str(endpoint_id or "").strip()
            if not normalized or normalized in seen:
                continue
            match = self.lookup(normalized)
            if match is not None:
                ordered.append(match)
                seen.add(normalized)
        if include_remaining:
            ordered.extend(item for item in items if item.endpoint_id not in seen)
        return ordered

    def primary(
        self,
        *,
        preferred_endpoint_id: str | None = None,
    ) -> LLMEndpointModel | LLMEndpointSpec | None:
        return self.lookup(preferred_endpoint_id) if preferred_endpoint_id is not None else None


@dataclass(frozen=True, slots=True)
class LLMModelCatalogueSnapshot:
    selected: str | None
    effective: str | None
    endpoints: tuple[LLMEndpointModel | LLMEndpointSpec | NativeEndpointPresentation, ...]

    def endpoint(self, identity: str | None) -> LLMEndpointModel | LLMEndpointSpec | NativeEndpointPresentation | None:
        return next((item for item in self.endpoints if item.endpoint_id == identity), None)


_CALL_FACTS: ContextVar[dict[str, Any] | None] = ContextVar("llm_call_facts", default=None)

@dataclass(frozen=True, slots=True)
class _NativeBoundaryConfiguration:
    spec: LLMEndpointSpec
    adapter_identity: str
    replay_bindings: tuple[tuple[str, str, str], ...]
    digest: str




@dataclass
class LLMRuntime:
    endpoint_resolver: EndpointResolver
    settings_repository: ModelSelectionSettingsPort
    role_effort_store: EffortBatchPort | None = field(default=None, kw_only=True, repr=False)
    route_identity: Callable[[object], str] = field(default=native_origin, kw_only=True, repr=False)
    endpoint_invoker: LLMEndpointInvokerPort | None = None
    config: Any = None
    safety_margin_tokens: int = 16_384
    endpoint_retry_attempts: int = 3
    last_request: LLMRequestIR | None = None
    last_endpoint_id: str | None = None
    last_model_id: str | None = None
    # F2: the send receipt of the most recent generation that was offered a
    # projection (None when none was offered); cleared per generation.
    last_projection_receipt: Any = None
    think_level: str = ""
    active_endpoint_id: str | None = None
    _selection_loaded: bool = field(default=False, init=False)
    _observed_configured_selection: str | None = field(default=None, init=False)
    event_sink: Callable[[dict[str, Any]], None] | None = None
    usage_ledger: LLMUsageLedger | NativeUsageLedger = field(default_factory=LLMUsageLedger, repr=False)
    cache_profile_generation: int = field(default=1, init=False)
    model_hooks: ModelHookRegistry = field(init=False)
    model_adapters: dict[str, BoundModelAdapter] = field(default_factory=dict, init=False)
    _native_replay_view: NativeReplayCatalogueView | None = field(default=None, init=False, repr=False)
    _usage_boundaries: dict[tuple, UsageBoundary] = field(default_factory=dict, init=False, repr=False)
    _native_boundary_configs: dict[str, _NativeBoundaryConfiguration] = field(default_factory=dict, init=False, repr=False)
    _native_token_counts: dict[str, int] = field(default_factory=dict, init=False, repr=False)
    provider_response_hooks: ProviderResponseHookRegistry = field(init=False)
    _response_hook_defaults: ProviderResponseHookRegistry = field(init=False, repr=False)
    _detached_stream_tasks: set[asyncio.Task[Any]] = field(
        default_factory=set,
        init=False,
        repr=False,
    )
    # v3: per-scope endpoint projection owners hosted by this runtime.
    # Sessions bind lazily to the ACTIVE endpoint; a binding change rebinds
    # and destroys the old lineage (bind semantics, P06).  Nothing else in
    # the runtime touches their internals.
    _projection_sessions: dict[str, EndpointProjectionSession] = field(
        default_factory=dict,
        init=False,
        repr=False,
    )

    def __post_init__(self) -> None:
        if self.role_effort_store is not None and self.role_effort_store is not self.settings_repository:
            raise ValueError("role effort store belongs to another model settings owner")
        if self._native_model_required():
            assert isinstance(self.endpoint_invoker, ShapeEndpointInvoker)
            host = self.endpoint_invoker.native_model_host
            if host is None:
                raise RuntimeError("native model route identity unavailable")
            self.route_identity = host.route_identity
        runtime_root = Path(getattr(self.config, "runtime_root", None) or ".")
        native_only = self._native_policy_owner()
        self.model_hooks = ModelHookRegistry.load(runtime_root, native_only=native_only)
        managed = self._managed_invoker()
        self._response_hook_defaults = (
            managed.response_hooks if managed is not None else ProviderResponseHookRegistry.builtin()
        )
        self.provider_response_hooks = ProviderResponseHookRegistry.load(
            runtime_root, defaults=self._response_hook_defaults, native_only=native_only,
        )
        if self.endpoint_invoker is None:
            self.endpoint_invoker = build_default_endpoint_invoker(
                runtime_root=runtime_root,
                response_hooks=self.provider_response_hooks,
            )
        self.model_adapters = self._bind_model_adapters(self.endpoint_resolver.endpoints,
                                                      self.model_hooks, self.provider_response_hooks)
        self._native_replay_view = self._compile_replay_view(self.endpoint_resolver.endpoints, self.model_adapters)
        if isinstance(self.endpoint_invoker, ModelAdapterInvokerPort):
            self.endpoint_invoker.configure_model_hooks(self.model_hooks)
        managed = self._managed_invoker()
        if self._selection_store() is not None:
            assert isinstance(self.endpoint_invoker, ShapeEndpointInvoker)
            host = self.endpoint_invoker.native_model_host
            if (host is None or not host.owns_terminal_selection or not host.owns_catalogue_effort
                    or not host.owns_catalogue_output or not host.owns_catalogue_settings or not host.owns_catalogue_switch
                    or not host.owns_catalogue_effort_read or not host.owns_catalogue_view
                    or not host.owns_catalogue_cache_snapshot or not host.owns_catalogue_reminder or not host.owns_catalogue_metadata):
                raise RuntimeError("native terminal model settings owner unavailable")
            if type(self.usage_ledger) is LLMUsageLedger:
                self.usage_ledger = NativeUsageLedger(host, scope=self.usage_ledger.scope)
            if not isinstance(self.usage_ledger, NativeUsageLedger) or not self.usage_ledger.belongs_to(host):
                raise RuntimeError("native catalogue generation requires its model usage owner")
        if managed is not None:
            managed.configure_response_hooks(self.provider_response_hooks)
            managed.configure_attempt_sink(self.usage_ledger.record_attempt)
            managed.prepare_endpoints(self.endpoint_resolver.endpoints)
        self.endpoint_retry_attempts = max(
            1,
            int(getattr(self.config, "llm_endpoint_retry_attempts", self.endpoint_retry_attempts) or 1),
        )
        if self._selection_store() is not None:
            assert isinstance(self.endpoint_invoker, ShapeEndpointInvoker)
            host = self.endpoint_invoker.native_model_host
            if host is None:
                raise RuntimeError("native endpoint configuration service unavailable")
            receipt = host.configure_catalog(0, self._native_catalogue_inputs(
                self.endpoint_resolver.endpoints, self.model_adapters, self.model_hooks, self.provider_response_hooks, replay_view=self._native_replay_view))
            self._require_catalog_receipt(receipt)
            self.cache_profile_generation = receipt.generation
        self.refresh_runtime_settings()

    def _native_catalogue_inputs(self, endpoints, adapters, models, responses, *,
                                 replay_view: NativeReplayCatalogueView | None = None) -> tuple[CatalogueCandidateRow, ...]:
        from pal.llm.cache_reminder import reminder_binding
        from pal.shared.json_values import thaw_json
        invoker = self.endpoint_invoker
        assert isinstance(invoker, ShapeEndpointInvoker)
        host = invoker.native_model_host
        if host is None:
            raise RuntimeError("native endpoint configuration service unavailable")
        replay_view = replay_view or self._compile_replay_view(endpoints, adapters)
        if replay_view is None:
            raise LLMTransportError("native model replay catalogue unavailable")
        rows = []
        for endpoint in endpoints:
            stub = _is_stub_endpoint(endpoint)
            policy = adapters[endpoint.endpoint_id].native_policy
            if policy is None:
                raise LLMTransportError("native endpoint omitted its bound policy")
            _, native_bindings, aliases = replay_view.selection(endpoint)
            origin = self.route_identity(endpoint)
            digest = replay_view.configuration(endpoint, adapters[endpoint.endpoint_id].identity)
            if not stub:
                rows.append(host.catalogue_facts_input(LLMEndpointSpec.from_value(endpoint), policy, digest=digest,
                    origin=origin, bindings=native_bindings, aliases=aliases, direct=bool(invoker.native_direct_projection)))
                continue
            # The explicit local stub fixture has no mounted SO cold plan.
            binding = compile_endpoint_codec(LLMEndpointSpec.from_value(endpoint), responses, models, native_only=True, route_identity=self.route_identity)
            history = native_history_admission(host, binding, policy).wire()
            context = _POLICY_CONTEXTS.index(endpoint.capabilities_blob.get("reasoning_context"))
            recovery = recovery_rules(endpoint, default_attempts=self._default_recovery_attempts())
            upper = endpoint_output_upper_limit(endpoint)
            supports = self._effort_policy_facts(endpoint)["supports_effort_updates"]
            append = ()
            allowed = None
            instructions = self._portable_instruction_facts(endpoint)
            bindings = [list(item) for item in native_bindings]
            levels = tuple(endpoint.thinking_levels_blob or ())
            replay_policy = (endpoint.wire_shape, endpoint.endpoint_id, endpoint.model_id, origin,
                             tuple((shape, ep, model) for shape, ep, model in bindings), aliases, levels, supports)
            rules = (min(endpoint.max_output_tokens or 0, (1 << 64) - 1),
                     context, allowed, str(endpoint.default_thinking_level or ""))
            route = adapters[endpoint.endpoint_id].native_route
            if route is None:
                raise LLMTransportError("native endpoint omitted its budget rules")
            budget_rules = (route.physical_window, route.max_input or 0, route.standard_input or 0,
                            endpoint.context_window or 0, bool(route.counter))
            presentation = {
                "context_window": str(endpoint.context_window) if endpoint.context_window is not None else None,
                "max_output_tokens": str(endpoint.max_output_tokens) if endpoint.max_output_tokens is not None else None,
                "max_output_tokens_upper_limit": str(upper) if upper is not None else None,
                "supports_streaming": bool(endpoint.supports_streaming),
                "supports_tools": bool(endpoint.supports_tools),
                "supports_vision": bool(endpoint.supports_vision),
                "input_modalities": list(endpoint.input_modalities_blob or ()),
                "output_modalities": list(endpoint.output_modalities_blob or ()),
                # Open catalog-only JSON remains lossless even outside the
                # native protocol's numeric range.
                "capabilities_wire": json.dumps(thaw_json(dict(endpoint.capabilities_blob or {})), separators=(",", ":")),
                "thinking_levels": list(levels),
                "default_thinking_level": endpoint.default_thinking_level,
                "direct_projection": bool(invoker.native_direct_projection),
                "display_name": getattr(endpoint, "display_name", None),
                "provider": str(endpoint.provider),
                "priority": str(int(getattr(endpoint, "priority", 0) or 0)),
                "enabled": bool(getattr(endpoint, "enabled", True)),
                "transport": getattr(endpoint, "transport", "http"),
            }
            rows.append((endpoint.endpoint_id,
                digest, origin, stub, supports, supports, append, levels, replay_policy, rules, budget_rules, history, bool(endpoint.supports_vision),
                    recovery,
                    (str(endpoint.provider), str(endpoint.base_url or ""),
                     json.dumps(thaw_json((endpoint.capabilities_blob or {}).get("prompt_cache") or {}),
                                ensure_ascii=False, allow_nan=False, separators=(",", ":")),
                     policy.mode, reminder_binding(endpoint_id=endpoint.endpoint_id, model_id=endpoint.model_id,
                        provider_id=endpoint.provider, wire_shape=endpoint.wire_shape, base_url=endpoint.base_url or "")),
                    ((instructions["supports_request_instructions"], instructions["supports_response_instructions"],
                      instructions["supports_suffix_instructions"], instructions["supports_turn_scoped_instructions"],
                      instructions["supports_interaction_instructions"]), not stub, replay_policy[4],
                     json.dumps(presentation, ensure_ascii=True, separators=(",", ":")))))
        return tuple(rows)

    def _native_catalog_facts(self, endpoints, adapters, models, responses, *,
                              replay_view: NativeReplayCatalogueView | None = None) -> tuple[CatalogEndpointFacts, ...]:
        """Explicit detached diagnostic, not the production publication path."""
        invoker = self.endpoint_invoker
        assert isinstance(invoker, ShapeEndpointInvoker)
        host = invoker.native_model_host
        if host is None:
            raise LLMTransportError("native endpoint configuration service unavailable")
        return tuple(host.inspect_catalogue_row(value) for value in
                     self._native_catalogue_inputs(endpoints, adapters, models, responses, replay_view=replay_view))

    @staticmethod
    def _require_catalog_receipt(receipt: NativeCatalogReceipt) -> None:
        if receipt.code is NativeCatalogCode.OK:
            return
        if receipt.code in (NativeCatalogCode.COMPILE, NativeCatalogCode.COMPILE_DIGEST):
            raise LLMTransportError("native catalogue facts refused" if receipt.code is NativeCatalogCode.COMPILE
                                    else "native catalogue facts digest unavailable")
        if receipt.code is NativeCatalogCode.REPLAY_CONFLICT:
            raise ValueError("Replay-affecting endpoint changes require an offline replacement after history handoff")
        if receipt.failure is not None:
            raise NativeModelError(receipt.failure)
        raise RuntimeError(f"native endpoint configuration {receipt.code.name.lower()}")

    def _bind_model_adapters(self, endpoints, models, responses) -> dict[str, BoundModelAdapter]:
        if not self._native_model_required():
            return {endpoint.endpoint_id: bind_model_adapter(LLMEndpointSpec.from_value(endpoint), models, responses)
                    for endpoint in endpoints}
        invoker = self.endpoint_invoker
        assert isinstance(invoker, ShapeEndpointInvoker)
        host = invoker.native_model_host
        if host is None:
            raise LLMTransportError("native endpoint route policy owner unavailable")
        result = {}
        for endpoint in endpoints:
            binding = compile_endpoint_codec(LLMEndpointSpec.from_value(endpoint), responses, models, native_only=True, route_identity=self.route_identity)
            policy = native_binding_policy(host, binding, {}, minimum=invoker.prompt_cache.minimum_prefix_tokens,
                                           threshold=invoker.prompt_cache.rolling_net_threshold_tokens, require_hook=False, observe_cold=True,
                                           default_recovery_attempts=self._default_recovery_attempts())
            if binding.adapter is None:
                raise LLMTransportError("native endpoint omitted its model identity")
            if not _is_stub_endpoint(endpoint) and policy.cold is None:
                raise LLMTransportError("native endpoint omitted its cold policy")
            result[endpoint.endpoint_id] = replace(binding.adapter, compaction_strategy=policy.route.compact,
                                                   input_counter=policy.route.counter, native_route=policy.route, native_replay=policy.replay_assembly,
                                                   native_policy=policy)
        return result

    def _compile_replay_view(self, endpoints, adapters) -> NativeReplayCatalogueView | None:
        if not self._native_model_required():
            return None
        invoker = self.endpoint_invoker
        assert isinstance(invoker, ShapeEndpointInvoker)
        host = invoker.native_model_host
        if host is None:
            raise LLMTransportError("native model replay catalogue owner unavailable")
        entries = []
        for endpoint in endpoints:
            adapter = adapters[endpoint.endpoint_id]
            if adapter.native_replay is None:
                raise LLMTransportError("native endpoint omitted its replay assembly identity")
            entries.append((LLMEndpointSpec.from_value(endpoint), adapter.native_replay, adapter.identity))
        return host.replay_catalogue.compile(tuple(entries), self.route_identity)

    def _replay_bindings(self, endpoint) -> list[list[str]]:
        if not self._native_model_required():
            return compatible_replay_bindings(endpoint, self.endpoint_resolver.endpoints, route_identity=self.route_identity)
        view = self._native_replay_view
        if view is None:
            raise LLMRequestPreparationError("native model replay catalogue unavailable")
        return view.bindings(endpoint)

    def _native_route(self, endpoint) -> NativeRoutePolicy | None:
        if not self._native_model_required():
            return None
        route = self.model_adapters[endpoint.endpoint_id].native_route
        if route is None:
            raise LLMTransportError("native endpoint omitted its route policy")
        return route

    def _route_standard_input(self, endpoint) -> int | None:
        route = self._native_route(endpoint)
        return route.standard_input if route is not None else standard_input_limit(endpoint)

    def _route_physical_window(self, endpoint) -> int:
        route = self._native_route(endpoint)
        return route.physical_window if route is not None else physical_window(endpoint)

    def _route_max_input(self, endpoint) -> int | None:
        route = self._native_route(endpoint)
        return route.max_input if route is not None else provider_input_maximum(endpoint)

    def plan_compaction(self, endpoint_id: str | None = None, *, force_semantic: bool = False) -> LLMCompactionPlan:
        adapter = self.model_adapters.get(endpoint_id or self.active_endpoint_id or "")
        return LLMCompactionPlan(
            "semantic_checkpoint" if force_semantic else self.compaction_strategy(endpoint_id),
            response_continuation=bool(adapter and adapter.spec.supports_response_continuation),
        )

    def compaction_strategy(self, endpoint_id: str | None = None) -> str:
        adapter = self.model_adapters.get(endpoint_id or self.active_endpoint_id or "")
        return adapter.compaction_strategy if adapter is not None else "semantic_checkpoint"

    def _count_native_input(self, endpoint, request: LLMRequestIR, *, control=None, compact_source=False) -> int:
        return _run_native_sync(self._count_native_program(endpoint, request, control=control,
                                                          compact_source=compact_source, poll_native=False))

    @overload
    def _count_native_program(self, endpoint, request: LLMRequestIR, *, control=None, compact_source=False,
                              poll_native: bool, budget_plan: None = None, measured_input: NativeGenerationInput | None = None) -> Generator[NativePull, None, int]: ...
    @overload
    def _count_native_program(self, endpoint, request: LLMRequestIR, *, control=None, compact_source=False,
                              poll_native: bool, budget_plan: NativeBudgetPlan) -> Generator[NativePull, None, NativeBudgetCounted]: ...

    def _count_native_program(self, endpoint, request: LLMRequestIR, *, control=None, compact_source=False,
                              poll_native: bool, budget_plan: NativeBudgetPlan | None = None, measured_input: NativeGenerationInput | None = None) -> Generator[NativePull, None, int | NativeBudgetCounted]:
        invoker = self.endpoint_invoker
        if isinstance(invoker, ShapeEndpointInvoker) and self._native_direct_for(endpoint, request):
            count_control = control.for_auxiliary_request() if control is not None else None
            result = yield from invoker.native_auxiliary_program(endpoint, request, kind=NativeAuxKind.COUNT,
                mode=NativeCountMode.COMPACT_SOURCE if compact_source else NativeCountMode.GENERATION,
                stream_control=count_control, poll_native=poll_native, budget_plan=budget_plan, measured_input=measured_input)
            if budget_plan is not None:
                if not isinstance(result, NativeBudgetCounted):
                    raise LLMRequestPreparationError("Native Count omitted its budget decision")
                return result
            if not isinstance(result, NativeCounted):
                raise LLMRequestPreparationError("Native Count returned an invalid receipt")
            return result.input_tokens
        if self._native_model_required():
            raise LLMRequestPreparationError("native-only token count route is not admitted")
        if measured_input is not None or budget_plan is not None or (poll_native and isinstance(invoker, ShapeEndpointInvoker) and invoker.native_model_auto):
            raise LLMEndpointSpecStaleError("native count route no longer admitted")
        return self._count_native_input_legacy(endpoint, request, control=control, compact_source=compact_source)

    def _count_native_input_legacy(self, endpoint, request: LLMRequestIR, *, control=None, compact_source=False) -> int:
        invoker = self.endpoint_invoker
        if isinstance(invoker, SemanticRequestInvokerPort):
            count_control = control.for_auxiliary_request() if control is not None else None
            return invoker.count_request(endpoint, request, compact_source=compact_source, stream_control=count_control)
        if not isinstance(invoker, ModelAdapterInvokerPort):
            raise LLMRequestPreparationError("Native history requires an endpoint with exact token counting")
        encoded = invoker.encode_request(endpoint, request)
        adapter = self.model_adapters[endpoint.endpoint_id]
        payload = (adapter.compact_payload(encoded.payload) if compact_source
                   else adapter.input_count_payload({**encoded.payload, **encoded.extra_body}))
        if payload is None:
            raise LLMRequestPreparationError("Counter cannot represent the complete request")
        return self._count_payload(endpoint, payload, invoker, control)

    def _count_payload(self, endpoint, payload, invoker, control):
        digest = hashlib.sha256((self._endpoint_config_digest(endpoint) + json.dumps(
            payload, ensure_ascii=False, sort_keys=True)).encode()).hexdigest()
        cached = self._native_token_counts.get(digest)
        if cached is not None:
            return cached
        count_control = control.for_auxiliary_request() if control is not None else None
        result = invoker.invoke_operation(endpoint, payload, operation="input_tokens", stream_control=count_control)
        field = self.model_adapters[endpoint.endpoint_id].input_count_field
        count = result.get(field)
        if type(count) is not int or count < 0:
            raise LLMRequestPreparationError(f"Token counting returned no valid {field}")
        if len(self._native_token_counts) >= 128:
            self._native_token_counts.clear()
        self._native_token_counts[digest] = count
        return count

    async def native_source_over_standard_limit(self, request: LLMRequestIR) -> bool:
        endpoints = self._enabled_endpoints(request)
        if not endpoints:
            raise LLMRequestPreparationError("Selected compact endpoint is unavailable")
        endpoint = LLMEndpointSpec.from_value(endpoints[0])
        limit = self._route_standard_input(endpoint)
        if limit is None:
            return False
        control = LLMStreamControl()

        host = self._native_budget_host(endpoint, None if self._native_model_required() else request)
        if host is not None:
            def program():
                prepared = yield from self._compile_request_program(endpoint, request, count_native=False, poll_native=True, retain_for="auxiliary")
                if host.prices_compact_source:
                    if prepared.generation_input is None or not isinstance(self.endpoint_invoker, ShapeEndpointInvoker):
                        raise LLMRequestPreparationError("Native price probe lost its measured request")
                    tier = yield from self.endpoint_invoker.native_auxiliary_program(
                        endpoint, prepared.request, kind=NativeAuxKind.COUNT, mode=NativeCountMode.COMPACT_SOURCE_PRICE,
                        stream_control=control.for_auxiliary_request(), poll_native=True, measured_input=prepared.generation_input)
                    if not isinstance(tier, NativeSourceTier):
                        raise LLMRequestPreparationError("Native compact source omitted its price tier")
                    return tier.premium
                count = yield from self._count_native_program(endpoint, prepared.request, compact_source=True,
                                                              control=control, poll_native=True, measured_input=prepared.generation_input)
                return count > limit
            return await _run_native_async(program())

        if self._native_model_required():
            raise LLMRequestPreparationError("native-only compact source route is not admitted")
        request = self._portable_worker_request(request)

        def check():
            prepared = self._compile_request(endpoint, request, count_native=False)
            return self._count_native_input(endpoint, prepared.request, compact_source=True, control=control) > limit

        return await self._await_native_job(check, control)

    async def acompact_native(self, request: LLMRequestIR, *, timeout_seconds: float = 180.0,
                              next_request: LLMRequestIR | None = None, stream_control: LLMStreamControl | None = None) -> tuple["ReplayEnvelope", int, dict[str, Any]]:
        """One native attempt, through the same auth, cancellation and usage owner."""
        from pal.llm.ir import LLMMessageIR, MessageRole, ReplayEnvelope
        from pal.llm.transport_contracts import LLMStreamControl
        endpoints = self._enabled_endpoints(request)
        if not endpoints:
            raise LLMRequestPreparationError("Selected compact endpoint is unavailable")
        endpoint = LLMEndpointSpec.from_value(endpoints[0])
        adapter = self.model_adapters[endpoint.endpoint_id]
        invoker = self.endpoint_invoker
        control = stream_control or LLMStreamControl()
        if adapter.compaction_strategy == "openai_responses" and isinstance(invoker, SemanticCompactInvokerPort):
            # The Manager owns the entire compact attempt, not merely the
            # provider compact payload; source/successor replay and count
            # cannot be constructed by a sidecar's Python codec.
            def bounded(value: LLMRequestIR) -> LLMRequestIR:
                maximum = min(value.policy.max_output_tokens, endpoint.max_output_tokens or OUTPUT_LIMIT, OUTPUT_LIMIT)
                return replace(self._portable_worker_request(value), policy=replace(value.policy, max_output_tokens=maximum))
            source = bounded(request)
            successor = bounded(next_request) if next_request is not None else None
            return await self._await_native_job(lambda: invoker.compact_transaction(endpoint, source,
                next_request=successor, timeout_seconds=timeout_seconds, stream_control=control), control)
        if adapter.compaction_strategy != "openai_responses" or not isinstance(invoker, ModelAdapterInvokerPort):
            raise LLMRequestPreparationError("Selected endpoint cannot perform native compaction")

        premium_submitted = False
        marker_compact = (isinstance(invoker, ShapeEndpointInvoker) and invoker.native_model_host is not None
                          and invoker.native_model_host.supports_compact_cache_markers)
        if self._native_model_required():
            direct = self._native_direct_for(endpoint, None, allow_marker_generation=marker_compact)
            if not direct:
                raise LLMRequestPreparationError("native-only compact route is not admitted")
        else:
            direct = (isinstance(invoker, ShapeEndpointInvoker) and self._native_direct_for(endpoint, request, allow_marker_generation=marker_compact)
                      and (next_request is None or self._native_direct_for(endpoint, next_request, allow_marker_generation=marker_compact)))

        gate: NativeCompactAdmission | None = None
        host = invoker.native_model_host if direct and isinstance(invoker, ShapeEndpointInvoker) else None
        owner = host if host is not None and host.owns_compact else None
        attempt: int | None = None
        owns_submission = owner is not None and owner.owns_compact_submit
        owns_replay = owner is not None and owner.owns_compact_replay
        catalogue_compact = self._selection_store() is not None
        if catalogue_compact and (not owns_replay or host is None or not host.owns_compact_program):
            raise LLMRequestPreparationError("native catalogue compact program unavailable")

        def started(number: int) -> None:
            nonlocal attempt
            attempt = number

        preparation = NativeCompactPreparation(
            next_request is not None, bool(request.metadata.get("compact_includes_right_tail")), started,
            (endpoint.model_id, self.route_identity(endpoint), adapter.identity) if owns_replay else None,
        ) if owner is not None and owner.prepares_compact else None

        def finish_owner(possible: bool) -> bool:
            nonlocal attempt
            if owner is None or attempt is None:
                return False
            number, attempt = attempt, None
            return owner.finish_compact(number, possible)

        def possibly_submitted(error: Exception) -> bool:
            native = error if isinstance(error, NativeModelError) else error.__cause__
            return control.provider_started or (
                isinstance(native, NativeModelError) and native.failure.extent != SubmissionExtent.NOT_SUBMITTED)

        def program(*, poll_native: bool):
            nonlocal premium_submitted, gate, attempt
            prepared = yield from self._compile_request_program(endpoint, request, count_native=False, retain_for="auxiliary" if direct else None,
                                                                stream_control=control, poll_native=poll_native,
                                                                compact_preparation=preparation)
            pending = None
            above_tier = False

            def compile_pending() -> Generator[NativePull, None, PreparedLLMRequest]:
                assert next_request is not None
                return (yield from self._compile_request_program(endpoint, next_request, count_native=False,
                    retain_for="auxiliary" if direct else None, stream_control=control, poll_native=poll_native))

            def count_pending(value: PreparedLLMRequest) -> Generator[NativePull, None, int]:
                return (yield from self._count_native_program(endpoint, value.request, control=control,
                    measured_input=value.generation_input, poll_native=poll_native))

            def count_owned(value: PreparedLLMRequest, stage: CompactCountStage) -> Generator[NativePull, None, NativeCompactCount]:
                if attempt is None or value.generation_input is None or not isinstance(invoker, ShapeEndpointInvoker):
                    raise LLMRequestPreparationError("Native compact attempt lost its measured input")
                receipt = yield from invoker.native_auxiliary_program(
                    endpoint, value.request, kind=NativeAuxKind.COUNT,
                    mode=NativeCountMode.COMPACT_SOURCE if stage is CompactCountStage.SOURCE else NativeCountMode.GENERATION,
                    stream_control=control.for_auxiliary_request(), poll_native=poll_native, measured_input=value.generation_input,
                    compact_count=(attempt, stage))
                if not isinstance(receipt, NativeCompactCount):
                    raise LLMRequestPreparationError("Native compact count omitted its admission receipt")
                return receipt

            if catalogue_compact:
                if host is None or attempt is None or prepared.generation_input is None or not isinstance(invoker, ShapeEndpointInvoker):
                    raise LLMRequestPreparationError("native compact program lost its admitted source")
                identity = attempt
                def advance(measured=None, *, start=False, submit=False):
                    try:
                        return invoker.native_compact_program_advance(endpoint, identity, measured, control=control,
                            start=start, submit=submit, timeout_ms=int(timeout_seconds * 1000) if start else 0, poll=poll_native)
                    except NativeBudgetError as exc:
                        translated = self._native_budget_failure(exc)
                        if translated is exc:
                            raise
                        raise translated from exc
                effect = advance((prepared.request, prepared.generation_input), start=True)
                while True:
                    if isinstance(effect, NativeCompactFinished):
                        attempt = None
                        return effect.result
                    if isinstance(effect, NativeCompactNeedPending):
                        pending = yield from compile_pending()
                        if pending.generation_input is None:
                            raise LLMRequestPreparationError("native compact pending measurement missing")
                        effect = advance((pending.request, pending.generation_input))
                        continue
                    if isinstance(effect, NativeCompactSubmitReady):
                        def open_submission() -> NativeStreamReceipt:
                            opened = advance(submit=True)
                            if not isinstance(opened, NativeStreamReceipt):
                                raise LLMRequestPreparationError("native compact submission omitted carrier")
                            return opened
                        yield from invoker.native_auxiliary_program(endpoint, prepared.request, kind=NativeAuxKind.COMPACT,
                            timeout_seconds=timeout_seconds, stream_control=control, poll_native=poll_native, opening=open_submission)
                    elif isinstance(effect, NativeStreamReceipt):
                        counted = yield from drain_native_auxiliary(host, effect, kind=NativeAuxKind.COUNT,
                            poll=poll_native, control=control.for_auxiliary_request(), compact_result=True)
                        if not isinstance(counted, NativeCompactCount):
                            raise LLMRequestPreparationError("native compact program omitted count receipt")
                        if counted.step[0] == CompactAction.REFUSED:
                            raise NativeCompactAdmissionError(counted.step[2])
                    else:
                        raise LLMRequestPreparationError("native compact program omitted its effect")
                    effect = advance()

            factory = host.compact_admission if host is not None else None
            if owner is not None:
                if prepared.generation_input is None:
                    raise LLMRequestPreparationError("Native compact source lost its measured input")
                if preparation is None:
                    attempt = owner.begin_compact(prepared.generation_input, pending=next_request is not None,
                                                  tail=bool(request.metadata.get("compact_includes_right_tail")))
                elif attempt is None:
                    raise LLMRequestPreparationError("Native compact source lost its attempt")
                receipt = yield from count_owned(prepared, CompactCountStage.SOURCE)
                action, _ = _compact_step(receipt.step, CompactAction.PREPARE_PENDING, CompactAction.DESCRIBE)
                if action is CompactAction.PREPARE_PENDING:
                    pending = yield from compile_pending()
                    receipt = yield from count_owned(pending, CompactCountStage.PENDING)
                    _compact_step(receipt.step, CompactAction.DESCRIBE)
            else:
                source_tokens = yield from self._count_native_program(endpoint, prepared.request, control=control,
                    compact_source=True, poll_native=poll_native, measured_input=prepared.generation_input)
                if factory is not None:
                    gate = factory(self._route_physical_window(endpoint), self._route_max_input(endpoint) or 0,
                                   self._route_standard_input(endpoint) or 0, next_request is not None,
                                   bool(request.metadata.get("compact_includes_right_tail")))
                    action, _ = _compact_step(gate.source(source_tokens, prepared.target_input_budget),
                                              CompactAction.PREPARE_PENDING, CompactAction.DESCRIBE)
                    if action is CompactAction.PREPARE_PENDING:
                        pending = yield from compile_pending()
                        action, _ = _compact_step(gate.pending(pending.estimated_input_tokens, pending.target_input_budget),
                                                  CompactAction.COUNT_PENDING, CompactAction.DESCRIBE)
                        if action is CompactAction.COUNT_PENDING:
                            exact = yield from count_pending(pending)
                            _compact_step(gate.pending_count(exact), CompactAction.DESCRIBE)
                else:
                    if (source_tokens > (self._route_max_input(endpoint) or self._route_physical_window(endpoint))
                            or source_tokens >= self._route_physical_window(endpoint)):
                        raise LLMRequestPreparationError("Native compact source exceeds the model context window")
                    if next_request is not None:
                        pending = yield from compile_pending()
                        if pending.compact_required and (yield from count_pending(pending)) >= pending.target_input_budget:
                            raise LLMRequestPreparationError("Pending input already fills the next request budget")
                    price = self._route_standard_input(endpoint)
                    above_tier = price is not None and source_tokens > price
                    if above_tier and request.metadata.get("compact_includes_right_tail"):
                        raise LLMRequestPreparationError("Native compact tail exceeds the standard input tier")

            base = prepared.request.policy.thinking_level
            sealed_marker: NativeSealedCompactMarker | None = None
            if direct:
                # Two read-only projection receipts come from the same shape
                # converter as Count/Compact, never a Python wire re-encode.
                assert isinstance(invoker, ShapeEndpointInvoker)
                evidence = yield from invoker.native_auxiliary_program(endpoint, prepared.request,
                    kind=NativeAuxKind.DESCRIBE_COMPACT, stream_control=control, poll_native=poll_native, measured_input=prepared.generation_input,
                    owned_compact=(attempt, OwnedCompactOp.DESCRIBE_SOURCE) if owns_submission and attempt is not None else None)
                if owns_replay:
                    if not isinstance(evidence, NativeCompactDescription):
                        raise LLMRequestPreparationError("Native compact description receipt is invalid")
                    _compact_step(evidence.step, CompactAction.DESCRIBE if pending is not None else CompactAction.SUBMIT)
                    effective_effort = None
                else:
                    if not isinstance(evidence, NativeCompactionEvidence):
                        raise LLMRequestPreparationError("Native compact evidence receipt is invalid")
                    effective_effort = evidence.effective_effort
                pending_evidence = None
                if pending is not None:
                    pending_evidence = yield from invoker.native_auxiliary_program(endpoint, pending.request,
                        kind=NativeAuxKind.DESCRIBE_COMPACT, stream_control=control, poll_native=poll_native, measured_input=pending.generation_input,
                        owned_compact=(attempt, OwnedCompactOp.DESCRIBE_PENDING) if owns_submission and attempt is not None else None)
                    if owns_replay:
                        if not isinstance(pending_evidence, NativeCompactDescription):
                            raise LLMRequestPreparationError("Native compact successor description receipt is invalid")
                        _compact_step(pending_evidence.step, CompactAction.SUBMIT)
                    elif not isinstance(pending_evidence, NativeCompactionEvidence):
                        raise LLMRequestPreparationError("Native compact successor evidence receipt is invalid")
                if owns_submission:
                    target = 0
                elif owner is not None:
                    assert attempt is not None
                    _, target = _compact_step(owner.control_compact(attempt, CompactControl.DESCRIBED), CompactAction.SUBMIT)
                elif gate is not None:
                    _, target = _compact_step(gate.described(), CompactAction.SUBMIT)
                else:
                    target = (pending or prepared).target_input_budget
                    if not target:
                        raise LLMRequestPreparationError("Native compact target input budget unavailable")
                # A refused prepare never spends the single premium attempt.
                # The joined or uncertain submission receipt, not an eager
                # policy flag, grants that expenditure its extent.
                try:
                    proposal = yield from invoker.native_auxiliary_program(endpoint, prepared.request,
                        kind=NativeAuxKind.COMPACT, target=target, timeout_seconds=timeout_seconds, measured_input=prepared.generation_input,
                        stream_control=control, poll_native=poll_native, owned_compact=(attempt, OwnedCompactOp.SUBMIT) if owns_submission and attempt is not None else None)
                except Exception as exc:
                    if gate is None and owner is None:
                        premium_submitted = above_tier and possibly_submitted(exc)
                    raise
                if owns_submission:
                    assert attempt is not None
                elif owner is not None:
                    assert attempt is not None
                    _compact_step(owner.control_compact(attempt, CompactControl.SUBMITTED), CompactAction.VERIFY_SUCCESSOR)
                elif gate is not None:
                    _compact_step(gate.submitted(), CompactAction.VERIFY_SUCCESSOR)
                else:
                    premium_submitted = above_tier
                if not isinstance(proposal, NativeCompactionProposal):
                    raise LLMRequestPreparationError("Native compact proposal receipt is invalid")
                output = proposal.body
                usage = thaw_json(proposal.usage)
                if owns_replay:
                    assert host is not None
                    if not isinstance(output, NativeCompactOutput) or proposal.marker_pin is None:
                        raise LLMRequestPreparationError("Native compact proposal omitted its owned replay pin")
                    base_request = (pending or prepared).request
                    reuse = (self._compact_successor_context(endpoint, next_request if next_request is not None else base_request,
                              base_request, adapter, pending=next_request is not None)
                              if host.reuses_compact_successor else None)
                    if reuse is not None:
                        assert attempt is not None
                        try:
                            successor_receipt = yield from invoker.native_auxiliary_program(
                                endpoint, base_request, kind=NativeAuxKind.COUNT, stream_control=control.for_auxiliary_request(),
                                poll_native=poll_native, owned_successor=(attempt, reuse))
                        except NativeBudgetError as exc:
                            translated = self._native_budget_failure(exc)
                            if translated is exc:
                                raise
                            raise translated from exc
                        if not isinstance(successor_receipt, NativeCompactCount):
                            raise LLMRequestPreparationError("Native compact successor omitted its count receipt")
                        _compact_step(successor_receipt.step, CompactAction.CHECK_BINDING)
                        tokens = successor_receipt.input_tokens
                        bound = host.complete_compact_replay(attempt, same_adapter=self.model_adapters.get(endpoint.endpoint_id) is adapter)
                        attempt = None
                        marker = host.compact_marker_from_pin(bound, endpoint.endpoint_id, endpoint.model_id)
                        return ReplayEnvelope(WireShape.OPENAI_RESPONSE, endpoint.endpoint_id, endpoint.model_id,
                                              NativeCompactPayload(output, marker)), tokens, usage
                    sealed_marker = host.compact_marker_from_pin(proposal.marker_pin.handle, endpoint.endpoint_id, endpoint.model_id)
                elif host is not None and host.seals_compact_marker:
                    if not isinstance(output, NativeCompactOutput):
                        raise LLMRequestPreparationError("Native compact proposal omitted its output pin")
                    assert isinstance(evidence, NativeCompactionEvidence) and (pending_evidence is None or isinstance(pending_evidence, NativeCompactionEvidence))
                    sealed_marker = host.seal_compact_marker(evidence, pending_evidence, endpoint=endpoint.endpoint_id,
                        model=endpoint.model_id, origin=self.route_identity(endpoint), adapter=adapter.identity,
                        base=base.value if base is not None else None)
                else:
                    assert isinstance(evidence, NativeCompactionEvidence) and (pending_evidence is None or isinstance(pending_evidence, NativeCompactionEvidence))
                    prefix = evidence.select_prefix(pending_evidence)
            else:
                # Explicit compatibility route. Never a fallback from a
                # refused or submitted native effect.
                encoded = invoker.encode_request(endpoint, prepared.request)
                premium_submitted = above_tier
                compact_encoded = invoker.encode_compact_request(endpoint, prepared.request, encoded)
                result = invoker.invoke_operation(endpoint, thaw_json(compact_encoded.payload),
                    operation="compact", extra_body=thaw_json(compact_encoded.extra_body),
                    timeout_seconds=timeout_seconds, stream_control=control)
                output, usage = result.get("output"), thaw_json(result.get("usage") or {})

                def logical_preamble(value: LLMRequestIR) -> list[dict[str, Any]]:
                    messages: list[LLMMessageIR] = []
                    for message in value.messages:
                        if message.role not in {MessageRole.SYSTEM, MessageRole.DEVELOPER}:
                            break
                        messages.append(message)
                    if not messages:
                        return []
                    preamble = invoker.encode_request(endpoint, replace(value, messages=tuple(messages),
                                                                       native_history_projection=None))
                    return thaw_json(preamble.payload["input"])

                source_prefix = logical_preamble(prepared.request)
                next_prefix = logical_preamble(pending.request) if pending is not None else source_prefix
                updates = [item["reasoning"]["effort"] for item in encoded.payload["input"]
                           if item.get("type") == "configuration_update"
                           and item.get("reasoning", {}).get("effort")]
                effective_effort = updates[-1] if updates else None

                from pal.llm.compaction import compact_covered_preamble
                prefix = compact_covered_preamble(source_prefix, next_prefix)
            if sealed_marker is not None:
                assert isinstance(output, NativeCompactOutput)
                replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, endpoint.endpoint_id, endpoint.model_id,
                                        NativeCompactPayload(output, sealed_marker))
            else:
                from pal.llm.effort_updates import EFFORT_PIN
                window = {"version": 1, "origin": self.route_identity(endpoint), "covered_prefix": [] if isinstance(prefix, NativeCompactPrefix) else prefix,
                          "adapter": adapter.identity}
                if effective_effort is not None and base is not None:
                    window[EFFORT_PIN] = {"endpoint_id": endpoint.endpoint_id, "model_id": endpoint.model_id,
                                         "route_origin": self.route_identity(endpoint),
                        "wire_shape": endpoint.wire_shape, "base": base.value, "effective": effective_effort}
                def make_payload() -> Mapping[str, Any]:
                    marker = NativeCompactMarker(window, prefix) if isinstance(prefix, NativeCompactPrefix) else window
                    return NativeCompactPayload(output, marker) if isinstance(output, NativeCompactOutput) else {"output": output, NATIVE_WINDOW_KEY: marker}

                replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, endpoint.endpoint_id, endpoint.model_id, make_payload())
                validate_native_window(replay)
            seed = LLMMessageIR(role=MessageRole.ASSISTANT, replay=replay,
                                semantic_kind="conversation_continuity")
            if next_request is None:
                successor = replace(prepared.request, messages=(seed,), native_history_projection=None, metadata={
                    **prepared.request.metadata, "model_hooks_already_applied": True})
            elif (isinstance(next_request.messages, NativeRightMessages) and not next_request.messages.tail
                  and isinstance(next_request.messages.batch, NativeCompactBatch) and next_request.messages.batch.insert_seed is not None):
                successor = replace(next_request, messages=next_request.messages.batch.insert_seed(seed), native_history_projection=None)
            else:
                messages = list(next_request.messages)
                insertion = next((i for i, m in enumerate(messages)
                    if m.role not in {MessageRole.SYSTEM, MessageRole.DEVELOPER}), len(messages))
                messages.insert(insertion, seed)
                successor = replace(next_request, messages=tuple(messages), native_history_projection=None)
            next_prepared = yield from self._compile_request_program(endpoint, successor, count_native=False, retain_for="auxiliary" if direct else None,
                                                                     stream_control=control, poll_native=poll_native)
            if owner is not None:
                receipt = yield from count_owned(next_prepared, CompactCountStage.SUCCESSOR)
                _compact_step(receipt.step, CompactAction.CHECK_BINDING)
                tokens = receipt.input_tokens
                assert attempt is not None
                if not owns_submission:
                    _compact_step(owner.control_compact(attempt, CompactControl.CHECK_BINDING,
                        same_adapter=self.model_adapters.get(endpoint.endpoint_id) is adapter), CompactAction.COMPLETE)
            else:
                tokens = yield from self._count_native_program(endpoint, next_prepared.request, control=control, measured_input=next_prepared.generation_input,
                                                               poll_native=poll_native)
                if gate is not None:
                    _compact_step(gate.successor(tokens, next_prepared.target_input_budget,
                                                 self.model_adapters.get(endpoint.endpoint_id) is adapter), CompactAction.COMPLETE)
                else:
                    if next_prepared.target_input_budget and tokens > next_prepared.target_input_budget:
                        raise LLMRequestPreparationError("Native compact output exceeds the next request budget")
                    if self.model_adapters.get(endpoint.endpoint_id) is not adapter:
                        raise LLMRequestPreparationError("Endpoint adapter changed during compaction; retry with the current binding")
            if sealed_marker is not None:
                assert host is not None and isinstance(output, NativeCompactOutput)
                if owns_replay:
                    assert attempt is not None
                    bound = host.complete_compact_replay(attempt, same_adapter=None if catalogue_compact else self.model_adapters.get(endpoint.endpoint_id) is adapter)
                    attempt = None
                    marker = host.compact_marker_from_pin(bound, endpoint.endpoint_id, endpoint.model_id)
                else:
                    marker = host.bound_compact_marker(sealed_marker, tokens)
                replay = replace(replay, payload=NativeCompactPayload(output, marker))
            else:
                window["input_token_upper_bound"] = tokens
                replay = replace(replay, payload=make_payload())
            if owns_submission and not owns_replay:
                assert owner is not None and attempt is not None
                _compact_step(owner.control_compact(attempt, CompactControl.COMPLETE_BINDING,
                    same_adapter=self.model_adapters.get(endpoint.endpoint_id) is adapter), CompactAction.COMPLETE)
                attempt = None
            return replay, tokens, usage

        try:
            if direct:
                return await _run_native_async(program(poll_native=True))
            request = self._portable_worker_request(request)
            if next_request is not None:
                next_request = self._portable_worker_request(next_request)
            return await self._await_native_job(lambda: _run_native_sync(program(poll_native=False)), control)
        except Exception as exc:
            try:
                if attempt is not None:
                    premium_submitted = finish_owner(possibly_submitted(exc))
                elif gate is not None:
                    premium_submitted = gate.failed(possibly_submitted(exc))
            except Exception as cleanup:
                exc.add_note(f"native compact cleanup refused: {cleanup}")
                raise exc from cleanup
            if premium_submitted:
                raise PremiumCompactionError(str(exc)) from exc
            if isinstance(exc, NativeCompactAdmissionError):
                raise LLMRequestPreparationError(str(exc)) from exc
            raise
        finally:
            if attempt is not None:
                primary = sys.exc_info()[1]
                try:
                    finish_owner(False)
                except Exception as cleanup:
                    if primary is None:
                        raise
                    primary.add_note(f"native compact cleanup refused: {cleanup}")

    @staticmethod
    def _portable_worker_request(request: LLMRequestIR) -> LLMRequestIR:
        """Detach owner-local IR on the owning loop before a compatibility worker."""
        from pal.llm.serde import message_from_payload, message_to_payload

        source = request.messages
        messages = tuple(source)
        detached = tuple(
            message_from_payload(message_to_payload(message))
            if (isinstance(message.parts, (NativeTerminalParts, NativePreviewParts))
                or message.native_response_pin is not None
                or (message.replay is not None
                    and isinstance(message.replay.payload, (NativeReplayPayload, NativeCompactPayload))))
            else message
            for message in messages
        )
        if (not isinstance(source, (NativeProjectedMessages, NativeRightMessages))
                and request.native_history_projection is None and request.native_tools is None
                and request.native_failure_context is None
                and all(before is after for before, after in zip(messages, detached, strict=True))):
            return request
        metadata = request.metadata
        if request.native_failure_context is not None:
            metadata = {**metadata, "failure_context": request.native_failure_context.materialize()}
        return replace(request, messages=detached, metadata=metadata, native_history_projection=None,
                       native_tools=None, native_failure_context=None)

    async def _await_native_job(self, perform, control):
        task = asyncio.create_task(asyncio.to_thread(perform))
        try:
            return await asyncio.shield(task)
        except asyncio.CancelledError:
            control.cancel()
            # The SDK worker owns the borrowed endpoint until its finally path.
            self._detached_stream_tasks.add(task)
            task.add_done_callback(self._detached_stream_tasks.discard)
            task.add_done_callback(lambda done: done.exception() if not done.cancelled() else None)
            raise

    def catalogue_snapshot(self) -> LLMModelCatalogueSnapshot:
        """Passive committed selection and ordered catalogue, never a refresh."""
        if self._selection_store() is not None:
            invoker = self.endpoint_invoker
            assert isinstance(invoker, ShapeEndpointInvoker)
            host = invoker.native_model_host
            if host is None:
                raise LLMRequestPreparationError("native committed catalogue owner unavailable")
            try:
                view = host.read_catalogue_view(self.cache_profile_generation)
            except NativeBudgetError as exc:
                if exc.code is BudgetCode.STALE_CATALOG:
                    raise LLMEndpointSpecStaleError(exc.diagnostic) from exc
                raise LLMRequestPreparationError(exc.diagnostic) from exc
            return LLMModelCatalogueSnapshot(view.selected, view.effective, view.presentations)
        selected = self.active_endpoint_id
        primary = self.endpoint_resolver.primary(preferred_endpoint_id=selected)
        return LLMModelCatalogueSnapshot(selected, primary.endpoint_id if primary is not None else None,
                                         tuple(self.endpoint_resolver.enabled()))

    def active_endpoint(self) -> LLMEndpointModel | None:
        if self._selection_store() is not None:
            selected = self._enabled_endpoints_for_preference()
            return selected[0] if selected else None
        return self._endpoint_by_id(self.active_endpoint_id)

    @property
    def projection_port(self) -> LLMProjectionPort:
        return self

    def endpoint_projection_session(
        self,
        scope_id: str,
        *,
        plan: "LLMPreparedPlan | None" = None,
        rebind: bool = True,
    ) -> EndpointProjectionSession | None:
        """Host the per-scope projection owner bound to a resolved endpoint.

        F1 (review af51d74): when ``plan`` is supplied the session binds
        against the plan's RESOLVED endpoint with its strong binding (real
        spec identity, the wire shape's continuation contract version, and
        a config fingerprint covering the validated capability profile) —
        never a placeholder identity derived from ``active_endpoint()``.
        Without a plan the binding is derived from the active endpoint with
        the same strong builder.  ``rebind=False`` is a lookup-only operation:
        return the existing hosted lineage even if the active endpoint has
        changed or disappeared, and return None if no compatibility lineage
        exists. In particular, a native-direct compact must not manufacture
        a Python projection just to rebase it.
        """

        key = str(scope_id or "pal:resident").strip() or "pal:resident"
        session = self._projection_sessions.get(key)
        if not rebind:
            return session
        if plan is not None:
            binding = plan.binding
            capabilities = plan.capabilities
        else:
            endpoint = self.active_endpoint()
            if endpoint is None:
                return None
            try:
                capabilities = self._projection_capabilities(
                    endpoint,
                    selection=(self.cache_policy_snapshot()
                               .get(str(endpoint.endpoint_id)) or {}).get("policy"),
                )
                binding = self._projection_binding(
                    endpoint, capabilities=capabilities)
            except Exception:
                return None
        if session is None:
            session = EndpointProjectionSession(LogicalSessionId(key))
            self._projection_sessions[key] = session
        if session.binding is None or session.binding != binding:
            session.rebind(binding, capabilities=capabilities)
        return session

    def release_context(self, context_id: str) -> None:
        for key in tuple(self._usage_boundaries):
            if key[0] == context_id:
                self._usage_boundaries.pop(key, None)
        session = self._projection_sessions.pop(context_id, None)
        if session is not None:
            session.retire()

    def prepare_generation_plan(
        self, request: LLMRequestIR
    ) -> "LLMPreparedPlan | None":
        """Derive the immutable prepared-generation plan for one request.

        F1 (review af51d74): the plan resolves the endpoint exactly the way
        ``_generate`` will (explicit selection and vision validation)
        and compiles the effective request ONCE — model hooks, effective
        thinking settings, endpoint output caps, and the validated cache
        policy selection.  The live projection encodes THIS request; a
        generation that ends up on a different endpoint re-compiles and
        must report the projection unapplied.  None means the honest cold
        path (no endpoint, or compilation refused).
        """

        if self._native_model_required():
            return None
        if isinstance(self.endpoint_invoker, SemanticRequestInvokerPort):
            # A sidecar's process-bound invoker owns provider compilation;
            # a worker must never prepare a competing wire projection.
            return None
        if self._native_model_required():
            # Strict native preparation is the sole plan authority, even
            # when the authored request eventually fails native validation.
            return None
        try:
            endpoints = self._enabled_endpoints(request)
        except Exception:
            return None
        if not endpoints:
            return None
        endpoint = endpoints[0]
        if self._native_direct_for(endpoint, request):
            # Native generation owns L/R and wire assembly, not a second
            # compatibility projection. Compile once in the owner program.
            return None
        try:
            prepared = self._compile_request(endpoint, request)
        except Exception:
            return None
        capabilities = self._projection_capabilities(
            endpoint, selection=prepared.request.metadata.get("cache_policy_selection"))
        binding = self._projection_binding(endpoint, capabilities=capabilities)
        return LLMPreparedPlan(
            endpoint=prepared.endpoint,
            prepared=prepared,
            binding=binding,
            capabilities=capabilities,
        )

    def retire_projection_sessions(self) -> None:
        """Retire every hosted logical-scope projection owner (F6).

        Soft reset rolls the history authority's session incarnation; the
        hosted projection lineages are retired with it and recreated lazily
        by their next user.  Frozen prefixes must never outlive the history
        they were frozen from.
        """

        for session in self._projection_sessions.values():
            try:
                session.retire()
            except Exception:
                pass
        self._projection_sessions.clear()

    def _projection_capabilities(
        self,
        endpoint: LLMEndpointModel,
        *,
        selection: Any,
    ) -> dict[str, Any]:
        """The validated capability profile for one projection binding."""

        capabilities = thaw_json(
            dict(getattr(endpoint, "capabilities_blob", None) or {})
        )
        if isinstance(selection, Mapping):
            capabilities["prompt_cache"] = thaw_json(dict(selection))
        capabilities[REPLAY_BINDINGS_KEY] = self._replay_bindings(endpoint)
        return capabilities

    def _endpoint_identity_fields(self, endpoint: LLMEndpointModel, *,
                                  adapter_identity: str | None = None,
                                  replay_bindings: tuple[tuple[str, str, str], ...] | None = None) -> dict[str, Any]:
        """R1 (review 95373ef): the endpoint object's OWN configuration.

        Everything here is recomputable from a live endpoint at reuse time.
        Runtime-injected selection (cache-policy generation counters, model-
        hook provenance) is deliberately NOT part of this view — it belongs
        to the binding's display fingerprint, not to the endpoint's
        configuration identity."""

        return {
            "adapter": (self.model_adapters[endpoint.endpoint_id].identity if adapter_identity is None else adapter_identity),
            "endpoint_id": str(endpoint.endpoint_id),
            "model_id": str(endpoint.model_id),
            "wire_shape": str(endpoint.wire_shape),
            "provider": str(endpoint.provider),
            "base_url": str(endpoint.base_url or ""),
            "auth_kind": str(endpoint.auth_kind),
            "credential_ref": str(endpoint.credential_ref or ""),
            "replay_compatible_bindings": (self._replay_bindings(endpoint)
                                           if replay_bindings is None else replay_bindings),
            "context_window": int(getattr(endpoint, "context_window", 0) or 0),
            "max_output_tokens": int(getattr(endpoint, "max_output_tokens", 0) or 0),
            "supports_tools": bool(endpoint.supports_tools),
            "supports_streaming": bool(endpoint.supports_streaming),
            "supports_vision": bool(endpoint.supports_vision),
            "thinking_levels": [
                str(level) for level in (getattr(endpoint, "thinking_levels_blob", None) or ())
            ],
            "default_thinking_level": str(
                getattr(endpoint, "default_thinking_level", "") or ""
            ),
            "declared_spec_revision": str(
                getattr(endpoint, "endpoint_spec_revision", "") or ""
            ).strip(),
            "capabilities_blob": thaw_json(
                dict(getattr(endpoint, "capabilities_blob", None) or {})
            ),
        }

    def _endpoint_config_digest(self, endpoint: LLMEndpointModel, *,
                                adapter_identity: str | None = None,
                                replay_bindings: tuple[tuple[str, str, str], ...] | None = None) -> str:
        """R1: digest over the endpoint's own config, recomputable anywhere.

        This is the reuse admission check for projections and plans: the
        same endpoint id/model/shape does not prove the same validated
        profile, so callers compare THIS digest before trusting a prepared
        binding."""

        if self._native_model_required():
            view = self._native_replay_view
            if view is None:
                raise LLMRequestPreparationError("native model configuration identity unavailable")
            adapter = self.model_adapters[endpoint.endpoint_id].identity if adapter_identity is None else adapter_identity
            return view.configuration(endpoint, adapter, replay_bindings)
        return hashlib.sha256(
            json.dumps(
                self._endpoint_identity_fields(endpoint, adapter_identity=adapter_identity, replay_bindings=replay_bindings),
                sort_keys=True,
                default=str,
            ).encode("utf-8")
        ).hexdigest()

    def _native_boundary_config_digest(self, endpoint) -> str:
        if self._native_model_required():
            return self._endpoint_config_digest(endpoint)
        # Only an exact validated immutable snapshot can reuse the static
        # configuration digest. A live mutable repository row keeps the
        # original recomputable identity at publication/refresh time.
        if type(endpoint) is not LLMEndpointSpec or not endpoint._validated:
            return self._endpoint_config_digest(endpoint)
        adapter_identity = self.model_adapters[endpoint.endpoint_id].identity
        bindings = tuple((shape, ep, model) for shape, ep, model in
                         self._replay_bindings(endpoint))
        exact_facts = type(adapter_identity) is str and all(type(field) is str for row in bindings for field in row)
        if not exact_facts:
            self._native_boundary_configs.pop(endpoint.endpoint_id, None)
            return self._endpoint_config_digest(endpoint)
        cached = self._native_boundary_configs.get(endpoint.endpoint_id)
        if (cached is not None and cached.adapter_identity == adapter_identity and cached.replay_bindings == bindings
                and (cached.spec is endpoint or
                     (same_frozen_config_json(cached.spec.capabilities_blob, endpoint.capabilities_blob)
                      and cached.spec == endpoint))):
            return cached.digest
        # Use the exact facts checked above; do not reread mutable registry
        # or adapter information while constructing a reusable digest.
        digest = self._endpoint_config_digest(endpoint, adapter_identity=adapter_identity, replay_bindings=bindings)
        if not same_frozen_config_json(endpoint.capabilities_blob, endpoint.capabilities_blob):
            self._native_boundary_configs.pop(endpoint.endpoint_id, None)
            return digest
        if endpoint.endpoint_id not in self._native_boundary_configs and len(self._native_boundary_configs) >= 256:
            self._native_boundary_configs.pop(next(iter(self._native_boundary_configs)))
        self._native_boundary_configs[endpoint.endpoint_id] = _NativeBoundaryConfiguration(endpoint, adapter_identity, bindings, digest)
        return digest

    def _projection_binding(
        self,
        endpoint: LLMEndpointModel,
        *,
        capabilities: Mapping[str, Any],
    ) -> EndpointBinding:
        """Strong projection binding (F1): no placeholder identity.

        ``endpoint_spec_revision`` comes from the endpoint when declared and
        otherwise from a digest of the endpoint's own config; the
        continuation policy version is the wire shape's STRUCTURAL contract
        version; the config fingerprint covers endpoint identity, spec
        revision, policy version, and the validated capability profile, so
        any config drift is a new binding (lineage destruction), never an
        in-place mutation.
        """

        identity_fields = {
            **self._endpoint_identity_fields(endpoint),
            "capabilities": thaw_json(dict(capabilities or {})),
        }
        spec_revision = str(
            getattr(endpoint, "endpoint_spec_revision", "") or ""
        ).strip()
        if not spec_revision:
            spec_revision = "spec-" + hashlib.sha256(
                json.dumps(identity_fields, sort_keys=True, default=str)
                .encode("utf-8")
            ).hexdigest()[:16]
        from pal.llm.continuation_policy import contract_for_shape

        contract = contract_for_shape(WireShape(str(endpoint.wire_shape)))
        policy_version = (
            contract.contract_version if contract is not None else "uncontracted"
        )
        fingerprint = hashlib.sha256(
            json.dumps(
                {
                    "identity": identity_fields,
                    "endpoint_spec_revision": spec_revision,
                    "continuation_policy_version": policy_version,
                },
                sort_keys=True,
                default=str,
            ).encode("utf-8")
        ).hexdigest()
        return EndpointBinding(
            endpoint_id=str(endpoint.endpoint_id),
            model_id=str(endpoint.model_id),
            wire_shape=WireShape(str(endpoint.wire_shape)),
            endpoint_spec_revision=spec_revision,
            continuation_policy_version=policy_version,
            config_fingerprint=f"fingerprint-{fingerprint}",
            endpoint_config_digest=self._endpoint_config_digest(endpoint),
            base_url=str(endpoint.base_url), provider_id=str(endpoint.provider),
            route_origin=self.route_identity(endpoint),
        )

    def _binding_is_current(
        self,
        binding: EndpointBinding,
        endpoint: LLMEndpointModel,
    ) -> bool:
        """R1 (review 95373ef): is this binding still the endpoint's config?

        Same endpoint id/model/shape is NOT a validated profile (J1): the
        endpoint's own configuration must still be the one the binding was
        derived from.  The check recomputes the endpoint-config digest from
        the LIVE endpoint; any drift (capabilities, output caps, spec
        revision) makes the caller fall back to a fresh compile (plans) or
        an honest cold send (projections) — never an old effective request
        wearing a refreshed profile.  A refresh that changes nothing but
        the cache-policy generation counter keeps the projection: that
        counter is runtime bookkeeping, not endpoint configuration.
        """

        try:
            current_digest = self._endpoint_config_digest(endpoint)
        except Exception:
            return False
        recorded = str(getattr(binding, "endpoint_config_digest", "") or "")
        if not recorded:
            # Manual/legacy bindings carry no config digest; nothing is
            # recomputable, so the caller's own field-level checks stand
            # (historical behaviour).
            return True
        return current_digest == recorded

    def _plan_is_current(
        self,
        plan: "LLMPreparedPlan",
        endpoint: LLMEndpointModel,
    ) -> bool:
        """R1: a prepared plan may be reused only while its strong binding
        still matches the endpoint's live config; a refreshed or replaced
        profile must re-compile instead of re-sending the old plan's
        effective request."""

        return self._binding_is_current(plan.binding, endpoint)

    def _selection_store(self) -> NativeRuntimeSettingsRepository | None:
        settings = self.settings_repository
        if self._native_model_required() and isinstance(settings, NativeRuntimeSettingsRepository):
            if not settings.owns_selection_settings:
                raise RuntimeError("native selection service unavailable")
            return settings
        return None

    def _accept_selection_receipt(self, receipt: SelectionReceipt,
                                  entries: tuple[EffortDeclaration, ...] = (), *,
                                  commit: bool = False, selection: bool = False) -> dict[str, str]:
        storage, view, rejected, levels = receipt
        # Readback is a detached facade view, including observed settings on
        # partial failures. A dispatch failure has no authoritative view.
        if view is not None:
            self.active_endpoint_id, self._observed_configured_selection, self.think_level = view
            self._selection_loaded = True
        code, sqlite_code, cleanup, applied, _ = storage
        status, extent = SettingsCode(code), SettingsExtent(applied)
        if status is not SettingsCode.OK:
            raise NativeSettingsError(status, sqlite_code, cleanup, extent, selection=selection)
        expected_extent = SettingsExtent.COMMITTED if commit else SettingsExtent.NOT_APPLIED
        if extent is not expected_extent or view is None:
            raise NativeSettingsError(SettingsCode.INVALID, sqlite_code, cleanup, extent)
        if rejected is not None:
            allowed = next((item[2] for item in entries if item[0] == rejected), None)
            raise ValueError(f"endpoint {rejected} declares unsupported thinking levels; allowed: {', '.join(allowed or ())}")
        return dict(levels)

    def _capture_native_selection(self, settings: NativeRuntimeSettingsRepository, *, inventory: bool) -> tuple[dict[str, str], dict[str, Any] | None]:
        from pal.llm.native_model_service import decode_catalogue_cache_snapshot
        code, receipt, allowed, cache = settings.capture_catalogue_settings(self.cache_profile_generation, inventory=inventory)
        status = NativeCatalogCode(code)
        if status is NativeCatalogCode.STALE:
            raise LLMEndpointSpecStaleError("native settings catalogue generation is stale")
        if status is not NativeCatalogCode.OK:
            raise LLMRequestPreparationError(f"native catalogue settings {status.name.lower()}")
        rejected = receipt[2]
        # Only diagnostic facts for a refused declaration cross back.
        entries = ((rejected, (), allowed, ""),) if rejected is not None else ()
        levels = self._accept_selection_receipt(receipt, entries)
        if (cache is not None) != inventory:
            raise LLMRequestPreparationError("native catalogue settings omitted its committed cache snapshot")
        return levels, decode_catalogue_cache_snapshot(cache, self.cache_profile_generation) if cache is not None else None

    def _publish_native_selection(self, endpoint: str, effort: str, *, endpoint_changed: bool) -> bool:
        settings = self._selection_store()
        if settings is None:
            return False
        self._accept_selection_receipt(settings.publish_selection(endpoint, effort, endpoint_changed=endpoint_changed))
        return True

    def _observe_runtime_selection(self) -> None:
        configured = self.settings_repository.get_active_llm_endpoint_id()
        self._observed_configured_selection = configured
        # External settings refresh cannot perform a history handoff. Keep the
        # admitted source model until the idle control path commits a selection.
        if not self._selection_loaded:
            self.active_endpoint_id = configured
            self._selection_loaded = True

    def refresh_runtime_settings(self) -> None:
        previous = self.active_endpoint()
        settings = self._selection_store()
        if settings is not None:
            self._capture_native_selection(settings, inventory=False)
            endpoint = self.active_endpoint()
        else:
            self._observe_runtime_selection()
            endpoint = self.active_endpoint()
            self.think_level = self._effective_thinking_level(endpoint) or ""
        if endpoint is not None and (
            previous is None or previous.endpoint_id != endpoint.endpoint_id
        ):
            activate = getattr(self.endpoint_invoker, "activate_endpoint", None)
            if callable(activate):
                activate(endpoint.endpoint_id)

    def refresh_llm_endpoints(self) -> dict[str, Any]:
        runtime_root = Path(getattr(self.config, "runtime_root", None) or ".")
        invoker = self.endpoint_invoker
        if self._selection_store() is not None and isinstance(invoker, ShapeEndpointInvoker):
            with invoker.selection_observer_scope():
                return self._refresh_native_catalog(invoker, runtime_root)
        return self._refresh_llm_endpoints(runtime_root)

    def _refresh_native_catalog(self, invoker: ShapeEndpointInvoker, runtime_root: Path) -> dict[str, Any]:
        host = invoker.native_model_host
        if host is None:
            raise RuntimeError("native endpoint configuration service unavailable")
        models = ModelHookRegistry.load(runtime_root, native_only=True)
        responses = ProviderResponseHookRegistry.load(runtime_root, defaults=self._response_hook_defaults, native_only=True)
        candidate = self.endpoint_resolver.candidate()
        adapters = self._bind_model_adapters(candidate, models, responses)
        replay_view = self._compile_replay_view(candidate, adapters)
        receipt = host.configure_catalog(self.cache_profile_generation,
                                         self._native_catalogue_inputs(candidate, adapters, models, responses, replay_view=replay_view))
        if receipt.keepalive_cleared:
            invoker.discard_native_keepalive_observation()
        self._require_catalog_receipt(receipt)
        self.endpoint_resolver.publish(candidate)
        self.model_hooks = models
        self.model_adapters = adapters
        self._native_replay_view = replay_view
        self.provider_response_hooks = responses
        self.cache_profile_generation = receipt.generation
        self._native_token_counts.clear()
        self._usage_boundaries.clear()
        self._native_boundary_configs.clear()
        refreshed = invoker.observe_native_catalog(candidate, models, responses)
        self.refresh_runtime_settings()
        primary = self.active_endpoint()
        return {
            "before_count": receipt.before, "enabled_count": receipt.count,
            "added_endpoint_ids": list(receipt.added), "removed_endpoint_ids": list(receipt.removed),
            "configured_active_endpoint_id": self._observed_configured_selection,
            "active_endpoint_id": self.active_endpoint_id,
            "primary_endpoint_id": primary.endpoint_id if primary else None,
            "primary_model_id": primary.model_id if primary else None,
            "model_hook_count": len(models.hooks),
            "provider_response_hook_count": len(responses.hooks),
            "endpoint_response_hook_count": len(responses.endpoint_hooks),
            "credentials_refreshed": refreshed,
        }

    def _refresh_llm_endpoints(self, runtime_root: Path) -> dict[str, Any]:
        native_only = self._native_policy_owner()
        model_hooks = ModelHookRegistry.load(runtime_root, native_only=native_only)
        response_hooks = ProviderResponseHookRegistry.load(
            runtime_root, defaults=self._response_hook_defaults, native_only=native_only,
        )
        before = {endpoint.endpoint_id for endpoint in self.endpoint_resolver.endpoints}
        previous_endpoints = self.endpoint_resolver.endpoints
        candidate = self.endpoint_resolver.candidate()
        # The supported config path performs a semantic handoff and an
        # offline replacement. An external edit must not bypass it by
        # refreshing the same ID while its old route is still resident.
        from pal.llm.effort_updates import effort_route_changed
        previous_by_id = {ep.endpoint_id: ep for ep in previous_endpoints}
        def changed(source, target):
            if self._native_model_required() and not _is_stub_endpoint(source) and not _is_stub_endpoint(target):
                return (self.route_identity(source) != self.route_identity(target)
                        or self._effort_policy_facts(source) != self._effort_policy_facts(target)
                        or not set(source.thinking_levels_blob or ()) <= set(target.thinking_levels_blob or ()))
            return effort_route_changed(source, target)
        if any(ep.endpoint_id in previous_by_id and changed(previous_by_id[ep.endpoint_id], ep)
               for ep in candidate):
            raise ValueError("Replay-affecting endpoint changes require an offline replacement after history handoff")
        adapters = self._bind_model_adapters(candidate, model_hooks, response_hooks)
        replay_view = self._compile_replay_view(candidate, adapters)
        self.endpoint_resolver.publish(candidate)
        refresh_settings = getattr(self.settings_repository, "refresh", None)
        if callable(refresh_settings):
            refresh_settings()
        self.model_hooks = model_hooks
        self.model_adapters = adapters
        self._native_replay_view = replay_view
        self._native_token_counts.clear()
        self._usage_boundaries.clear()
        self._native_boundary_configs.clear()
        if isinstance(self.endpoint_invoker, ModelAdapterInvokerPort):
            self.endpoint_invoker.configure_model_hooks(model_hooks)
        self.provider_response_hooks = response_hooks
        self.cache_profile_generation += 1
        refresh_credentials = getattr(
            self.endpoint_invoker,
            "refresh_credentials",
            None,
        )
        credentials_refreshed = bool(
            refresh_credentials()
            if callable(refresh_credentials)
            else False
        )
        managed = self._managed_invoker()
        if managed is not None:
            managed.configure_response_hooks(response_hooks)
            managed.prepare_endpoints(self.endpoint_resolver.endpoints)
        self.refresh_runtime_settings()
        after = {endpoint.endpoint_id for endpoint in self.endpoint_resolver.endpoints}
        primary = self.active_endpoint()
        return {
            "before_count": len(before),
            "enabled_count": len(after),
            "added_endpoint_ids": sorted(after - before),
            "removed_endpoint_ids": sorted(before - after),
            "configured_active_endpoint_id": self.settings_repository.get_active_llm_endpoint_id(),
            "active_endpoint_id": self.active_endpoint_id,
            "primary_endpoint_id": primary.endpoint_id if primary else None,
            "primary_model_id": primary.model_id if primary else None,
            "model_hook_count": len(self.model_hooks.hooks),
            "provider_response_hook_count": len(self.provider_response_hooks.hooks),
            "endpoint_response_hook_count": len(self.provider_response_hooks.endpoint_hooks),
            "credentials_refreshed": credentials_refreshed,
        }

    def user_selected(self, endpoint_id: str) -> str | None:
        """Explicit user intent; only the endpoint access owner interprets it."""
        endpoint = self._endpoint_by_id(endpoint_id)
        invoker = self._managed_invoker()
        if endpoint is not None and invoker is not None:
            return invoker.user_selected(endpoint)
        return None

    def resume_subscription(self, endpoint_id: str) -> None:
        """Legacy explicit user action spelling."""
        self.user_selected(endpoint_id)

    def set_active_endpoint(self, endpoint_id: str) -> str:
        normalized = str(endpoint_id or "").strip()
        if not any(endpoint.endpoint_id == normalized for endpoint in self.endpoint_resolver.endpoints):
            raise ValueError(f"unknown enabled LLM endpoint: {normalized}")
        self.settings_repository.set_active_llm_endpoint_id(normalized)
        if self.active_endpoint_id != normalized:
            self.clear_keepalive()
            self._usage_boundaries.clear()
        if not self._publish_native_selection(normalized, self.think_level, endpoint_changed=True):
            self.active_endpoint_id = normalized
            self._observed_configured_selection = normalized
        effective = self._effective_thinking_level(self.active_endpoint()) or ""
        if not self._publish_native_selection(normalized, effective, endpoint_changed=False):
            self.think_level = effective
        activate = getattr(self.endpoint_invoker, "activate_endpoint", None)
        if callable(activate):
            activate(normalized)
        return normalized

    def apply_model_selection(self, endpoint_id: str, think_level: str) -> None:
        """Commit the control plane's validated selection as one settings write."""
        endpoint = self._endpoint_by_id(endpoint_id)
        if endpoint is None:
            raise ValueError("Model endpoint or thinking level is no longer available.")
        if self._selection_store() is not None:
            # The native terminal command checks the exact catalogue level
            # before any access/retirement effect.
            self._apply_native_model_selection(endpoint, think_level)
            return
        if think_level not in self._thinking_levels(endpoint):
            raise ValueError("Model endpoint or thinking level is no longer available.")
        if self._native_model_required() and (
            not _is_stub_endpoint(endpoint) or isinstance(self.settings_repository, NativeRuntimeSettingsRepository)
        ):
            self._apply_native_model_selection(endpoint, think_level)
            return
        previous, previous_think = self.active_endpoint_id, self.think_level
        observed = self._observed_configured_selection
        try:
            with self.settings_repository.selection_transaction():
                if self.settings_repository.get_active_llm_endpoint_id() != observed:
                    raise ValueError("Active model configuration changed during selection.")
                self.set_think_level(think_level, endpoint_id=endpoint_id)
                self.set_active_endpoint(endpoint_id)
                self.user_selected(endpoint_id)
        except Exception:
            self.active_endpoint_id, self.think_level = previous, previous_think
            self._observed_configured_selection = observed
            activate = getattr(self.endpoint_invoker, "activate_endpoint", None)
            if previous and callable(activate):
                with suppress(Exception):
                    activate(previous)
            raise

    def _require_selection_transaction(self, receipt: NativeSelectionTransaction) -> None:
        if receipt.setting[1] is not None or receipt.code is NativeSelectionCode.STORAGE:
            self._accept_selection_receipt(receipt.setting, commit=receipt.settings_committed, selection=True)
        if receipt.code is NativeSelectionCode.OK:
            return
        if receipt.failure is not None:
            raise NativeModelError(receipt.failure)
        if receipt.code is NativeSelectionCode.CONFLICT:
            raise ValueError("Active model or endpoint configuration changed during selection.")
        if receipt.code is NativeSelectionCode.INVALID and not (receipt.access_settled or receipt.transport_retired or receipt.settings_committed):
            raise ValueError("Model endpoint or thinking level is no longer available.")
        raise RuntimeError(f"native model selection {receipt.code.name.lower()}")

    def _apply_native_owned_selection(self, endpoint: LLMEndpointModel, think_level: str,
                                      invoker: ShapeEndpointInvoker) -> None:
        from pal.foundation.diagnostics import exception_reason
        target = endpoint.endpoint_id
        receipt = invoker.commit_native_selection(endpoint, self._observed_configured_selection,
                    think_level, self._endpoint_config_digest(endpoint), self.cache_profile_generation)
        # Native owns the complete transaction. The observer may discard local
        # presentation/cache state, but cannot authorize or undo a commit.
        def observe() -> None:
            if receipt.keepalive_cleared or receipt.transport_retired:
                invoker.observe_native_selection(keepalive_cleared=receipt.keepalive_cleared,
                    transport_retired=receipt.transport_retired, endpoint_id=target)
        try:
            if receipt.settings_committed:
                self._usage_boundaries.clear()
            try:
                self._require_selection_transaction(receipt)
            except Exception as primary:
                try:
                    observe()
                except Exception as observer_error:
                    primary.add_note(f"selection observer failed: {exception_reason(observer_error)}")
                raise
            observe()
            if receipt.ticket or not receipt.access_settled or not receipt.transport_retired or not receipt.settings_committed or not receipt.published:
                raise RuntimeError("native model selection terminal receipt incomplete")
        except Exception as exc:
            settings_unknown = isinstance(exc, NativeSettingsError) and exc.extent is SettingsExtent.UNKNOWN
            extent = "unknown" if settings_unknown else ("committed" if receipt.settings_committed else "not_applied")
            if receipt.access_rearmed or receipt.transport_retired or receipt.settings_committed or settings_unknown:
                raise RuntimeError(
                    f"{exception_reason(exc)}; access rearmed={receipt.access_rearmed}; "
                    f"transport retired={receipt.transport_retired}; settings committed={receipt.settings_committed}; "
                    f"settings extent={extent}") from exc
            raise

    def _apply_native_model_selection(self, endpoint: LLMEndpointModel, think_level: str) -> None:
        from pal.llm.native_selection_commit import SelectionEffect
        from pal.foundation.diagnostics import exception_reason

        invoker = self.endpoint_invoker
        assert isinstance(invoker, ShapeEndpointInvoker)
        host = invoker.native_model_host
        if host is None:
            raise RuntimeError("native model selection owner unavailable")
        native_settings = self._selection_store()
        if native_settings is not None:
            native_settings.require_direct_selection()
            with invoker.selection_observer_scope():
                self._apply_native_owned_selection(endpoint, think_level, invoker)
            return
        target = endpoint.endpoint_id
        observed = self._observed_configured_selection
        digest = self._endpoint_config_digest(endpoint)
        ledger = host.selection_commit(observed, target, think_level, digest, self.cache_profile_generation)
        storage_committed = False
        publication_attempted = False

        def publish_local() -> None:
            nonlocal publication_attempted
            publication_attempted = True
            # Native durable selection has already installed its view.
            # Only the explicit legacy settings fixture needs publication.
            if self._selection_store() is None:
                self.active_endpoint_id = target
                self._observed_configured_selection = target
                self.think_level = think_level
            self._usage_boundaries.clear()

        try:
            # Avoid even a local access effect if the selection is already stale.
            if self.settings_repository.get_active_llm_endpoint_id() != observed:
                raise ValueError("Active model configuration changed during selection.")
            ledger.access(invoker.user_selected(endpoint))
            self.clear_keepalive()
            invoker.activate_endpoint(target)
            ledger.settle(SelectionEffect.RETIRED)
            # Storage is only an effect. No process-visible active setting is
            # changed until the native authorization and durable CAS settle.
            with self.settings_repository.selection_transaction():
                actual = self._endpoint_by_id(target)
                ledger.authorize(self.settings_repository.get_active_llm_endpoint_id(),
                                 self._endpoint_config_digest(actual) if actual is not None else "",
                                 self.cache_profile_generation)
                self.settings_repository.set_think_level(target, think_level)
                self.settings_repository.set_active_llm_endpoint_id(target)
            storage_committed = True
            ledger.settle(SelectionEffect.SETTINGS_COMMITTED)
            publish_local()
            ledger.settle(SelectionEffect.PUBLISHED)
        except Exception as exc:
            # A committed DB write cannot be undone by a later receipt failure.
            publication_failure = ""
            if storage_committed and not publication_attempted:
                try:
                    publish_local()
                except Exception as publication_error:
                    publication_failure = f"; publication failed: {exception_reason(publication_error)}"
            settings_unknown = isinstance(exc, NativeSettingsError) and exc.extent is SettingsExtent.UNKNOWN
            settings_extent = "unknown" if settings_unknown else ("committed" if storage_committed else "not_applied")
            try:
                partial = ledger.settle(SelectionEffect.FAIL)
            except Exception as ledger_error:
                raise RuntimeError(
                    f"Model selection failed: {exception_reason(exc)}; "
                    f"settings committed={storage_committed}; settings extent={settings_extent}; terminal receipt unavailable: {exception_reason(ledger_error)}{publication_failure}"
                ) from exc
            if partial.access_rearmed or partial.transport_retired or storage_committed or settings_unknown:
                raise RuntimeError(
                    f"{exception_reason(exc)}; access rearmed={partial.access_rearmed}; "
                    f"transport retired={partial.transport_retired}; settings committed={storage_committed}; settings extent={settings_extent}{publication_failure}"
                ) from exc
            raise

    def supports_native_switch_advice(self, endpoint_id: str) -> bool:
        endpoint = self._endpoint_by_id(endpoint_id)
        if endpoint is None:
            return False
        host = self._native_budget_host(endpoint)
        if host is None or not host.owns_switch_assessment:
            return False
        hook = self.model_adapters[endpoint_id].hook
        return not (hook.adjust_messages or hook.adjust_tools or hook.developer_instructions)

    def _native_switch_advice(self, endpoint: LLMEndpointModel, capture: NativeSwitchPrompt) -> ModelSwitchAdvice | None:
        from pal.llm.ir import PromptRegionIR
        fixed = capture.fixed
        if (not self.supports_native_switch_advice(endpoint.endpoint_id) or self._boundary_scope(fixed)
                or fixed.native_history_projection is not None
                or any(m.prompt_region == PromptRegionIR.SETTLED_HISTORY for m in fixed.messages)):
            return None
        if self._native_model_required():
            invoker = self.endpoint_invoker
            assert isinstance(invoker, ShapeEndpointInvoker)
            if self._selection_store() is None:
                reason = invoker.native_model_route(endpoint, self._native_route_request(endpoint, fixed), check_semantics=False)
                if reason is not NativeRouteReason.DIRECT:
                    raise LLMRequestPreparationError(f"native-only request route is not admitted ({reason.value})")
            host = invoker.native_model_host
        else:
            host = self._native_budget_host(endpoint, fixed)
        if host is None:
            return None
        request = capture.budget_request()
        settings = self._selection_store()
        if settings is not None:
            return self._catalogue_switch_advice(LLMEndpointSpec.from_value(endpoint), capture, request, host, settings)
        # Advice never sends. A history binding refusal is the answer to this
        # read-only query, not a reason to materialize an incompatible L.
        prepared = self._compile_request(endpoint, request, check_replay=False, switch_advice_host=host)
        if prepared.request.messages is not request.messages:
            raise LLMRequestPreparationError("Model hook changed an admitted native switch projection")
        if prepared.native_replay_guard is not None:
            guard = replace(prepared.native_replay_guard, check_route=True, check_payload=False, catalogue_history=True)
        else:
            bindings = prepared.request.metadata[REPLAY_BINDINGS_KEY]
            effort_updates = None
            history_admission = None
            if self._native_model_required() and isinstance(self.endpoint_invoker, ShapeEndpointInvoker):
                policy = self.endpoint_invoker.model_binding_policy(endpoint, prepared.request.metadata, observe_cold=True)
                effort_updates = bool(policy.wire_options.get("effort_updates"))
                history_admission = self.endpoint_invoker.native_history_admission(endpoint, policy)
            guard = without_replay_payload(self._native_replay_policy(endpoint, bindings, check_replay=True, host=host,
                                                                     effort_updates=effort_updates, history_admission=history_admission))
        source = self.active_endpoint()
        base = replace(prepared.request, messages=fixed.messages, native_history_projection=None)
        try:
            assessment = host.assess_switch_advice(
                endpoint.endpoint_id, prepared.request, base, guard=guard,
                source_model=source.model_id if source is not None else None, target_model=endpoint.model_id,
                handoff=capture.history.handoff,
                incompatible=capture.history.unbound_opaque or prepared.switch_history_incompatible,
                budget_compact=prepared.compact_required, target_budget=prepared.target_input_budget,
                reserved_output=prepared.request.policy.max_output_tokens,
            )
        except NativeSwitchAdviceError as exc:
            if exc.stage is not SwitchAssessmentStage.HISTORY and exc.code not in (BudgetCode.HISTORY_FEATURE, BudgetCode.REQUEST_FEATURE):
                raise
            translated = self._native_budget_failure(exc)
            if translated is exc:
                raise
            raise translated from exc
        return ModelSwitchAdvice(assessment.compact_required, assessment.history_budget, assessment.reserved_output)

    def _catalogue_switch_advice(self, endpoint: LLMEndpointSpec, capture: NativeSwitchPrompt | None, request: LLMRequestIR,
                                 host: NativeModelHost, settings: NativeRuntimeSettingsRepository) -> ModelSwitchAdvice:
        from pal.llm.prompt_cache import CacheProfileError
        invoker = self.endpoint_invoker
        assert isinstance(invoker, ShapeEndpointInvoker)
        snapshot = request.metadata.get("cache_policy_snapshot")
        if snapshot is None:
            snapshot = self.cache_policy_snapshot()
        selection = snapshot.get(str(endpoint.endpoint_id))
        expected = (endpoint.model_id, endpoint.provider, endpoint.wire_shape, endpoint.base_url)
        if selection is None or tuple(selection.get(key) for key in ("model_id", "provider", "wire_shape", "base_url")) != expected:
            raise CacheProfileError("endpoint identity changed after turn cache-policy snapshot")
        authored = replace(request, model_hint=endpoint.model_id,
                           metadata={**dict(request.metadata), "cache_policy_selection": dict(selection["policy"])})
        binding = invoker.model_binding_policy(endpoint, authored.metadata)
        fields, effective = self._catalogue_policy_fields(endpoint, authored.policy, request, settings, check_replay=False)
        fixed = replace(authored, messages=capture.fixed.messages, native_history_projection=None) if capture is not None else None
        limits = NativeCatalogueBudgetLimits(self.safety_margin_tokens, False,
            authored.metadata.get("purpose") == "memory_compaction_engine" and bool(authored.metadata.get("compaction_policy")))
        try:
            decision, assessment = host.assess_catalogue_switch(endpoint.endpoint_id, self._native_boundary_config_digest(endpoint),
                self.cache_profile_generation, authored, fixed, fields, limits,
                handoff=capture.history.handoff if capture is not None else False,
                incompatible=capture.history.unbound_opaque if capture is not None else False,
                effort_updates=bool(binding.wire_options.get("effort_updates")))
            self._decode_policy_decision(endpoint, authored.policy, decision, effective)
        except NativeBudgetError as exc:
            if isinstance(exc, NativeSwitchAdviceError) and exc.stage is SwitchAssessmentStage.FIXED and exc.code not in (BudgetCode.HISTORY_FEATURE, BudgetCode.REQUEST_FEATURE):
                raise
            translated = self._native_budget_failure(exc)
            if translated is exc:
                raise
            raise translated from exc
        if assessment is None:
            raise LLMRequestPreparationError("native catalogue switch omitted its assessment")
        return ModelSwitchAdvice(assessment.compact_required, assessment.history_budget, assessment.reserved_output)

    def model_switch_advice(self, endpoint_id: str, request: LLMRequestIR | NativeSwitchPrompt) -> ModelSwitchAdvice:
        """Read-only compatibility and capacity check; never sends a request."""
        endpoint = self._endpoint_by_id(endpoint_id)
        if endpoint is None:
            raise ValueError("Target model endpoint is unavailable.")
        if isinstance(request, NativeSwitchPrompt):
            native = self._native_switch_advice(endpoint, request)
            if native is not None:
                return native
            if self._native_model_required() and not _is_stub_endpoint(endpoint):
                raise LLMRequestPreparationError("native-only model switch history advice is unavailable")
            request = request.compatibility_request()
        settings = self._selection_store()
        if settings is not None:
            if request.native_history_projection is not None:
                raise LLMRequestPreparationError("native switch advice requires captured control history for a projected request")
            invoker = self.endpoint_invoker
            assert isinstance(invoker, ShapeEndpointInvoker)
            host = invoker.native_model_host
            if host is None:
                raise LLMRequestPreparationError("native catalogue switch owner unavailable")
            return self._catalogue_switch_advice(LLMEndpointSpec.from_value(endpoint), None, request, host, settings)
        from pal.llm.replay_acceptance import has_opaque_continuation
        from pal.llm.ir import PromptRegionIR
        prepared = self._compile_request(endpoint, request, check_replay=False)
        capabilities = {REPLAY_BINDINGS_KEY: prepared.request.metadata[REPLAY_BINDINGS_KEY]}
        incompatible = any(
            has_opaque_continuation(message) and (
                message.replay is None or (is_native_window(message) and
                    message.replay.payload[NATIVE_WINDOW_KEY]["origin"] != self.route_identity(endpoint)) or not accepts_replay(
                    message.replay, wire_shape=WireShape(endpoint.wire_shape),
                    endpoint_id=endpoint.endpoint_id, model_id=endpoint.model_id,
                    capabilities=capabilities,
                )
            ) for message in (*request.messages, *prepared.request.messages)
        )
        from pal.llm.effort_updates import incompatible_effort_update
        facts = self._endpoint_facts(preferred_endpoint_id=endpoint_id)
        incompatible = incompatible or any(incompatible_effort_update(m, facts) for m in request.messages)
        source = self.active_endpoint()
        cross_model = source is not None and source.model_id != endpoint.model_id and any(
            m.prompt_region == PromptRegionIR.SETTLED_HISTORY
            and (is_native_window(m) or m.semantic_kind not in {"conversation_continuity", "runtime_context_summary"})
            for m in request.messages)
        base = replace(prepared.request, messages=tuple(
            m for m in prepared.request.messages if m.prompt_region != PromptRegionIR.SETTLED_HISTORY
        ), native_history_projection=None)
        if (host := self._native_budget_host(endpoint, base)) is not None:
            base_tokens = max(1, host.measure_budget(endpoint.endpoint_id, "", "", base).estimate)
        else:
            base_tokens = _estimate_request_tokens(base)
        target = prepared.target_input_budget
        if target > 0 and base_tokens >= target:
            raise ValueError("The target model cannot fit Pal's fixed prompt and tools; Compact cannot help.")
        return ModelSwitchAdvice(
            compact_required=cross_model or incompatible or prepared.compact_required,
            target_input_budget=max(0, target - base_tokens) if target else 0,
            reserved_output_tokens=prepared.request.policy.max_output_tokens,
        )

    def close(self) -> None:
        close = getattr(self.endpoint_invoker, "close", None)
        if callable(close):
            close()

    def _effort_policy_facts(self, endpoint: LLMEndpointModel) -> dict[str, Any]:
        if self._native_model_required() and not _is_stub_endpoint(endpoint):
            assert isinstance(self.endpoint_invoker, ShapeEndpointInvoker)
            strategy = self.model_adapters[endpoint.endpoint_id].native_policy
            if strategy is None:
                raise LLMTransportError("native endpoint omitted its bound policy")
            return {"supports_effort_updates": strategy.supports_effort_updates,
                    "effort_append_from": dict(strategy.effort_append_from)}
        from pal.llm.cache_capabilities import supports_effort_updates
        return {"supports_effort_updates": supports_effort_updates(
            endpoint.wire_shape, endpoint.model_id, endpoint.base_url, endpoint.capabilities_blob)}

    def _catalogue_effort_rows(self, settings: NativeRuntimeSettingsRepository, endpoint_id: str | None,
                               *, inventory: bool) -> tuple[tuple[str, str, tuple[str, ...], str | None, bool], ...]:
        preferred = str(endpoint_id).strip() if endpoint_id else None
        code, storage, rows, rejected, allowed = settings.read_catalogue_effort(
            self.cache_profile_generation, preferred, inventory=inventory)
        status = NativeCatalogCode(code)
        if status is NativeCatalogCode.STALE:
            raise LLMEndpointSpecStaleError("native effort catalogue generation is stale")
        if status is not NativeCatalogCode.OK:
            raise LLMRequestPreparationError(f"native catalogue effort read {status.name.lower()}")
        storage_code, sqlite_code, cleanup, applied, _ = storage
        extent = SettingsExtent(applied)
        if storage_code != SettingsCode.OK:
            raise NativeSettingsError(SettingsCode(storage_code), sqlite_code, cleanup, extent)
        if extent is not SettingsExtent.NOT_APPLIED:
            raise NativeSettingsError(SettingsCode.INVALID, sqlite_code, cleanup, extent)
        if rejected is not None:
            raise ValueError(f"endpoint {rejected} declares unsupported thinking levels; allowed: {', '.join(allowed)}")
        return rows

    def thinking_status(self, endpoint_id: str | None = None) -> dict[str, Any]:
        settings = self._selection_store()
        if settings is not None and not settings.has_staged_settings:
            entries = self._catalogue_effort_rows(settings, endpoint_id, inventory=False)
            if not entries:
                return {"available": False, "endpoint_id": None, "model_id": None, "current": None, "choices": []}
            if len(entries) != 1:
                raise LLMRequestPreparationError("native catalogue effort status returned multiple rows")
            endpoint, model, levels, effective, updates = entries[0]
            return {"effort_update_mode": "append" if updates else "compact",
                    "available": bool(levels), "endpoint_id": endpoint, "model_id": model, "current": effective,
                    "choices": [{"id": level, "label": level.replace("xhigh", "extra high").title()} for level in levels]}
        endpoint = self._endpoint_by_id(endpoint_id) if endpoint_id else self.active_endpoint()
        if endpoint is None:
            return {"available": False, "endpoint_id": None, "model_id": None, "current": None, "choices": []}
        levels = self._thinking_levels(endpoint)
        return {
            "effort_update_mode": "append" if self._effort_policy_facts(endpoint)["supports_effort_updates"] else "compact",
            "available": bool(levels),
            "endpoint_id": endpoint.endpoint_id,
            "model_id": endpoint.model_id,
            "current": self._effective_thinking_level(endpoint, persist=False),
            "choices": [{"id": level, "label": level.replace("xhigh", "extra high").title()} for level in levels],
        }

    def _native_effort_batch_snapshot(
        self, settings: EffortBatchPort,
        *, active_first: str | None = None,
    ) -> dict[str, str]:
        endpoints = self.endpoint_resolver.enabled()
        # Resolve the active model first, as the former separate refresh did.
        # The returned snapshot retains the catalogue's original order.
        ordered = (sorted(endpoints, key=lambda endpoint: endpoint.endpoint_id != active_first)
                   if active_first is not None else endpoints)
        entries: tuple[EffortDeclaration, ...] = tuple(
            self._effort_declaration(endpoint) for endpoint in ordered)
        decisions = settings.resolve_model_effort_batch(entries, persist=True)
        levels = {}
        for entry, (code, effective, _) in zip(entries, decisions):
            endpoint_id, _, allowed, _ = entry
            if code != 0:
                raise ValueError(f"endpoint {endpoint_id} declares unsupported thinking levels; allowed: {', '.join(allowed or ())}")
            if effective is not None:
                levels[endpoint_id] = effective
        if len(decisions) != len(entries):
            raise RuntimeError("native effort snapshot omitted a setting")
        return {endpoint.endpoint_id: levels[endpoint.endpoint_id]
                for endpoint in endpoints if endpoint.endpoint_id in levels}

    def thinking_levels_snapshot(self) -> dict[str, str]:
        catalogue = self._selection_store()
        if catalogue is not None and not catalogue.has_staged_settings:
            return {endpoint: effective for endpoint, _, _, effective, _ in
                    self._catalogue_effort_rows(catalogue, None, inventory=True) if effective is not None}
        if self.role_effort_store is not None:
            return self._native_effort_batch_snapshot(self.role_effort_store)
        settings = self.settings_repository
        if (self._native_model_required() and isinstance(settings, NativeRuntimeSettingsRepository)
                and settings.owns_effort_batch):
            return self._native_effort_batch_snapshot(settings)
        return {
            endpoint.endpoint_id: level
            for endpoint in self.endpoint_resolver.enabled()
            if (level := self._effective_thinking_level(endpoint)) is not None
        }

    def set_think_level(self, value: str, *, endpoint_id: str | None = None) -> str:
        normalized = str(value or "").strip().lower()
        settings = self._selection_store()
        if settings is not None:
            preferred = str(endpoint_id).strip() if endpoint_id else None
            if preferred == "":
                raise ValueError("no enabled LLM endpoint is available")
            code, endpoint, choices, receipt = settings.write_catalogue_effort(self.cache_profile_generation, preferred, normalized)
            status = NativeCatalogCode(code)
            if status is NativeCatalogCode.INVALID:
                if endpoint is None:
                    raise ValueError("no enabled LLM endpoint is available")
                raise ValueError(f"invalid think level for {endpoint}; available: {', '.join(choices)}")
            if status is NativeCatalogCode.STALE:
                raise LLMEndpointSpecStaleError("native effort catalogue generation is stale")
            if status is not NativeCatalogCode.OK:
                raise RuntimeError(f"native catalogue effort {status.name.lower()}")
            self._accept_selection_receipt(receipt, commit=True)
            return normalized
        endpoint = self._endpoint_by_id(endpoint_id) if endpoint_id else self.active_endpoint()
        if endpoint is None:
            raise ValueError("no enabled LLM endpoint is available")
        levels = self._thinking_levels(endpoint)
        if normalized not in levels:
            raise ValueError(f"invalid think level for {endpoint.endpoint_id}; available: {', '.join(levels)}")
        # Consult the selected model image before publishing the setting.
        # This is a cold policy lookup; it performs no generation/auth I/O.
        self._effort_policy_facts(endpoint)
        self.settings_repository.set_think_level(endpoint.endpoint_id, normalized)
        if endpoint.endpoint_id == self.active_endpoint_id:
            self.think_level = normalized
        return normalized

    def _preflight_endpoint(self, request: LLMPreflightRequest) -> LLMEndpointModel:
        self.refresh_runtime_settings()
        endpoints = self._enabled_endpoints(request.request)
        endpoint = endpoints[0] if endpoints else None
        if endpoint is None:
            raise LLMEndpointInvocationError("Selected LLM endpoint is unavailable or not configured. Select one with /model.")
        return endpoint

    @staticmethod
    def _preflight_advice(prepared: PreparedLLMRequest) -> LLMPreflightAdvice:
        return LLMPreflightAdvice(
            status=(
                LLMPreflightStatus.COMPACT_REQUIRED
                if prepared.compact_required
                else LLMPreflightStatus.READY
            ),
            active_model=prepared.endpoint.model_id,
            fallback_chain=[],
            target_input_budget=prepared.target_input_budget,
            reserved_output_tokens=(prepared.native_budget_advice.reserved_output if prepared.native_budget_advice is not None
                                    else prepared.request.policy.max_output_tokens),
            breakdown={
                **(prepared.budget_details or {}),
                "estimated_input_tokens": prepared.estimated_input_tokens,
                "target_input_budget": prepared.target_input_budget,
            },
        )

    def _preflight_response(self, request: LLMPreflightRequest, *, stream_control: LLMStreamControl | None = None) -> LLMPreflightAdvice:
        endpoint = self._preflight_endpoint(request)
        invoker = self.endpoint_invoker
        if isinstance(invoker, SemanticGenerationInvokerPort) and invoker.owns_logical_generation:
            return invoker.preflight_request(endpoint, request.request, stream_control=stream_control)
        return self._preflight_advice(self._compile_request(endpoint, request.request, stream_control=stream_control))

    async def preflight(self, request: LLMPreflightRequest) -> LLMPreflightAdvice:
        endpoint = self._preflight_endpoint(request)
        invoker = self.endpoint_invoker
        if isinstance(invoker, SemanticGenerationInvokerPort) and invoker.owns_logical_generation:
            control = LLMStreamControl()
            portable = self._portable_worker_request(request.request)
            return await self._await_native_job(lambda: invoker.preflight_request(endpoint, portable, stream_control=control), control)
        if self._native_model_required() or self._native_direct_for(endpoint, request.request):
            prepared = await _run_native_async(self._compile_request_program(
                endpoint, request.request, stream_control=LLMStreamControl(), poll_native=True,
            ))
        elif self.model_adapters[endpoint.endpoint_id].input_counter:
            control = LLMStreamControl()
            portable = self._portable_worker_request(request.request)
            prepared = await self._await_native_job(
                lambda: self._compile_request(endpoint, portable, stream_control=control), control,
            )
        else:
            prepared = self._compile_request(endpoint, request.request)
        return self._preflight_advice(prepared)

    def metadata(self, *, preferred_endpoint_id: str | None = None, preferred_endpoint_source: str | None = None) -> LLMMetadata:
        return LLMMetadata(**self._endpoint_facts(preferred_endpoint_id=preferred_endpoint_id,
            preferred_endpoint_source=preferred_endpoint_source))

    @staticmethod
    def _portable_instruction_facts(endpoint) -> dict[str, bool]:
        from pal.llm.cache_capabilities import supports_request_instructions, supports_response_instructions, supports_suffix_instructions, supports_turn_scoped_instructions, supports_interaction_instructions
        return {
            "supports_request_instructions": supports_request_instructions(endpoint.wire_shape, endpoint.model_id, endpoint.base_url, endpoint.capabilities_blob),
            "supports_response_instructions": supports_response_instructions(endpoint.wire_shape, endpoint.capabilities_blob),
            "supports_suffix_instructions": endpoint.capabilities_blob.get("request_instruction_mode") != "chronological" and supports_suffix_instructions(endpoint.wire_shape, endpoint.model_id, endpoint.base_url, endpoint.capabilities_blob),
            "supports_turn_scoped_instructions": supports_turn_scoped_instructions(endpoint.wire_shape, endpoint.model_id, endpoint.base_url, endpoint.capabilities_blob),
            "supports_interaction_instructions": supports_interaction_instructions(endpoint.wire_shape, endpoint.model_id, endpoint.base_url, endpoint.capabilities_blob),
        }

    def _endpoint_facts(
        self,
        *,
        preferred_endpoint_id: str | None = None,
        preferred_endpoint_source: str | None = None,
    ) -> dict[str, Any]:
        native_facts = None
        if self._selection_store() is not None:
            invoker = self.endpoint_invoker
            assert isinstance(invoker, ShapeEndpointInvoker)
            host = invoker.native_model_host
            if host is None:
                raise LLMRequestPreparationError("native committed model metadata unavailable")
            preferred = str(preferred_endpoint_id).strip() if preferred_endpoint_id else None
            if preferred == "":
                selected, endpoint = None, None
            else:
                try:
                    selected, native_facts = host.read_catalogue_metadata(self.cache_profile_generation, preferred)
                except NativeBudgetError as exc:
                    if exc.code is BudgetCode.STALE_CATALOG:
                        raise LLMEndpointSpecStaleError(exc.diagnostic) from exc
                    raise LLMRequestPreparationError(exc.diagnostic) from exc
                if native_facts is not None:
                    return native_facts
                endpoint = None
        else:
            endpoints = self._enabled_endpoints_for_preference(
                preferred_endpoint_id=preferred_endpoint_id,
                preferred_endpoint_source=preferred_endpoint_source,
            )
            selected = self.active_endpoint_id
            endpoint = endpoints[0] if endpoints else None
        if endpoint is None:
            return {
                "endpoint_id": str(preferred_endpoint_id or selected or "") or None,
                "model_id": None,
                "wire_shape": None,
                "context_window": None,
                "max_output_tokens": None,
                "supports_streaming": False,
                "supports_tools": False,
                "supports_vision": False,
                "input_modalities": [],
                "output_modalities": [],
                "capabilities": {},
                "thinking_levels": [],
                "default_thinking_level": None,
            }
        policy_facts: dict[str, Any]
        if self._native_model_required() and not _is_stub_endpoint(endpoint):
            # The same selected assembly that admits the codec options is
            # authoritative for the public prompt capability facts.
            assert isinstance(self.endpoint_invoker, ShapeEndpointInvoker)
            policy = self.model_adapters[endpoint.endpoint_id].native_policy
            if policy is None or policy.cold is None:
                raise LLMTransportError("native endpoint omitted its cold policy")
            upper_limit = policy.cold.recovery[1] or None
            policy_facts = {
                "supports_effort_updates": policy.supports_effort_updates,
                "effort_append_from": dict(policy.effort_append_from),
                **policy.instruction_facts(endpoint.wire_shape),
            }
        else:
            upper_limit = endpoint_output_upper_limit(endpoint)
            policy_facts = {**self._effort_policy_facts(endpoint), **self._portable_instruction_facts(endpoint)}
        return {
            "route_origin": self.route_identity(endpoint),
            **policy_facts,
            "endpoint_id": endpoint.endpoint_id,
            "model_id": endpoint.model_id,
            "wire_shape": endpoint.wire_shape,
            "context_window": endpoint.context_window,
            "max_output_tokens": endpoint.max_output_tokens,
            "max_output_tokens_upper_limit": upper_limit,
            "supports_streaming": bool(endpoint.supports_streaming),
            "supports_tools": bool(endpoint.supports_tools),
            "supports_vision": bool(endpoint.supports_vision),
            "input_modalities": list(endpoint.input_modalities_blob or ()),
            "output_modalities": list(endpoint.output_modalities_blob or ()),
            "capabilities": {
                **dict(endpoint.capabilities_blob or {}),
                **({"_pal_native_direct_projection": True}
                   if self._native_direct_for(endpoint) else {}),
            },
            "replay_compatible_bindings": self._replay_bindings(endpoint),
            "thinking_levels": list(endpoint.thinking_levels_blob or ()),
            "default_thinking_level": endpoint.default_thinking_level,
        }

    def snapshot_turn_settings(self) -> LLMTurnSettings:
        settings = self._selection_store()
        if settings is not None:
            levels, cache = self._capture_native_selection(settings, inventory=True)
            if cache is None:
                raise LLMRequestPreparationError("native committed turn settings unavailable")
            return LLMTurnSettings(thinking_levels=levels, cache_policy=cache)
        self.refresh_runtime_settings()
        return LLMTurnSettings(thinking_levels=self.thinking_levels_snapshot(), cache_policy=self.cache_policy_snapshot())

    def _catalogue_output(self, preferred_endpoint_id: str | None, requested: int | None) -> tuple[int | None, int]:
        invoker = self.endpoint_invoker
        assert isinstance(invoker, ShapeEndpointInvoker)
        host = invoker.native_model_host
        if host is None:
            raise LLMRequestPreparationError("native catalogue output owner unavailable")
        invalid_requested = requested is not None and requested < 1
        preferred = str(preferred_endpoint_id).strip() if preferred_endpoint_id else None
        ceiling = (1 << 64) - 1
        code, limit, budget = host.read_catalogue_output((self.cache_profile_generation, preferred,
            0 if invalid_requested else min(int(requested), ceiling) if requested is not None else None,
            min(int(self.config.fallback_max_output_tokens), ceiling)))
        status = NativeCatalogCode(code)
        if status is NativeCatalogCode.STALE:
            raise LLMEndpointSpecStaleError("native output catalogue generation is stale")
        if status is NativeCatalogCode.INVALID and invalid_requested:
            raise ValueError("Requested output budget must be positive")
        if status is not NativeCatalogCode.OK:
            raise LLMRequestPreparationError(f"native catalogue output {status.name.lower()}")
        if budget < 1:
            raise LLMRequestPreparationError("native catalogue output omitted its budget")
        return limit, budget

    def resolve_output_budget(self, *, preferred_endpoint_id: str | None = None,
        preferred_endpoint_source: str | None = None, requested: int | None = None) -> int:
        if self._selection_store() is not None:
            return self._catalogue_output(preferred_endpoint_id, requested)[1]
        selected = str(preferred_endpoint_id or self.active_endpoint_id or "").strip()
        fallback = (self.config.fallback_max_output_tokens if self.config is not None and requested is None else None)
        return self.endpoint_resolver.output_budget(selected, requested, fallback)

    def resolve_max_output_tokens(
        self,
        *,
        preferred_endpoint_id: str | None = None,
        preferred_endpoint_source: str | None = None,
    ) -> int | None:
        if self._selection_store() is not None:
            return self._catalogue_output(preferred_endpoint_id, None)[0]
        selected = str(preferred_endpoint_id or self.active_endpoint_id or "").strip()
        return self.endpoint_resolver.output_limit(selected)

    def _generate_response(
        self, request: LLMRequestIR, *,
        projection: "EncodedRequest | None" = None,
        projection_binding: "EndpointBinding | None" = None,
        projection_attempt_id: str = "",
        generation_plan: "LLMPreparedPlan | None" = None,
        on_submitted: Callable[[RequestSubmission], None] | None = None,
    ) -> LLMGenerationResult:
        return self._generate(
            request, allow_stale_refresh=True,
            projection=projection, projection_binding=projection_binding,
            projection_attempt_id=projection_attempt_id,
            generation_plan=generation_plan,
            on_submitted=on_submitted,
        )

    def _catalogue_generation_program(
        self, request: LLMRequestIR, *, stream_requested: bool, poll_native: bool,
        allow_stale_refresh: bool, stream_control: LLMStreamControl | None = None,
        on_submitted: Callable[[RequestSubmission], None] | None = None, presentation: bool = False,
    ) -> Iterator[NativeProgramItem]:
        """Presentation/effect adapter for one native logical generation call.

        A second preparation is authorized only by a native refresh receipt.
        The physical stream owner controls all provider retries; the terminal
        owner settles the original call and its usage before presentation.
        """
        from pal.llm.native_retry import retry_input, retry_reason
        invoker = self.endpoint_invoker
        host = invoker.native_model_host if isinstance(invoker, ShapeEndpointInvoker) else None
        if host is None or not host.owns_generation_terminal or not host.owns_logical_retry:
            error = LLMRequestPreparationError("native catalogue generation call owner unavailable")
            result = _failure_result(_public_failure_text(error), exc=error)
            yield LLMResponseUpdate(result.response, delta_kind=LLMResponseDeltaKind.STATE, completion=result)
            return
        assert isinstance(invoker, ShapeEndpointInvoker)
        preferred = str(request.metadata.get("preferred_endpoint_id") or "").strip() or None
        opened = host.generation_call((0, self.cache_profile_generation, preferred, request_has_image_input(request),
                                       allow_stale_refresh and not request.metadata.get("single_compaction_attempt")))
        if opened.code is not GenerationCallCode.OK:
            if opened.code is GenerationCallCode.NO_ENDPOINT:
                result = _failure_result("Selected LLM endpoint is unavailable or not configured. Select one with /model.")
            else:
                error = (LLMEndpointSpecStaleError("native catalogue generation route is stale") if opened.code is GenerationCallCode.STALE
                         else LLMRequestPreparationError(f"native generation call {opened.code.name.lower()}"))
                result = _failure_result(_public_failure_text(error), exc=error)
            yield LLMResponseUpdate(result.response, delta_kind=LLMResponseDeltaKind.STATE, completion=result)
            return
        if opened.action is not GenerationCallAction.ADMITTED or not opened.identity or not opened.endpoint:
            raise LLMRequestPreparationError("native generation call omitted its admission")
        identity, endpoint_id = opened.identity, opened.endpoint
        try:
            while True:
                endpoint = self._endpoint_by_id(endpoint_id)
                invocation_started = False
                accepted = False
                semantic_seen = False
                joined_terminal = False
                native_attempt_index = 0
                last_update: LLMResponseUpdate | NativePresentationUpdate | None = None
                failure_attempts: list[dict[str, Any]] = []

                def submitted(value: RequestSubmission) -> None:
                    nonlocal accepted
                    accepted = True
                    if on_submitted is not None:
                        on_submitted(value)

                try:
                    if endpoint is None:
                        raise LLMEndpointSpecStaleError("native catalogue endpoint missing from its facade snapshot")
                    prepared = yield from self._compile_request_program(endpoint, request, stream_control=stream_control,
                        poll_native=poll_native, retain_for="generate", generation_call=identity)
                    effective = prepared.request
                    if prepared.compact_required:
                        result = self._compact_required_result(endpoint, effective, prepared=prepared)
                        yield LLMResponseUpdate(result.response, delta_kind=LLMResponseDeltaKind.STATE, completion=result)
                        return
                    if _is_stub_endpoint(endpoint):
                        result = self._success(endpoint, _text_response("stub response", LLMFinishReason.STUB))
                        yield LLMResponseUpdate(result.response, delta_kind=LLMResponseDeltaKind.STATE, completion=result)
                        return
                    if prepared.generation_input is None:
                        raise LLMRequestPreparationError("native generation call omitted its retained input")
                    retry_limit = 1 if (effective.metadata.get("single_compaction_attempt") or
                        effective.metadata.get("keepalive_compact_epoch")) else self.endpoint_retry_attempts
                    invocation_started = True
                    updates = invoker.native_update_program(endpoint, effective, generation_input=prepared.generation_input,
                        timeout_seconds=self._timeout_seconds(effective), stream_control=stream_control,
                        submission_sink=submitted, presentation=presentation, stream=stream_requested and endpoint.supports_streaming,
                        retry_limit=retry_limit)
                    try:
                        for update in updates:
                            if isinstance(update, NativePull):
                                if poll_native:
                                    yield update
                                else:
                                    update.execute_sync()
                                continue
                            if isinstance(update, NativeAttemptRejected):
                                if retry_limit <= 1 or not update.delay_ms or update.index != native_attempt_index:
                                    raise RuntimeError("unexpected native logical retry settlement")
                                error = native_failure_exception(update.failure)
                                failure_attempts.append({"endpoint_id": endpoint_id, "error": exception_report(error)})
                                self._record_failure(endpoint, error, update.index, provider_attempt=False,
                                                     error_kind=retry_reason(update.reason_code))
                                native_attempt_index += 1
                                continue
                            last_update = update
                            if isinstance(update, NativePresentationUpdate):
                                if not presentation:
                                    raise RuntimeError("unexpected native presentation receipt")
                                semantic_seen = semantic_seen or update.has_semantics
                                yield update
                                continue
                            if (update.response.finish_reason == LLMFinishReason.ERROR or
                                    update.response.message.metadata.get("provider_error")):
                                continue
                            semantic_seen = semantic_seen or (update.delta_kind != LLMResponseDeltaKind.STATE and bool(update.response.message.parts))
                            if stream_requested and update.delta_kind != LLMResponseDeltaKind.STATE:
                                yield update
                    finally:
                        updates.close()
                    completed = (materialize_presentation(last_update) if isinstance(last_update, NativePresentationUpdate)
                                 else last_update.response if last_update is not None else None)
                    if completed is None:
                        raise RuntimeError("native generation produced no response")
                    joined_terminal = True
                    accepted = True  # a joined semantic terminal is never a pre-submission stale refusal
                    original = completed
                    completed, was_recovered = yield from self._catalogue_terminal_program(endpoint, effective, original,
                        allow_discarded_retry=not stream_requested, poll_native=poll_native, stream_control=stream_control,
                        generation_call=identity)
                    if completed.finish_reason == LLMFinishReason.ERROR:
                        raise _accounted_response_error(endpoint, completed)
                    if was_recovered and stream_requested and endpoint.supports_streaming:
                        for update in stream_recovery_updates(original, completed):
                            if update.delta_kind != LLMResponseDeltaKind.STATE:
                                yield update
                    result = self._success(endpoint, completed, owner_settled=True)
                    yield LLMResponseUpdate(completed, delta_kind=LLMResponseDeltaKind.STATE, completion=result)
                    return
                except Exception as exc:
                    facts = retry_input(exc, attempt=native_attempt_index, limit=1,
                        accepted=accepted or bool(stream_control and stream_control.provider_started),
                        semantic=semantic_seen, fallback=lambda: self._native_local_failure(exc), entropy=0)
                    unaccounted = ((str(endpoint.endpoint_id), str(endpoint.model_id), str(endpoint.provider))
                        if endpoint is not None and invocation_started and not joined_terminal and not getattr(exc, "llm_attempt_recorded", False) else None)
                    settled = host.generation_call((1, identity, facts, invocation_started, unaccounted))
                    if settled.code is not GenerationCallCode.OK:
                        raise LLMTransportError(f"native generation failure settlement {settled.code.name.lower()}") from exc
                    if settled.action is GenerationCallAction.REFRESH:
                        if endpoint is not None:
                            self._emit("llm_endpoint_spec_refresh", endpoint=endpoint, reason=retry_reason(settled.reason))
                        try:
                            self.refresh_llm_endpoints()
                            resumed = host.generation_call((2, identity, self.cache_profile_generation))
                            if resumed.code is not GenerationCallCode.OK or resumed.action is not GenerationCallAction.ADMITTED or resumed.identity != identity or resumed.endpoint != endpoint_id:
                                raise LLMEndpointSpecStaleError("native generation refresh refused")
                        except Exception as refresh_error:
                            exc = refresh_error
                            facts = retry_input(exc, attempt=0, limit=1, accepted=False, semantic=False,
                                fallback=lambda: self._native_local_failure(exc), entropy=0)
                            settled = host.generation_call((1, identity, facts, False, None))
                            if settled.code is not GenerationCallCode.OK or settled.action is not GenerationCallAction.FAILED:
                                raise LLMTransportError("native generation refresh failure settlement refused") from exc
                        else:
                            request = replace(request, metadata={**dict(request.metadata), "preferred_endpoint_id": endpoint_id})
                            self.last_request = request
                            continue
                    if settled.action is not GenerationCallAction.FAILED:
                        raise LLMTransportError("native generation omitted its failure terminal") from exc
                    error_kind = retry_reason(settled.reason)
                    if endpoint is not None and not (isinstance(exc, CacheProfileError) and not invocation_started):
                        failure_attempts.append({"endpoint_id": endpoint_id, "error": exception_report(exc)})
                        self._record_failure(endpoint, exc, native_attempt_index, provider_attempt=False, error_kind=error_kind)
                        if not settled.provider_started:
                            self._emit("llm_endpoint_exhausted", endpoint=endpoint, reason=error_kind)
                    _log_decode_failure(exc, endpoint_id)
                    if stream_requested and settled.provider_started:
                        partial = (materialize_presentation(last_update) if isinstance(last_update, NativePresentationUpdate)
                                   else last_update.response if last_update is not None
                                   else _text_response(_public_failure_text(exc, error_kind=error_kind), LLMFinishReason.ERROR))
                        response = _response_with_failure(partial, exc, error_kind=error_kind,
                            partial_output_chars=len(str(partial.message.text or "")) if semantic_seen else 0)
                        response = replace(response, message=replace(response.message,
                            metadata={**dict(response.message.metadata), "failure_attempts": failure_attempts}))
                        result = LLMGenerationResult(response=response)
                    else:
                        result = _failure_result(_public_failure_text(exc, error_kind=error_kind), exc=exc,
                            failure_attempts=failure_attempts, error_kind=error_kind)
                    yield LLMResponseUpdate(result.response, delta_kind=LLMResponseDeltaKind.STATE, completion=result)
                    return
        finally:
            primary = sys.exc_info()[1]
            try:
                retired = host.generation_call((3, identity))
                if retired.code is not GenerationCallCode.OK or retired.action is not GenerationCallAction.RETIRED:
                    raise LLMTransportError("native generation call retirement refused")
            except Exception as cleanup:
                if primary is None:
                    raise
                primary.add_note(f"native generation call cleanup refused: {cleanup}")

    def _generate(
        self,
        request: LLMRequestIR,
        *,
        allow_stale_refresh: bool,
        projection: "EncodedRequest | None" = None,
        projection_binding: "EndpointBinding | None" = None,
        projection_attempt_id: str = "",
        generation_plan: "LLMPreparedPlan | None" = None,
        on_submitted: Callable[[RequestSubmission], None] | None = None,
    ) -> LLMGenerationResult:
        self.last_request = request
        # F2: receipts are per generation; clearing here keeps a stale
        # receipt from an earlier round from authorizing a later freeze.
        self.last_projection_receipt = None
        if self._native_model_required() and (projection is not None or generation_plan is not None):
            error = LLMRequestPreparationError("native-only generation refuses compatibility projection")
            return _failure_result(str(error), exc=error)
        if self._selection_store() is not None:
            program = self._catalogue_generation_program(request, stream_requested=False, poll_native=False,
                allow_stale_refresh=allow_stale_refresh, on_submitted=on_submitted)
            result = None
            try:
                for item in program:
                    if isinstance(item, (NativePull, NativeDelay)):
                        item.execute_sync()
                    elif isinstance(item, LLMResponseUpdate) and item.completion is not None:
                        result = item.completion
            finally:
                program.close()
            if result is None:
                raise LLMTransportError("native generation omitted a logical result")
            return result
        try:
            endpoints = self._enabled_endpoints(request)
        except Exception as exc:
            self.usage_ledger.record_failed_request()
            return _failure_result(_public_failure_text(exc), exc=exc)
        if not endpoints:
            return _failure_result("Selected LLM endpoint is unavailable or not configured. Select one with /model.")
        last_error: Exception | None = None
        last_error_kind: str | None = None
        failure_attempts: list[dict[str, Any]] = []
        for endpoint in endpoints:
            # F1: when the prepared plan resolved THIS endpoint, reuse its
            # compiled request verbatim — the projected payload is the
            # encoding of exactly this effective request, not a parallel
            # compile.  R1: the plan is a config snapshot; reuse requires
            # its strong binding to still match the endpoint's live config.
            if (
                generation_plan is not None
                and str(endpoint.endpoint_id) == generation_plan.endpoint_id
                and self._plan_is_current(generation_plan, endpoint)
            ):
                prepared = generation_plan.prepared
            else:
                try:
                    prepared = self._compile_request(endpoint, request, retain_for="generate")
                except CacheProfileError as exc:
                    self.usage_ledger.record_failed_request(endpoint_id=endpoint.endpoint_id)
                    return _failure_result(_public_failure_text(exc), exc=exc)
                except Exception as exc:
                    last_error = exc
                    failure_attempts.append({"endpoint_id": endpoint.endpoint_id, "error": exception_report(exc)})
                    error_kind = self._record_failure(endpoint, exc, 0, provider_attempt=False)
                    last_error_kind = error_kind
                    self._emit(
                        "llm_endpoint_exhausted",
                        endpoint=endpoint,
                        reason=error_kind,
                    )
                    continue
            effective = prepared.request
            if prepared.compact_required:
                return self._compact_required_result(endpoint, effective, prepared=prepared)
            if _is_stub_endpoint(endpoint):
                response = _text_response("stub response", LLMFinishReason.STUB)
                return self._success(endpoint, response)
            remote_retry_owner = isinstance(self.endpoint_invoker, SemanticRetryInvokerPort) and self.endpoint_invoker.owns_logical_retry
            attempt_limit = 1 if remote_retry_owner or effective.metadata.get("single_compaction_attempt") else self.endpoint_retry_attempts
            invoker = self._invoker()
            native_retry_owner = (
                self._native_model_required() and isinstance(invoker, ShapeEndpointInvoker)
                and invoker.native_model_host is not None and invoker.native_model_host.owns_logical_retry
                and not effective.metadata.get("keepalive_compact_epoch")
            )
            native_retry_limit = attempt_limit if native_retry_owner else 1
            if native_retry_owner:
                attempt_limit = 1
            native_attempt_index = 0
            for attempt in range(attempt_limit):
                try:
                    invoke_kwargs: dict[str, Any] = {
                        "stream": False,
                        "timeout_seconds": self._timeout_seconds(effective),
                    }
                    attempt_projection = None
                    if self._managed_invoker() is not None:
                        attempt_projection = self._projection_for_endpoint(
                            endpoint, projection, projection_binding)
                        if on_submitted is not None:
                            invoke_kwargs["submission_sink"] = on_submitted
                        if attempt_projection is not None:
                            invoke_kwargs["projection"] = attempt_projection
                        elif prepared.generation_input is not None and isinstance(self.endpoint_invoker, ShapeEndpointInvoker):
                            invoke_kwargs["generation_input"] = prepared.generation_input
                    if native_retry_owner:
                        assert isinstance(invoker, ShapeEndpointInvoker)
                        response = None
                        program = invoker.native_update_program(endpoint, effective, retry_limit=native_retry_limit, **invoke_kwargs)
                        try:
                            for update in program:
                                if isinstance(update, NativePull):
                                    update.execute_sync()
                                elif isinstance(update, NativeAttemptRejected):
                                    from pal.llm.native_retry import retry_reason
                                    if native_retry_limit <= 1 or not update.delay_ms or update.index != native_attempt_index:
                                        raise RuntimeError("unexpected native logical retry settlement")
                                    error = native_failure_exception(update.failure)
                                    failure_attempts.append({"endpoint_id": endpoint.endpoint_id, "error": exception_report(error)})
                                    self._record_failure(endpoint, error, update.index, provider_attempt=False,
                                                         error_kind=retry_reason(update.reason_code))
                                    native_attempt_index += 1
                                elif isinstance(update, LLMResponseUpdate):
                                    response = update.response
                                else:
                                    raise RuntimeError("unexpected synchronous presentation receipt")
                        finally:
                            program.close()
                        if response is None:
                            raise RuntimeError("native generation produced no response")
                    else:
                        response, updates = invoker.invoke(endpoint, effective, **invoke_kwargs)
                    if response.finish_reason == LLMFinishReason.COMPACT_REQUIRED and self._semantic_generation_owner():
                        completion = updates[-1].completion
                        if completion is None:
                            raise LLMRequestPreparationError("semantic generation omitted its compact advice")
                        return completion
                    if response.finish_reason == LLMFinishReason.LENGTH and not self._semantic_generation_owner():
                        response = self._recover_length(endpoint, effective, response)
                    if response.finish_reason == LLMFinishReason.ERROR:
                        raise _accounted_response_error(endpoint, response)
                    receipt = self._projection_send_receipt(
                        attempt_id=projection_attempt_id,
                        endpoint=endpoint,
                        projection=projection,
                        binding=projection_binding,
                        applied=attempt_projection is not None,
                    )
                    if receipt is not None:
                        self.last_projection_receipt = receipt
                        if (facts := _CALL_FACTS.get()) is not None:
                            facts["projection_receipt"] = receipt
                    if not self._semantic_generation_owner():
                        self._remember_usage(endpoint, effective, response, prepared.usage_prefix)
                    return self._success(endpoint, response, projection_receipt=receipt)
                except LLMEndpointSpecStaleError as exc:
                    if allow_stale_refresh and not effective.metadata.get("single_compaction_attempt"):
                        self._emit(
                            "llm_endpoint_spec_refresh",
                            endpoint=endpoint,
                            reason="endpoint_spec_stale",
                        )
                        self.refresh_llm_endpoints()
                        # F2: the sync refresh recursion keeps the projection
                        # arguments exactly like the stream path — dropping
                        # them here silently downgraded the round to cold.
                        # R1: the stale-spec event revokes the prepared plan
                        # outright (J1): the retry re-derives the effective
                        # request from the REFRESHED endpoint config.  The
                        # projection rides along, but _projection_for_endpoint
                        # re-validates its binding against the live config and
                        # drops it when anything drifted.
                        return self._generate(
                            replace(request, metadata={**dict(request.metadata), "preferred_endpoint_id": endpoint.endpoint_id}),
                            allow_stale_refresh=False,
                            projection=projection,
                            projection_binding=projection_binding,
                            projection_attempt_id=projection_attempt_id,
                            generation_plan=None,
                            on_submitted=on_submitted,
                        )
                    last_error = exc
                    failure_attempts.append({"endpoint_id": endpoint.endpoint_id, "error": exception_report(exc)})
                    error_kind = self._record_failure(endpoint, exc, attempt)
                    last_error_kind = error_kind
                    self._emit(
                        "llm_endpoint_exhausted",
                        endpoint=endpoint,
                        reason=error_kind,
                    )
                    break
                except Exception as exc:
                    last_error = exc
                    failure_attempts.append({"endpoint_id": endpoint.endpoint_id, "error": exception_report(exc)})
                    decision = self._native_retry_decision(exc, attempt=attempt, limit=attempt_limit, accepted=False,
                                                          semantic=False) if self._native_model_required() else None
                    error_kind = self._record_failure(endpoint, exc, attempt + native_attempt_index, error_kind=decision.reason if decision is not None else None)
                    last_error_kind = error_kind
                    if decision is not None and decision.provider_started:
                        self.usage_ledger.record_failed_request(endpoint_id=endpoint.endpoint_id)
                        return _failure_result(_public_failure_text(exc, error_kind=error_kind), exc=exc, failure_attempts=failure_attempts, error_kind=error_kind)
                    retryable = decision.retry if decision is not None else _retryable_error_kind(error_kind) and attempt + 1 < attempt_limit
                    if retryable:
                        self._native_retry_delay(decision, attempt).execute_sync()
                        continue
                    self._emit(
                        "llm_endpoint_exhausted",
                        endpoint=endpoint,
                        reason=error_kind,
                    )
                    break
        self.usage_ledger.record_failed_request(
            endpoint_id=endpoints[-1].endpoint_id if endpoints else ""
        )
        _log_decode_failure(last_error, endpoints[-1].endpoint_id if endpoints else "")
        return _failure_result(
            _public_failure_text(last_error, error_kind=last_error_kind),
            exc=last_error,
            failure_attempts=failure_attempts,
            error_kind=last_error_kind,
        )

    def _projection_send_receipt(
        self,
        *,
        attempt_id: str,
        endpoint: LLMEndpointModel,
        projection: "EncodedRequest | None",
        binding: "EndpointBinding | None",
        applied: bool,
    ) -> ProjectionSendReceipt | None:
        """F2: build the typed send receipt when a projection was offered.

        No projection offered → no receipt (None); offered but dropped →
        applied=False with the resolved endpoint that actually served, so
        the owner rejects the round instead of freezing a payload the
        provider never saw. Response content is derived from the owner's
        accepted message separately; the send proof carries no response copy.
        """

        if projection is None or binding is None or not str(attempt_id or "").strip():
            return None
        return ProjectionSendReceipt(
            attempt_id=str(attempt_id),
            resolved_endpoint_id=str(endpoint.endpoint_id),
            resolved_model_id=str(endpoint.model_id),
            resolved_wire_shape=str(endpoint.wire_shape),
            applied=bool(applied),
            detail="sent" if applied else "projection_dropped_for_endpoint",
            binding=binding,
        )

    def _projection_for_endpoint(
        self,
        endpoint: LLMEndpointModel,
        projection: "EncodedRequest | None",
        binding: "EndpointBinding | None",
    ) -> "EncodedRequest | None":
        """W3 (review): a projection is usable only on the endpoint it was
        prepared against.  The owner prepared it for ``binding``; if THIS
        resolved endpoint differs, drop the projection
        and let the codec encode cold — correct, just without the cached
        prefix benefit.

        R1 (review 95373ef): id/model/shape equality is not a profile proof.
        The binding is re-derived from the endpoint's LIVE config and the
        projection is dropped on any drift (capabilities, output caps, spec
        revision, cache-policy generation), so a refreshed endpoint can
        never re-send the old encode."""

        if projection is None or binding is None:
            return None
        try:
            from pal.llm.projection_contracts import EndpointBinding as _Binding

            if not isinstance(binding, _Binding):
                return None
            if (
                str(binding.endpoint_id) == str(endpoint.endpoint_id)
                and str(binding.model_id) == str(endpoint.model_id)
                and str(getattr(binding.wire_shape, "value", binding.wire_shape))
                == str(endpoint.wire_shape)
                and self._binding_is_current(binding, endpoint)
            ):
                return projection
        except Exception:
            return None
        return None


    def _iter_stream_updates(
        self,
        request: LLMRequestIR,
        *,
        stream_control: LLMStreamControl | None = None,
        allow_stale_refresh: bool = True,
        projection: "EncodedRequest | None" = None,
        projection_binding: "EndpointBinding | None" = None,
        projection_attempt_id: str = "",
        generation_plan: "LLMPreparedPlan | None" = None,
        on_submitted: Callable[[RequestSubmission], None] | None = None,
        poll_native: bool = False,
        presentation: bool = False,
    ) -> Iterator[NativeProgramItem]:
        self.last_request = request
        # F2: per-generation receipt; cleared so late readers cannot see a
        # previous round's receipt.
        self.last_projection_receipt = None
        if self._native_model_required() and (projection is not None or generation_plan is not None):
            error = LLMRequestPreparationError("native-only generation refuses compatibility projection")
            yield LLMResponseUpdate(_failure_result(str(error), exc=error).response, delta_kind=LLMResponseDeltaKind.STATE)
            return
        if self._selection_store() is not None:
            yield from self._catalogue_generation_program(request, stream_requested=True, poll_native=poll_native,
                allow_stale_refresh=allow_stale_refresh, stream_control=stream_control, on_submitted=on_submitted,
                presentation=presentation)
            return
        try:
            endpoints = self._enabled_endpoints(request)
        except Exception as exc:
            self.usage_ledger.record_failed_request()
            response = _failure_result(_public_failure_text(exc), exc=exc).response
            yield LLMResponseUpdate(
                response,
                delta_kind=LLMResponseDeltaKind.STATE,
            )
            return
        if not endpoints:
            response = _failure_result("Selected LLM endpoint is unavailable or not configured. Select one with /model.").response
            yield LLMResponseUpdate(response, delta_kind=LLMResponseDeltaKind.STATE)
            return
        last_error: Exception | None = None
        last_error_kind: str | None = None
        failure_attempts: list[dict[str, Any]] = []
        for endpoint in endpoints:
            # F1: plan-prepared requests are reused verbatim on their
            # resolved endpoint (the projection encoded exactly this).
            # R1: only while the plan's strong binding still matches the
            # endpoint's live config — a refreshed profile re-compiles.
            if (
                generation_plan is not None
                and str(endpoint.endpoint_id) == generation_plan.endpoint_id
                and self._plan_is_current(generation_plan, endpoint)
            ):
                prepared = generation_plan.prepared
            else:
                try:
                    prepared = yield from self._compile_request_program(endpoint, request, stream_control=stream_control,
                                                                        poll_native=poll_native, retain_for="generate")
                except CacheProfileError as exc:
                    self.usage_ledger.record_failed_request(endpoint_id=endpoint.endpoint_id)
                    yield LLMResponseUpdate(_failure_result(_public_failure_text(exc), exc=exc).response, delta_kind=LLMResponseDeltaKind.STATE)
                    return
                except Exception as exc:
                    last_error = exc
                    failure_attempts.append({"endpoint_id": endpoint.endpoint_id, "error": exception_report(exc)})
                    error_kind = self._record_failure(endpoint, exc, 0, provider_attempt=False)
                    last_error_kind = error_kind
                    self._emit(
                        "llm_endpoint_exhausted",
                        endpoint=endpoint,
                        reason=error_kind,
                    )
                    continue
            effective = prepared.request
            if prepared.compact_required:
                result = self._compact_required_result(endpoint, effective, prepared=prepared)
                yield LLMResponseUpdate(result.response, delta_kind=LLMResponseDeltaKind.STATE, completion=result)
                return
            if _is_stub_endpoint(endpoint):
                # The provisioned offline endpoint must have identical local
                # semantics through both respond() and the generation stream.
                # It does not resolve a credential or submit provider bytes.
                result = self._success(endpoint, _text_response("stub response", LLMFinishReason.STUB))
                yield LLMResponseUpdate(result.response, delta_kind=LLMResponseDeltaKind.STATE, completion=result)
                return
            semantic_seen = False
            remote_retry_owner = isinstance(self.endpoint_invoker, SemanticRetryInvokerPort) and self.endpoint_invoker.owns_logical_retry
            attempt_limit = 1 if remote_retry_owner or effective.metadata.get("single_compaction_attempt") else self.endpoint_retry_attempts
            invoker = self.endpoint_invoker
            native_retry_limit = (attempt_limit if poll_native and self._native_model_required()
                and isinstance(invoker, ShapeEndpointInvoker) and invoker.native_model_host is not None
                and invoker.native_model_host.owns_logical_retry and not effective.metadata.get("keepalive_compact_epoch") else 1)
            if native_retry_limit > 1:
                # Physical attempts, backoff and the service/IR pin belong
                # to the native logical generation. Only its receipts cross.
                attempt_limit = 1
            native_attempt_index = 0
            for attempt in range(attempt_limit):
                last_update: LLMResponseUpdate | NativePresentationUpdate | None = None
                attempt_projection = None
                try:
                    invoke_kwargs: dict[str, Any] = {
                        "timeout_seconds": self._timeout_seconds(effective),
                    }
                    if self._managed_invoker() is not None:
                        invoke_kwargs["stream_control"] = stream_control
                        attempt_projection = self._projection_for_endpoint(
                            endpoint, projection, projection_binding)
                        if on_submitted is not None:
                            invoke_kwargs["submission_sink"] = on_submitted
                        if attempt_projection is not None:
                            invoke_kwargs["projection"] = attempt_projection
                        elif prepared.generation_input is not None and isinstance(self.endpoint_invoker, ShapeEndpointInvoker):
                            invoke_kwargs["generation_input"] = prepared.generation_input
                    invoker = self._invoker()
                    if poll_native:
                        if not isinstance(invoker, ShapeEndpointInvoker):
                            raise RuntimeError("native stream program lost its invoker")
                        if presentation:
                            invoke_kwargs["presentation"] = True
                        if native_retry_limit > 1:
                            invoke_kwargs["retry_limit"] = native_retry_limit
                        updates = invoker.native_update_program(endpoint, effective, **invoke_kwargs)
                    else:
                        updates = invoker.invoke_updates(endpoint, effective, **invoke_kwargs)
                    try:
                        for update in updates:
                            if isinstance(update, NativePull):
                                yield update
                                continue
                            if isinstance(update, NativeAttemptRejected):
                                from pal.llm.native_retry import retry_reason
                                if native_retry_limit <= 1 or not update.delay_ms or update.index != native_attempt_index:
                                    raise RuntimeError("unexpected native logical retry settlement")
                                error = native_failure_exception(update.failure)
                                failure_attempts.append({"endpoint_id": endpoint.endpoint_id, "error": exception_report(error)})
                                self._record_failure(endpoint, error, update.index, provider_attempt=False,
                                                     error_kind=retry_reason(update.reason_code))
                                native_attempt_index += 1
                                continue
                            last_update = update
                            if isinstance(update, NativePresentationUpdate):
                                if not presentation:
                                    raise RuntimeError("unexpected native presentation receipt")
                                semantic_seen = semantic_seen or update.has_semantics
                                yield update
                                continue
                            # A provider error envelope may contain text updates
                            # before its terminal state. Keep that payload private;
                            # only the owner-rendered failure below may be delivered.
                            if (update.response.finish_reason == LLMFinishReason.ERROR
                                    or update.response.message.metadata.get("provider_error")):
                                continue
                            semantic_seen = semantic_seen or (
                                update.delta_kind != LLMResponseDeltaKind.STATE
                                and bool(update.response.message.parts)
                            )
                            if (
                                update.delta_kind == LLMResponseDeltaKind.STATE
                                and update.response.finish_reason == LLMFinishReason.LENGTH and not self._semantic_generation_owner()
                            ):
                                continue
                            yield update
                    finally:
                        if poll_native:
                            updates.close()
                    completed = (materialize_presentation(last_update) if isinstance(last_update, NativePresentationUpdate)
                                 else last_update.response if last_update is not None else _text_response("", LLMFinishReason.ERROR))
                    if completed.finish_reason == LLMFinishReason.COMPACT_REQUIRED and self._semantic_generation_owner():
                        if not isinstance(last_update, LLMResponseUpdate) or last_update.completion is None:
                            raise LLMRequestPreparationError("semantic generation omitted its compact advice")
                        return  # the exact remote completion was already yielded
                    if completed.finish_reason == LLMFinishReason.LENGTH and not self._semantic_generation_owner():
                        recovered = yield from self._recover_length_program(
                            endpoint, effective, completed,
                            allow_discarded_retry=False, poll_native=poll_native,
                            stream_control=stream_control,
                        )
                        if recovered.finish_reason == LLMFinishReason.ERROR:
                            raise _accounted_response_error(endpoint, recovered)
                        if endpoint.supports_streaming:
                            yield from stream_recovery_updates(completed, recovered)
                        else:
                            yield LLMResponseUpdate(recovered, delta_kind=LLMResponseDeltaKind.STATE)
                        completed = recovered
                    if completed.finish_reason == LLMFinishReason.ERROR:
                        raise _accounted_response_error(endpoint, completed)
                    receipt = self._projection_send_receipt(
                        attempt_id=projection_attempt_id,
                        endpoint=endpoint,
                        projection=projection,
                        binding=projection_binding,
                        applied=attempt_projection is not None,
                    )
                    if receipt is not None:
                        self.last_projection_receipt = receipt
                        if (facts := _CALL_FACTS.get()) is not None:
                            facts["projection_receipt"] = receipt
                    if not self._semantic_generation_owner():
                        self._remember_usage(endpoint, effective, completed, prepared.usage_prefix)
                    self._record_success(endpoint, completed)
                    self.last_endpoint_id = endpoint.endpoint_id
                    if (facts := _CALL_FACTS.get()) is not None:
                        facts["preferred_endpoint_id"] = endpoint.endpoint_id
                    self.last_model_id = endpoint.model_id
                    if (facts := _CALL_FACTS.get()) is not None:
                        facts["preferred_model_id"] = endpoint.model_id
                    return
                except LLMEndpointSpecStaleError as exc:
                    if allow_stale_refresh and not effective.metadata.get("single_compaction_attempt") and not semantic_seen and not bool(
                        stream_control is not None
                        and stream_control.provider_started
                    ):
                        self._emit(
                            "llm_endpoint_spec_refresh",
                            endpoint=endpoint,
                            reason="endpoint_spec_stale",
                        )
                        self.refresh_llm_endpoints()
                        # R1: stale-spec refresh revokes the plan; the retry
                        # re-derives the effective request from the live
                        # config and re-validates the projection's binding.
                        yield from self._iter_stream_updates(
                            replace(request, metadata={**dict(request.metadata), "preferred_endpoint_id": endpoint.endpoint_id}),
                            stream_control=stream_control,
                            allow_stale_refresh=False,
                            projection=projection,
                            projection_binding=projection_binding,
                            projection_attempt_id=projection_attempt_id,
                            generation_plan=None,
                            on_submitted=on_submitted, poll_native=poll_native, presentation=presentation,
                        )
                        return
                    last_error = exc
                    failure_attempts.append({"endpoint_id": endpoint.endpoint_id, "error": exception_report(exc)})
                    error_kind = self._record_failure(endpoint, exc, attempt)
                    last_error_kind = error_kind
                    self._emit(
                        "llm_endpoint_exhausted",
                        endpoint=endpoint,
                        reason=error_kind,
                    )
                    break
                except Exception as exc:
                    last_error = exc
                    failure_attempts.append({"endpoint_id": endpoint.endpoint_id, "error": exception_report(exc)})
                    accepted = bool(stream_control is not None and stream_control.provider_started)
                    decision = self._native_retry_decision(exc, attempt=attempt, limit=attempt_limit, accepted=accepted,
                                                          semantic=semantic_seen) if poll_native else None
                    error_kind = self._record_failure(endpoint, exc, attempt + native_attempt_index,
                                                      error_kind=decision.reason if decision is not None else None)
                    last_error_kind = error_kind
                    provider_started = decision.provider_started if decision is not None else (
                        semantic_seen or error_kind == "provider_started" or accepted)
                    if provider_started:
                        partial = (
                            materialize_presentation(last_update)
                            if isinstance(last_update, NativePresentationUpdate)
                            else last_update.response if last_update is not None
                            else _text_response(
                                _public_failure_text(exc, error_kind=error_kind),
                                LLMFinishReason.ERROR,
                            )
                        )
                        error_response = _response_with_failure(
                            partial,
                            exc,
                            error_kind=error_kind,
                            partial_output_chars=(
                                len(str(partial.message.text or ""))
                                if semantic_seen
                                else 0
                            ),
                        )
                        error_response = replace(error_response, message=replace(error_response.message,
                            metadata={**dict(error_response.message.metadata), "failure_attempts": failure_attempts}))
                        self.usage_ledger.record_failed_request(
                            endpoint_id=endpoint.endpoint_id
                        )
                        _log_decode_failure(exc, endpoint.endpoint_id)
                        yield LLMResponseUpdate(error_response, delta_kind=LLMResponseDeltaKind.STATE)
                        return
                    retryable = decision.retry if decision is not None else _retryable_error_kind(error_kind) and attempt + 1 < attempt_limit
                    if retryable:
                        delay = self._native_retry_delay(decision, attempt, stream_control)
                        if poll_native:
                            yield delay
                        else:
                            delay.execute_sync()
                        continue
                    self._emit(
                        "llm_endpoint_exhausted",
                        endpoint=endpoint,
                        reason=error_kind,
                    )
                    break
        self.usage_ledger.record_failed_request(
            endpoint_id=endpoints[-1].endpoint_id if endpoints else ""
        )
        _log_decode_failure(last_error, endpoints[-1].endpoint_id if endpoints else "")
        response = _failure_result(
            _public_failure_text(last_error, error_kind=last_error_kind),
            exc=last_error,
            failure_attempts=failure_attempts,
            error_kind=last_error_kind,
        ).response
        yield LLMResponseUpdate(response, delta_kind=LLMResponseDeltaKind.STATE)

    async def _generate_native(
        self, request: LLMRequestIR, *,
        projection: "EncodedRequest | None", projection_binding: "EndpointBinding | None",
        projection_attempt_id: str, generation_plan: "LLMPreparedPlan | None",
        on_submitted: Callable[[RequestSubmission], None] | None,
        on_event: Callable[[dict[str, Any]], None] | None,
        presentation: bool = False,
    ) -> AsyncGenerator[LLMResponseUpdate | NativePresentationUpdate, None]:
        """Drive the existing attempt rules on the owner loop.

        Only typed pull effects cross into FF. There is one receipt credit
        per stream, no worker queue and no callback from C++ into Python.
        """
        loop = asyncio.get_running_loop()
        control = LLMStreamControl()
        wall_timeout = self._stream_wall_timeout_seconds(request)
        deadline = loop.time() + wall_timeout
        facts: dict[str, Any] = {}
        events: list[RequestSubmission | LLMProgressEvent] = []
        program = self._iter_stream_updates(
            request, stream_control=control, projection=projection,
            projection_binding=projection_binding, projection_attempt_id=projection_attempt_id,
            generation_plan=generation_plan,
            on_submitted=events.append if on_submitted is not None else None,
            poll_native=True, presentation=presentation,
        )
        terminal: LLMResponseUpdate | None = None
        last_update: LLMResponseUpdate | NativePresentationUpdate | None = None
        timed_out = False

        def in_context(operation):
            event_token = _CALL_EVENT_SINK.set(
                (lambda event: events.append(LLMProgressEvent(event))) if on_event is not None else None
            )
            facts_token = _CALL_FACTS.set(facts)
            try:
                return operation()
            finally:
                _CALL_FACTS.reset(facts_token)
                _CALL_EVENT_SINK.reset(event_token)

        def deliver_events():
            batch = tuple(events)
            events.clear()
            for item in batch:
                if isinstance(item, RequestSubmission):
                    if on_submitted is not None:
                        on_submitted(item)
                elif on_event is not None:
                    on_event(item.payload)

        try:
            while True:
                remaining = deadline - loop.time()
                if remaining <= 0:
                    timed_out = True
                    break
                try:
                    item = in_context(lambda: next(program))
                except StopIteration:
                    deliver_events()
                    if terminal is not None:
                        result = terminal.completion or LLMGenerationResult(response=terminal.response, **facts)
                        yield replace(terminal, completion=result)
                    return
                deliver_events()
                if isinstance(item, (NativePull, NativeDelay)):
                    remaining = deadline - loop.time()
                    if remaining <= 0:
                        timed_out = True
                        break
                    try:
                        async with asyncio.timeout(remaining):
                            await item.execute()
                    except asyncio.TimeoutError:
                        # The effect has already cancelled and joined its
                        # exact native receipt before the timeout scope returns.
                        timed_out = True
                        break
                    continue
                if terminal is not None:
                    last_update = terminal
                    yield terminal
                if isinstance(item, LLMResponseUpdate) and item.delta_kind == LLMResponseDeltaKind.STATE:
                    terminal = item
                else:
                    terminal = None
                    last_update = item
                    yield item
        finally:
            control.cancel("wall_timeout" if timed_out else "consumer_closed")
            in_context(program.close)
        if timed_out:
            error = TimeoutError(f"LLM stream exceeded the {wall_timeout:g}s wall-clock limit")
            partial = (materialize_presentation(last_update) if isinstance(last_update, NativePresentationUpdate)
                       else last_update.response if last_update is not None else None)
            response = (_response_with_failure(partial, error, partial_output_chars=len(partial.text))
                        if partial is not None else _failure_result(_public_failure_text(error), exc=error).response)
            yield LLMResponseUpdate(response, delta_kind=LLMResponseDeltaKind.STATE)

    async def generate_presentation(
        self, request: LLMRequestIR, *, projection: "EncodedRequest | None" = None,
        projection_binding: "EndpointBinding | None" = None, projection_attempt_id: str = "",
        generation_plan: "LLMPreparedPlan | None" = None,
        on_submitted: Callable[[RequestSubmission], None] | None = None,
        on_event: Callable[[dict[str, Any]], None] | None = None,
    ) -> AsyncGenerator[LLMResponseUpdate | NativePresentationUpdate, None]:
        invoker = self.endpoint_invoker
        # Only the exact resident implementation can promise this shape of
        # update. Authored runtimes/invokers and older images use the public
        # stream, selected before admission, not after a native failure.
        native = (type(self) is LLMRuntime and "generate" not in vars(self)
                  and type(invoker) is ShapeEndpointInvoker and "native_update_program" not in vars(invoker)
                  and invoker.native_model_host is not None and invoker.native_model_host.presents_native_updates
                  and self._native_program_for(request, projection=projection, generation_plan=generation_plan))
        if native:
            source = self._generate_native(request, projection=projection, projection_binding=projection_binding,
                projection_attempt_id=projection_attempt_id, generation_plan=generation_plan,
                on_submitted=on_submitted, on_event=on_event, presentation=True)
        else:
            options: dict[str, Any] = {"on_submitted": on_submitted}
            if projection is not None or projection_binding is not None or projection_attempt_id or generation_plan is not None:
                options.update(projection=projection, projection_binding=projection_binding,
                               projection_attempt_id=projection_attempt_id, generation_plan=generation_plan)
            if on_event is not None:
                options["on_event"] = on_event
            source = self.generate(request, **options)
        async with aclosing(source):
            async for item in source:
                yield item

    async def generate(
        self, request: LLMRequestIR, *,
        projection: "EncodedRequest | None" = None,
        projection_binding: "EndpointBinding | None" = None,
        projection_attempt_id: str = "",
        generation_plan: "LLMPreparedPlan | None" = None,
        on_submitted: Callable[[RequestSubmission], None] | None = None,
        on_event: Callable[[dict[str, Any]], None] | None = None,
    ) -> AsyncGenerator[LLMResponseUpdate, None]:
        if self._native_program_for(request, projection=projection, generation_plan=generation_plan):
            async with aclosing(self._generate_native(
                request, projection=projection, projection_binding=projection_binding,
                projection_attempt_id=projection_attempt_id, generation_plan=generation_plan,
                on_submitted=on_submitted, on_event=on_event,
            )) as updates:
                async for item in updates:
                    if isinstance(item, NativePresentationUpdate):
                        raise RuntimeError("private presentation leaked into public generation")
                    yield item
            return
        request = self._portable_worker_request(request)
        if generation_plan is not None:
            portable = self._portable_worker_request(generation_plan.prepared.request)
            if portable is not generation_plan.prepared.request:
                generation_plan = replace(generation_plan, prepared=replace(generation_plan.prepared, request=portable))
        loop = asyncio.get_running_loop()
        queue: asyncio.Queue[object] = asyncio.Queue()
        done = object()
        stream_control = LLMStreamControl()
        wall_timeout = self._stream_wall_timeout_seconds(request)
        cleanup_timeout = self._stream_cleanup_timeout_seconds()

        def enqueue(item: object) -> None:
            # A cooperatively cancelled SDK worker can outlive its consumer
            # until the provider read timeout expires.  The resident loop is
            # normally still present, but shutdown may close it first.
            try:
                loop.call_soon_threadsafe(queue.put_nowait, item)
            except RuntimeError:
                pass

        def worker() -> None:
            token = _CALL_EVENT_SINK.set(
                (lambda event: enqueue(LLMProgressEvent(event))) if on_event else None
            )
            facts_token = _CALL_FACTS.set({})
            terminal = None
            try:
                for update in self._iter_stream_updates(
                    request,
                    stream_control=stream_control,
                    projection=projection,
                    projection_binding=projection_binding,
                    projection_attempt_id=projection_attempt_id,
                    generation_plan=generation_plan,
                    on_submitted=enqueue if on_submitted is not None else None,
                ):
                    if not isinstance(update, LLMResponseUpdate):
                        raise RuntimeError("private native effect leaked into compatibility worker")
                    if terminal is not None:
                        enqueue(terminal)
                    if update.delta_kind == LLMResponseDeltaKind.STATE:
                        terminal = update
                    else:
                        terminal = None
                        enqueue(update)
                if terminal is not None:
                    result = terminal.completion or LLMGenerationResult(response=terminal.response, **(_CALL_FACTS.get() or {}))
                    enqueue(replace(terminal, completion=result))
            except BaseException as exc:  # noqa: BLE001
                enqueue(exc)
            finally:
                _CALL_FACTS.reset(facts_token)
                _CALL_EVENT_SINK.reset(token)
                enqueue(done)

        task = asyncio.create_task(asyncio.to_thread(worker))
        deadline = loop.time() + wall_timeout
        last_update: LLMResponseUpdate | None = None
        try:
            while True:
                remaining = deadline - loop.time()
                if remaining <= 0:
                    stream_control.cancel("wall_timeout")
                    error = TimeoutError(f"LLM stream exceeded the {wall_timeout:g}s wall-clock limit")
                    response = (_response_with_failure(last_update.response, error,
                        partial_output_chars=len(last_update.response.text)) if last_update is not None
                        else _failure_result(_public_failure_text(error), exc=error).response)
                    yield LLMResponseUpdate(
                        response,
                        delta_kind=LLMResponseDeltaKind.STATE,
                    )
                    break
                try:
                    item = await asyncio.wait_for(
                        queue.get(),
                        timeout=min(remaining, 1.0),
                    )
                except asyncio.TimeoutError:
                    continue
                if item is done:
                    break
                if isinstance(item, BaseException):
                    raise item
                if isinstance(item, RequestSubmission):
                    if on_submitted is not None:
                        on_submitted(item)
                    continue
                if isinstance(item, LLMProgressEvent):
                    if on_event is not None:
                        on_event(item.payload)
                    continue
                last_update = item
                yield item  # type: ignore[misc]
        finally:
            stream_control.cancel("consumer_closed")
            if not task.done():
                try:
                    await asyncio.wait_for(
                        asyncio.shield(task),
                        timeout=cleanup_timeout,
                    )
                except asyncio.TimeoutError:
                    # The SDK owns its hidden socket and must close the active
                    # response on the worker thread after its network timeout.
                    # Cancellation fences every later capability admission;
                    # tracking keeps the worker alive until its finally block
                    # releases the last hazard and closes the client graph.
                    self._track_detached_stream_task(task)
                except asyncio.CancelledError:
                    self._track_detached_stream_task(task)
                    raise
                except LLMStreamCancelledError:
                    pass
            elif not task.cancelled():
                try:
                    task.result()
                except LLMStreamCancelledError:
                    pass

    def _track_detached_stream_task(self, task: asyncio.Task[Any]) -> None:
        if task in self._detached_stream_tasks:
            return
        self._detached_stream_tasks.add(task)
        task.add_done_callback(self._retire_detached_stream_task)

    def _retire_detached_stream_task(self, task: asyncio.Task[Any]) -> None:
        self._detached_stream_tasks.discard(task)
        with suppress(asyncio.CancelledError, Exception):
            task.result()

    def usage_snapshot(self) -> dict[str, Any]:
        snapshot = self.usage_ledger.snapshot()
        prompt_cache = getattr(self.endpoint_invoker, "prompt_cache", None)
        cache_snapshot = getattr(prompt_cache, "snapshot", None)
        if callable(cache_snapshot):
            snapshot["prompt_cache_policy"] = cache_snapshot()
        return snapshot

    def end_prompt_cache_turn(self, turn_id: str) -> None:
        if isinstance(self.endpoint_invoker, CacheTurnInvokerPort):
            self.endpoint_invoker.end_prompt_cache_turn(str(turn_id))
            return
        cache = getattr(self.endpoint_invoker, "prompt_cache", None)
        close = getattr(cache, "end_turn", None)
        if callable(close):
            close(str(turn_id))

    def prompt_cache_keepalive_snapshot(self) -> dict[str, Any]:
        endpoint = self.active_endpoint()
        invoker = self.endpoint_invoker
        return invoker.keepalive_snapshot(endpoint) if endpoint is not None and isinstance(invoker, KeepaliveInvokerPort) else {"eligible": False, "reason": "unsupported_endpoint"}

    async def keepalive_once(self, epoch: str) -> bool:
        endpoint = self.active_endpoint()
        invoker = self.endpoint_invoker
        if endpoint is None or not isinstance(invoker, KeepaliveInvokerPort):
            return False
        control = LLMStreamControl()
        task = asyncio.create_task(asyncio.to_thread(invoker.invoke_keepalive, endpoint, epoch, control))
        try:
            return await asyncio.shield(task)
        except asyncio.CancelledError:
            control.cancel("keepalive cancelled")
            self._track_detached_stream_task(task)
            raise

    def clear_keepalive(self) -> None:
        if isinstance(self.endpoint_invoker, KeepaliveInvokerPort):
            self.endpoint_invoker.clear_keepalive()

    def claim_keepalive_compact(self, epoch: str) -> bool:
        endpoint = self.active_endpoint()
        return bool(endpoint is not None and isinstance(self.endpoint_invoker, KeepaliveInvokerPort)
                    and self.endpoint_invoker.claim_keepalive_compact(endpoint, epoch))

    def keepalive_compact_valid(self, epoch: str) -> bool:
        endpoint = self.active_endpoint()
        return bool(endpoint is not None and isinstance(self.endpoint_invoker, KeepaliveInvokerPort)
                    and self.endpoint_invoker.keepalive_compact_valid(endpoint, epoch))

    def prompt_cache_reminder_snapshot(self) -> dict[str, Any]:
        if self._selection_store() is not None:
            invoker = self.endpoint_invoker
            assert isinstance(invoker, ShapeEndpointInvoker)
            host = invoker.native_model_host
            if host is None:
                raise LLMRequestPreparationError("native committed reminder owner unavailable")
            try:
                return host.read_catalogue_reminder(self.cache_profile_generation, now=time.monotonic())
            except NativeBudgetError as exc:
                if exc.code is BudgetCode.STALE_CATALOG:
                    raise LLMEndpointSpecStaleError(exc.diagnostic) from exc
                raise LLMRequestPreparationError(exc.diagnostic) from exc
        from pal.llm.cache_policy import resolve_mode
        from pal.llm.cache_reminder import reminder_binding
        from pal.llm.shapes.base import ShapeContext

        endpoint = self.active_endpoint()
        if endpoint is None:
            return {"eligible": False, "estimated": True, "reason": "no_active_endpoint"}
        selection = self.cache_policy_snapshot()[str(endpoint.endpoint_id)]
        context = ShapeContext(
            wire_shape=WireShape(endpoint.wire_shape), endpoint_id=endpoint.endpoint_id,
            model_id=endpoint.model_id, provider_id=endpoint.provider, base_url=endpoint.base_url,
            capabilities={"prompt_cache": selection["policy"]},
        )
        if resolve_mode(context) == "disabled":
            return {"eligible": False, "estimated": True, "reason": "cache_disabled"}
        cache = getattr(self.endpoint_invoker, "prompt_cache", None)
        snapshot = getattr(cache, "reminder_snapshot", None)
        if not callable(snapshot):
            return {}
        return dict(snapshot(
            logical_scope_id="pal:resident",
            binding=reminder_binding(
                endpoint_id=context.endpoint_id, model_id=context.model_id,
                provider_id=context.provider_id, wire_shape=context.wire_shape.value,
                base_url=context.base_url,
            ),
        ) or {})

    def prompt_cache_warm_deadline_snapshot(self) -> dict[str, Any]:
        prompt_cache = getattr(self.endpoint_invoker, "prompt_cache", None)
        snapshot = getattr(prompt_cache, "warm_deadline_snapshot", None)
        active_endpoint = self.active_endpoint()
        return (
            dict(
                snapshot(
                    logical_scope_id="pal:resident",
                    endpoint_id=(
                        str(active_endpoint.endpoint_id)
                        if active_endpoint is not None
                        else ""
                    ),
                )
                or {}
            )
            if callable(snapshot)
            else {}
        )

    def prompt_cache_confirmed_anchor_request(
        self,
        *,
        logical_scope_id: str = "pal:resident",
        endpoint_id: str = "",
    ) -> dict[str, Any]:
        prompt_cache = getattr(self.endpoint_invoker, "prompt_cache", None)
        snapshot = getattr(prompt_cache, "confirmed_anchor_request", None)
        active_endpoint = self.active_endpoint()
        resolved_endpoint_id = str(endpoint_id or "").strip() or (
            str(active_endpoint.endpoint_id)
            if active_endpoint is not None
            else ""
        )
        return (
            dict(
                snapshot(
                    logical_scope_id=str(logical_scope_id or "").strip(),
                    endpoint_id=resolved_endpoint_id,
                )
                or {}
            )
            if callable(snapshot)
            else {}
        )

    def prompt_cache_eligible_anchor_request(
        self,
        *,
        logical_scope_id: str = "pal:resident",
        endpoint_id: str = "",
    ) -> dict[str, Any]:
        """R3/S1 (review 95373ef): locally eligible anchor material.

        Local eligibility says the replayed bytes may be used to BUILD a
        same-source request; read evidence only says the provider once
        served them.  Ordinary autocompact uses this reader so an
        unconfirmed-but-locally-valid prefix is tried instead of silently
        switching to another cold source; the confirmed reader remains for
        diagnostics and explicit hot-only surfaces.  No prewarm, no extra
        provider call is issued here.
        """

        prompt_cache = getattr(self.endpoint_invoker, "prompt_cache", None)
        snapshot = getattr(prompt_cache, "eligible_anchor_request", None)
        active_endpoint = self.active_endpoint()
        resolved_endpoint_id = str(endpoint_id or "").strip() or (
            str(active_endpoint.endpoint_id)
            if active_endpoint is not None
            else ""
        )
        return (
            dict(
                snapshot(
                    logical_scope_id=str(logical_scope_id or "").strip(),
                    endpoint_id=resolved_endpoint_id,
                )
                or {}
            )
            if callable(snapshot)
            else {}
        )

    def cache_policy_snapshot(self) -> dict[str, Any]:
        if self._selection_store() is not None:
            invoker = self.endpoint_invoker
            assert isinstance(invoker, ShapeEndpointInvoker)
            host = invoker.native_model_host
            if host is None:
                raise LLMRequestPreparationError("native committed cache owner unavailable")
            try:
                return host.read_catalogue_cache_snapshot(self.cache_profile_generation)
            except NativeBudgetError as exc:
                if exc.code is BudgetCode.STALE_CATALOG:
                    raise LLMEndpointSpecStaleError(exc.diagnostic) from exc
                raise LLMRequestPreparationError(exc.diagnostic) from exc
        from pal.shared.json_values import thaw_json
        snapshots = {}
        for endpoint in self.endpoint_resolver.endpoints:
            policy = thaw_json((getattr(endpoint, "capabilities_blob", None) or {}).get("prompt_cache") or {})
            hook = self.model_hooks.hooks.get(str(endpoint.model_id))
            explicit = any(key in policy for key in ("mode", "cache_profile", "dialect", "protocol")) or policy.get("enabled") is False
            if not explicit and hook is not None and hook.cache_profile_ref:
                policy["cache_profile"] = hook.cache_profile_ref
                policy["origin"] = "model_hook"
            else:
                policy["origin"] = "endpoint" if policy else "default"
            policy["generation"] = str(self.cache_profile_generation)
            snapshots[str(endpoint.endpoint_id)] = {
                "model_id": str(endpoint.model_id), "provider": str(endpoint.provider),
                "wire_shape": str(endpoint.wire_shape), "base_url": str(endpoint.base_url or ""), "policy": policy,
            }
        return snapshots

    def _compile_request(
        self,
        endpoint: LLMEndpointModel,
        request: LLMRequestIR,
        *,
        check_replay: bool = True,
        count_native: bool = True,
        retain_for: Literal["generate", "auxiliary"] | None = None,
        stream_control: LLMStreamControl | None = None,
        switch_advice_host: NativeModelHost | None = None,
    ) -> PreparedLLMRequest:
        return _run_native_sync(self._compile_request_program(
            endpoint, request, check_replay=check_replay, count_native=count_native,
            stream_control=stream_control, poll_native=False, retain_for=retain_for, switch_advice_host=switch_advice_host))

    def _compile_request_program(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *, check_replay: bool = True,
        count_native: bool = True, stream_control: LLMStreamControl | None = None, poll_native: bool, retain_for: Literal["generate", "auxiliary"] | None = None,
        compact_preparation: NativeCompactPreparation | None = None,
        switch_advice_host: NativeModelHost | None = None,
        authorized_output_ceiling: int | None = None, generation_call: int = 0,
    ) -> Generator[NativePull, None, PreparedLLMRequest]:
        if switch_advice_host is not None and (check_replay or retain_for is not None or poll_native or compact_preparation is not None):
            raise LLMRequestPreparationError("Native switch advice cannot submit or retain generation")
        endpoint = LLMEndpointSpec.from_value(endpoint)
        if retain_for == "generate" and self._selection_store() is not None and not _is_stub_endpoint(endpoint):
            invoker = self.endpoint_invoker
            host = invoker.native_model_host if isinstance(invoker, ShapeEndpointInvoker) else None
            if host is None or not host.owns_generation_terminal:
                raise LLMRequestPreparationError("native catalogue generation terminal owner unavailable")
        endpoint_request = replace(request, model_hint=endpoint.model_id)
        if retain_for == "generate" and self._semantic_generation_owner():
            # The immutable role assignment and trusted Manager own the
            # actual preparation. Never perform provider-dependent work or
            # a second count before its semantic RPC.
            return PreparedLLMRequest(endpoint, endpoint_request, 0, 0)
        hooked = (
            endpoint_request
            if self._native_policy_owner() or bool(request.metadata.get("model_hooks_already_applied"))
            else self.model_adapters[endpoint.endpoint_id].apply(endpoint_request)
        )
        if (hooked.native_history_projection is not None
                and hooked.native_history_projection.source_messages is not hooked.messages):
            hooked = replace(hooked, native_history_projection=None)
        from pal.llm.prompt_cache import CacheProfileError, validate_cache_policy
        from pal.llm.shapes.base import ShapeContext
        snapshot = request.metadata.get("cache_policy_snapshot")
        if snapshot is None:
            snapshot = self.cache_policy_snapshot()
        selection = snapshot.get(str(endpoint.endpoint_id))
        expected_identity = (endpoint.model_id, endpoint.provider, endpoint.wire_shape, endpoint.base_url)
        if selection is None or tuple(selection.get(key) for key in ("model_id", "provider", "wire_shape", "base_url")) != expected_identity:
            raise CacheProfileError("endpoint identity changed after turn cache-policy snapshot")
        policy = dict(selection["policy"])
        hooked = replace(hooked, metadata={**dict(hooked.metadata), "cache_policy_selection": policy})
        selected_binding=None
        if self._native_model_required():
            assert isinstance(self.endpoint_invoker,ShapeEndpointInvoker)
            selected_binding=self.endpoint_invoker.model_binding_policy(endpoint,hooked.metadata,
                observe_cold=self._selection_store() is None)

        else:
            validate_cache_policy(ShapeContext(
                wire_shape=WireShape(endpoint.wire_shape), endpoint_id=endpoint.endpoint_id,
                model_id=endpoint.model_id, provider_id=endpoint.provider, base_url=endpoint.base_url,
                capabilities={"prompt_cache":policy},
            ))
            if hooked.request_instructions:
                from pal.llm.cache_capabilities import supports_request_instructions
                if not supports_request_instructions(endpoint.wire_shape,endpoint.model_id,endpoint.base_url,endpoint.capabilities_blob):
                    raise LLMRequestPreparationError("Endpoint does not support request-scoped instructions")
        settings = self._selection_store()
        if settings is not None:
            invoker = self.endpoint_invoker
            assert isinstance(invoker, ShapeEndpointInvoker)
            host = switch_advice_host or invoker.native_model_host
            if host is None:
                raise LLMRequestPreparationError("native catalogue request owner unavailable")
            replay_bindings = self._replay_bindings(endpoint)
            authored = replace(hooked, model_hint=endpoint.model_id, metadata={
                **dict(hooked.metadata), REPLAY_BINDINGS_KEY: replay_bindings,
            })
            # The binding policy above supplies the observer's cache facts.
            # Catalogue preparation owns semantic and generation admission;
            # it does not re-enter the compatibility route classifier.
            return (yield from self._prepare_catalogue_request_program(
                endpoint, authored, request, host, settings, check_replay=check_replay,
                count_native=count_native, poll_native=poll_native, retain_for=retain_for, control=stream_control,
                compact_preparation=compact_preparation, switch_advice=switch_advice_host is not None,
                authorized_output_ceiling=authorized_output_ceiling,
                check_history=selected_binding is not None and switch_advice_host is None,
                effort_updates=bool(selected_binding.wire_options.get("effort_updates")) if selected_binding is not None else None,
                generation_call=generation_call))
        policy = self._compile_generation_policy(endpoint, hooked.policy, request, check_replay=check_replay,
                                                 authorized_output_ceiling=authorized_output_ceiling)
        replay_bindings = self._replay_bindings(endpoint)
        prepared = replace(hooked, policy=policy, model_hint=endpoint.model_id, metadata={
            **dict(hooked.metadata), REPLAY_BINDINGS_KEY: replay_bindings,
        })
        # A prepared request has its replay bindings and effective policy.
        # Reuse its route decision when selecting the budget owner.
        stub = _is_stub_endpoint(endpoint)
        reason = None
        if not stub and self._native_model_required():
            assert isinstance(self.endpoint_invoker, ShapeEndpointInvoker)
            reason = self.endpoint_invoker.native_model_route(endpoint, prepared, check_semantics=False)
            direct = reason is NativeRouteReason.DIRECT
        else:
            direct = (not stub or switch_advice_host is None) and self._native_direct_for(endpoint, prepared)
        if not stub and not direct:
            if reason is not None:
                raise LLMRequestPreparationError(f"native-only request route is not admitted ({reason.value})")
            if (poll_native and isinstance(self.endpoint_invoker, ShapeEndpointInvoker) and self.endpoint_invoker.native_model_auto):
                raise LLMEndpointSpecStaleError("native request route changed during compilation")
        native_host = switch_advice_host
        if native_host is None and direct:
            assert isinstance(self.endpoint_invoker, ShapeEndpointInvoker)
            native_host = self.endpoint_invoker.native_model_host
        if native_host is not None:
            history_admission = None
            check_history = self._native_model_required() and selected_binding is not None and switch_advice_host is None
            if check_history and self._selection_store() is None:
                assert isinstance(self.endpoint_invoker, ShapeEndpointInvoker)
                history_admission = self.endpoint_invoker.native_history_admission(endpoint, selected_binding)
            replay_policy = self._native_replay_policy(
                endpoint, replay_bindings, check_replay=check_replay, host=native_host,
                effort_updates=bool(selected_binding.wire_options.get("effort_updates")) if selected_binding is not None else None,
                history_admission=history_admission)
            # Original and effective projections have separate authority.
            # Only an identical immutable message tuple can share a guard.
            if check_replay and request.messages is not prepared.messages:
                self._measure_native_budget(endpoint, request, replay_policy=without_replay_payload(replay_policy))
            result = yield from self._budget_program(
                endpoint, prepared, verify=check_replay and count_native, control=stream_control,
                poll_native=poll_native, replay_policy=replay_policy, retain_for=retain_for,
                compact_preparation=compact_preparation, host=native_host, switch_advice=switch_advice_host is not None,
            )
            return result

        if compact_preparation is not None:
            raise LLMRequestPreparationError("Native compact source route changed during preparation")
        from pal.llm.replay_acceptance import has_opaque_continuation, validate_native_for_send

        from pal.llm.effort_updates import incompatible_effort_update
        from pal.llm.cache_capabilities import supports_effort_updates
        effort_facts = {"endpoint_id": endpoint.endpoint_id, "model_id": endpoint.model_id,
                        "wire_shape": endpoint.wire_shape, "route_origin": self.route_identity(endpoint),
                        "capabilities": {**dict(endpoint.capabilities_blob or {}), REPLAY_BINDINGS_KEY: replay_bindings}, "thinking_levels": endpoint.thinking_levels_blob,
                        "supports_effort_updates": supports_effort_updates(endpoint.wire_shape, endpoint.model_id, endpoint.base_url, endpoint.capabilities_blob)}
        if check_replay and any(incompatible_effort_update(m, effort_facts) for m in (*request.messages, *prepared.messages)):
            raise LLMRequestPreparationError("Retained effort updates require semantic handoff on the previous route")

        # Hooks may transform the wire projection, but cannot erase the original
        # history's model binding and thereby bypass the replay guard.
        for message in (*request.messages, *prepared.messages):
            replay = message.replay
            if check_replay and is_native_window(message):
                validate_native_window(replay)
                if replay.payload[NATIVE_WINDOW_KEY]["origin"] != self.route_identity(endpoint):
                    raise LLMRequestPreparationError("Native compact history belongs to another model or service; hand off on the previous endpoint first")
            if check_replay and replay is not None and has_opaque_continuation(message) and not accepts_replay(replay,
                capabilities={REPLAY_BINDINGS_KEY: replay_bindings},
                wire_shape=WireShape(endpoint.wire_shape),
                endpoint_id=endpoint.endpoint_id, model_id=endpoint.model_id,
            ):
                raise LLMRequestPreparationError(
                    "History contains reasoning/replay bound to another model. "
                    "Complete /compact on the previous model before switching, or use /reset."
                )
        for message in prepared.messages:
            if message.replay is not None and has_opaque_continuation(message):
                validate_native_for_send(message)
        return (yield from self._budget_program(endpoint, prepared, verify=check_replay and count_native,
                                               control=stream_control, poll_native=poll_native))

    def _prepare_catalogue_request_program(
        self, endpoint: LLMEndpointSpec, authored: LLMRequestIR, original: LLMRequestIR,
        host: NativeModelHost, settings: NativeRuntimeSettingsRepository, *,
        check_replay: bool, count_native: bool, poll_native: bool,
        retain_for: Literal["generate", "auxiliary"] | None, control: LLMStreamControl | None,
        compact_preparation: NativeCompactPreparation | None, switch_advice: bool,
        authorized_output_ceiling: int | None, check_history: bool, effort_updates: bool | None,
        generation_call: int = 0,
    ) -> Generator[NativePull, None, PreparedLLMRequest]:
        fields, effective = self._catalogue_policy_fields(endpoint, authored.policy, original, settings, check_replay=check_replay)
        digest = self._native_boundary_config_digest(endpoint)
        generation = self.cache_profile_generation
        scope, boundary = ((_SWITCH_HISTORY_SCOPE, "") if switch_advice else self._native_budget_key(endpoint, authored, host))
        verify = check_replay and count_native
        limits = NativeCatalogueBudgetLimits(self.safety_margin_tokens, verify,
            authored.metadata.get("purpose") == "memory_compaction_engine" and bool(authored.metadata.get("compaction_policy")))
        retain_generate = retain_for == "generate" or (retain_for == "auxiliary" and host.retains_aux_input)
        retain_usage = retain_for == "generate" and not authored.metadata.get("compaction_policy")
        # Strict model hooks never replace the admitted message sequence.
        if check_replay and authored.messages is not original.messages:
            raise LLMRequestPreparationError("native catalogue preparation changed the admitted message identity")
        try:
            decision, guard, native = host.prepare_catalogue_request(
                endpoint.endpoint_id, digest, generation, scope, boundary, authored, fields, limits,
                authorized_output_ceiling=authorized_output_ceiling, persist=check_replay,
                check_route=check_replay, check_history=check_history, effort_updates=effort_updates,
                retain_usage=retain_usage, retain_generate=retain_generate, compact_preparation=compact_preparation,
                generation_call=generation_call)
            effective_policy = self._decode_policy_decision(endpoint, authored.policy, decision, effective)
            if guard is None or native is None:
                raise LLMRequestPreparationError("native catalogue preparation omitted its prepared input")
            prepared = replace(authored, policy=effective_policy)
            measured = host.catalogue_budget_receipt(endpoint.endpoint_id, scope, boundary, prepared, native,
                retain_usage=retain_usage, retain_generate=retain_generate)
        except NativeBudgetError as exc:
            translated = self._native_budget_failure(exc)
            if translated is exc:
                raise
            raise translated from exc
        result = yield from self._budget_program(endpoint, prepared, verify=verify, control=control,
            poll_native=poll_native, retain_for=retain_for, host=host, switch_advice=switch_advice,
            measured_override=measured)
        return replace(result, native_replay_guard=guard) if switch_advice else result

    def _compile_generation_policy(
        self, endpoint: LLMEndpointSpec, policy: GenerationPolicyIR, request: LLMRequestIR, *, check_replay: bool,
        authorized_output_ceiling: int | None = None,
    ) -> GenerationPolicyIR:
        invoker = self.endpoint_invoker
        host = invoker.native_model_host if isinstance(invoker, ShapeEndpointInvoker) and invoker.native_direct_projection else None
        settings = self._selection_store()
        if settings is not None and host is not None:
            compiled, _ = self._compile_catalog_generation_policy(endpoint, policy, request, host, settings, check_replay=check_replay,
                                                                 authorized_output_ceiling=authorized_output_ceiling)
            return compiled
        if authorized_output_ceiling is not None:
            endpoint = replace(endpoint, max_output_tokens=authorized_output_ceiling)
        compiler = host.compile_policy if host is not None else None
        if compiler is not None:
            return self._compile_native_generation_policy(endpoint, policy, request, compiler, check_replay=check_replay)
        level = policy.thinking_level
        levels = endpoint.thinking_levels_blob
        budget = policy.thinking_budget_tokens
        reasoning_context = policy.reasoning_context
        if reasoning_context is None:
            reasoning_context = (endpoint.capabilities_blob or {}).get("reasoning_context")
        if reasoning_context is not None and endpoint.wire_shape != WireShape.OPENAI_RESPONSE.value:
            raise LLMRequestPreparationError("reasoning_context is only supported by openai_response")
        if policy.thinking_selection == "lowest_supported":
            level = next(item for item in ThinkingLevel if item.value in levels)
            budget = None
        elif level is None:
            # Core freezes settings when it admits a logical turn. Every
            # later round, preflight, and retry must honor that same snapshot.
            turn_levels = request.metadata.get("think_levels")
            if isinstance(turn_levels, Mapping) and endpoint.endpoint_id in turn_levels:
                effective = turn_levels[endpoint.endpoint_id]
                if effective not in levels:
                    raise LLMRequestPreparationError(
                        f"turn thinking_level={effective!r} is not declared by endpoint "
                        f"{endpoint.endpoint_id}; available={list(levels)}"
                    )
            else:
                effective = self._effective_thinking_level(endpoint, persist=check_replay)
            level = ThinkingLevel(effective) if effective else None
        if level is not None and level.value not in levels:
            raise LLMRequestPreparationError(
                f"thinking_level={level.value!r} is not declared by endpoint "
                f"{endpoint.endpoint_id}; available={list(levels)}"
            )
        max_output = min(policy.max_output_tokens, OUTPUT_LIMIT)
        if endpoint.max_output_tokens is not None:
            max_output = min(max_output, int(endpoint.max_output_tokens))
        if budget is not None:
            if endpoint.wire_shape != WireShape.ANTHROPIC_MESSAGES.value:
                raise LLMRequestPreparationError(
                    "thinking_budget_tokens is only supported by anthropic_messages"
                )
            if level == ThinkingLevel.OFF or not 1024 <= budget < max_output:
                raise LLMRequestPreparationError(
                    "manual thinking requires a non-off level and "
                    "1024 <= thinking_budget_tokens < effective max_output_tokens"
                )
        return replace(
            policy,
            max_output_tokens=max_output,
            thinking_level=level,
            thinking_budget_tokens=budget,
            reasoning_context=reasoning_context,
            thinking_selection="configured",
        )

    @staticmethod
    def _policy_request_fields(endpoint: LLMEndpointSpec, policy: GenerationPolicyIR, request: LLMRequestIR) -> tuple[CatalogPolicyRequest, Any]:
        levels, contexts = _POLICY_LEVELS, _POLICY_CONTEXTS
        turn_levels = request.metadata.get("think_levels")
        snapshot = isinstance(turn_levels, Mapping) and endpoint.endpoint_id in turn_levels
        effective = turn_levels[endpoint.endpoint_id] if snapshot else None
        status = 0
        selected = 0
        if policy.thinking_level is None and policy.thinking_selection != "lowest_supported" and snapshot:
            if effective is None or effective not in levels:
                status = 1
            else:
                status = 2
                selected = levels.index(effective)
        ceiling = (1 << 64) - 1
        return (min(policy.max_output_tokens, ceiling), levels.index(policy.thinking_level),
                min(policy.thinking_budget_tokens or 0, ceiling), contexts.index(policy.reasoning_context),
                policy.thinking_selection == "lowest_supported", status, selected), effective

    def _catalogue_policy_fields(self, endpoint: LLMEndpointSpec, policy: GenerationPolicyIR, request: LLMRequestIR,
                                 settings: NativeRuntimeSettingsRepository, *, check_replay: bool) -> tuple[CatalogPolicyRequest, Any]:
        fields, effective = self._policy_request_fields(endpoint, policy, request)
        # A plugin's explicit staged settings transaction is a distinct owner.
        # It must contribute its staged selection, never commit a hidden repair.
        if settings.has_staged_settings and fields[-2] == 0 and fields[1] == 0 and not fields[4]:
            effective = self._effective_thinking_level(endpoint, persist=check_replay)
            fields = (*fields[:-2], 2, _POLICY_LEVELS.index(effective))
        return fields, effective

    def _compile_catalog_generation_policy(
        self, endpoint: LLMEndpointSpec, policy: GenerationPolicyIR, request: LLMRequestIR,
        host: NativeModelHost, settings: NativeRuntimeSettingsRepository, *, check_replay: bool,
        authorized_output_ceiling: int | None, check_history: bool = False, effort_updates: bool | None = None,
    ) -> tuple[GenerationPolicyIR, NativeReplayGuard]:
        fields, effective = self._catalogue_policy_fields(endpoint, policy, request, settings, check_replay=check_replay)
        try:
            decision, guard = host.compile_catalog_admission(
                endpoint.endpoint_id, self._native_boundary_config_digest(endpoint), self.cache_profile_generation,
                fields, authorized_output_ceiling=authorized_output_ceiling, persist=check_replay, check_route=check_replay,
                check_history=check_history, effort_updates=effort_updates)
        except NativeBudgetError as exc:
            if exc.code is BudgetCode.STALE_CATALOG:
                raise LLMEndpointSpecStaleError(exc.diagnostic) from exc
            raise LLMRequestPreparationError(exc.diagnostic) from exc
        compiled = self._decode_policy_decision(endpoint, policy, decision, effective)
        if guard is None:
            raise LLMRequestPreparationError("native catalogue omitted its replay authority")
        return compiled, guard

    def _compile_native_generation_policy(
        self, endpoint: LLMEndpointSpec, policy: GenerationPolicyIR, request: LLMRequestIR,
        compiler: Callable[[RequestPolicyValue], RequestPolicyDecision | RetainedPolicyDecision], *, check_replay: bool,
    ) -> GenerationPolicyIR:
        self._thinking_levels(endpoint)
        fields, effective = self._policy_request_fields(endpoint, policy, request)
        ceiling = (1 << 64) - 1
        inputs: RequestPolicyValue = (
            endpoint.thinking_mask, min(endpoint.max_output_tokens or 0, ceiling),
            endpoint.wire_shape == WireShape.ANTHROPIC_MESSAGES.value,
            endpoint.wire_shape == WireShape.OPENAI_RESPONSE.value,
            _POLICY_CONTEXTS.index(endpoint.capabilities_blob.get("reasoning_context")), *fields,
        )
        decision = compiler(inputs)
        if decision[0] == RequestPolicyCode.CONFIGURED_LEVEL_REQUIRED:
            effective = self._effective_thinking_level(endpoint, persist=check_replay)
            decision = compiler((*inputs[:-2], 2, _POLICY_LEVELS.index(effective)))
        return self._decode_policy_decision(endpoint, policy, decision, effective)

    @staticmethod
    def _decode_policy_decision(endpoint: LLMEndpointSpec, policy: GenerationPolicyIR,
                                decision: RequestPolicyDecision | RetainedPolicyDecision, effective: Any) -> GenerationPolicyIR:
        levels, contexts = _POLICY_LEVELS, _POLICY_CONTEXTS
        code, output, level, budget, context = decision[:5]
        if code == RequestPolicyCode.OK:
            effective_policy = replace(policy, max_output_tokens=output, thinking_level=levels[level],
                                       thinking_budget_tokens=budget or None, reasoning_context=contexts[context],
                                       thinking_selection="configured")
            if len(decision) == 6:
                if decision[5] is None:
                    raise LLMRequestPreparationError("Native policy compiler omitted its effective settings")
                object.__setattr__(effective_policy, "native_policy_pin", decision[5])
            return effective_policy
        declared = list(endpoint.thinking_levels_blob)
        if code == RequestPolicyCode.INVALID_SNAPSHOT:
            raise LLMRequestPreparationError(
                f"turn thinking_level={effective!r} is not declared by endpoint "
                f"{endpoint.endpoint_id}; available={declared}"
            )
        if code == RequestPolicyCode.INVALID_LEVEL:
            raise LLMRequestPreparationError(
                f"thinking_level={policy.thinking_level.value!r} is not declared by endpoint "
                f"{endpoint.endpoint_id}; available={declared}"
            )
        if code == RequestPolicyCode.UNSUPPORTED_CONTEXT:
            raise LLMRequestPreparationError("reasoning_context is only supported by openai_response")
        if code == RequestPolicyCode.UNSUPPORTED_BUDGET:
            raise LLMRequestPreparationError("thinking_budget_tokens is only supported by anthropic_messages")
        if code == RequestPolicyCode.INVALID_BUDGET:
            raise LLMRequestPreparationError(
                "manual thinking requires a non-off level and "
                "1024 <= thinking_budget_tokens < effective max_output_tokens"
            )
        raise LLMRequestPreparationError("native generation policy refused its endpoint limits")

    @staticmethod
    def _boundary_scope(request):
        return (request.metadata.get("projection_scope_id") or request.logical_scope_id
                or request.metadata.get("prompt_cache_scope_id"))

    def _boundary_key(self, endpoint, request):
        scope = self._boundary_scope(request)
        if not scope:
            return None
        return (scope, self.cache_profile_generation, self._endpoint_config_digest(endpoint),
                request.policy.tool_choice, request.policy.thinking_level, request.policy.thinking_budget_tokens)

    def _native_route_request(self, endpoint, request: LLMRequestIR | None) -> LLMRequestIR | None:
        if request is None or REPLAY_BINDINGS_KEY in request.metadata:
            return request
        bindings = self._replay_bindings(endpoint)
        return replace(request, metadata={**request.metadata, REPLAY_BINDINGS_KEY: bindings})

    def _native_direct_for(self, endpoint, request: LLMRequestIR | None = None, *, allow_marker_generation: bool = True) -> bool:
        invoker = self.endpoint_invoker
        if not isinstance(invoker, ShapeEndpointInvoker) or not invoker.native_direct_projection:
            return False
        if not invoker.native_model_auto:
            return True
        if invoker.native_model_required:
            if self._selection_store() is not None:
                return invoker.native_model_host is not None
            return invoker.native_model_route(endpoint, self._native_route_request(endpoint, request),
                allow_marker_generation=allow_marker_generation, check_semantics=False) is NativeRouteReason.DIRECT
        return invoker.native_direct_for(endpoint, self._native_route_request(endpoint, request), allow_marker_generation=allow_marker_generation)

    def _native_model_required(self) -> bool:
        return isinstance(self.endpoint_invoker, ShapeEndpointInvoker) and self.endpoint_invoker.native_model_required

    def _semantic_generation_owner(self) -> bool:
        invoker = self.endpoint_invoker
        return isinstance(invoker, SemanticGenerationInvokerPort) and invoker.owns_logical_generation

    def _native_policy_owner(self) -> bool:
        invoker = self.endpoint_invoker
        return self._native_model_required() or (isinstance(invoker, SemanticRetryInvokerPort) and invoker.owns_logical_retry)

    def _native_program_for(self, request: LLMRequestIR, *, projection=None, generation_plan=None) -> bool:
        invoker = self.endpoint_invoker
        if not isinstance(invoker, ShapeEndpointInvoker) or invoker.native_model_host is None:
            return False
        if invoker.native_model_required or not invoker.native_model_auto:
            return True
        if projection is not None or generation_plan is not None:
            return False  # immutable compatibility projection
        endpoints = self._enabled_endpoints(request)
        return bool(endpoints) and all(invoker.native_model_for(endpoint, self._native_route_request(endpoint, request))
                                       for endpoint in endpoints)

    def _native_replay_policy(self, endpoint, replay_bindings, *, check_replay: bool, host: NativeModelHost | None = None,
                              effort_updates: bool | None = None,
                              history_admission: NativeHistoryAdmission | None = None, check_history: bool = False) -> ReplayGuard:
        if host is not None and host.retains_replay_guard:
            if self._selection_store() is not None:
                guard = host.prepare_catalog_replay_guard(
                    endpoint.endpoint_id, self._native_boundary_config_digest(endpoint), self.cache_profile_generation,
                    check_route=check_replay, effort_updates=effort_updates, check_history=check_history)
            else:
                guard = host.prepare_replay_guard(endpoint, tuple((shape, ep, model) for shape, ep, model in replay_bindings),
                                                 check_route=check_replay, effort_updates=effort_updates)
            return replace(guard, history=history_admission)
        if history_admission is not None or check_history:
            raise LLMRequestPreparationError("native history admission owner unavailable")
        from pal.llm.cache_capabilities import supports_effort_updates
        origin = self.route_identity(endpoint)
        return {
            "endpoint_id": endpoint.endpoint_id, "model_id": endpoint.model_id,
            "wire_shape": endpoint.wire_shape, "route_origin": origin,
            "bindings": replay_bindings,
            "aliases": [alias for alias, fingerprint in endpoint.capabilities_blob.get("replay_endpoint_aliases", {}).items()
                        if fingerprint == origin],
            "thinking_levels": endpoint.thinking_levels_blob,
            "effort_updates": effort_updates if effort_updates is not None else supports_effort_updates(endpoint.wire_shape,endpoint.model_id,
                                                        endpoint.base_url,endpoint.capabilities_blob),
            "check_route": check_replay, "check_payload": True,
        }

    def _native_budget_limits(self, endpoint, request, *, verify: bool, price, counter) -> BudgetLimits:
        compact = request.metadata.get("purpose") == "memory_compaction_engine" and bool(request.metadata.get("compaction_policy"))
        if self._selection_store() is not None:
            return NativeCatalogueBudgetLimits(self.safety_margin_tokens, verify, compact)
        return NativeBudgetLimits(
            window=self._route_physical_window(endpoint), max_input=self._route_max_input(endpoint) or 0,
            reserved_output=min(request.policy.max_output_tokens, OUTPUT_LIMIT), safety_margin=self.safety_margin_tokens,
            standard=price or 0, watermark=endpoint.context_window or 0, verify=verify, counter=bool(counter),
            compact=compact,
        )

    def _compact_successor_context(self, endpoint: LLMEndpointSpec, original: LLMRequestIR, compiled: LLMRequestIR,
                                   adapter, *, pending: bool) -> NativeCompactSuccessorContext | None:
        # Only the already-admitted compiled projection is reusable. Authored
        # hooks or changed external policy require the ordinary compiler before
        # any successor operation is opened, never after a native refusal.
        if self.model_adapters.get(endpoint.endpoint_id) is not adapter:
            return None
        hook = adapter.hook
        if pending and not original.metadata.get("model_hooks_already_applied") and (
            type(adapter) is not BoundModelAdapter or type(hook) not in (ModelHook, ModelAdapter)
            or hook.adjust_messages is not None or hook.adjust_tools is not None or hook.developer_instructions
        ):
            return None
        snapshot = original.metadata.get("cache_policy_snapshot")
        if snapshot is None:
            snapshot = self.cache_policy_snapshot()
        selection = snapshot.get(endpoint.endpoint_id)
        identity = (endpoint.model_id, endpoint.provider, endpoint.wire_shape, endpoint.base_url)
        if (selection is None or tuple(selection.get(key) for key in ("model_id", "provider", "wire_shape", "base_url")) != identity
                or thaw_json(selection["policy"]) != thaw_json(compiled.metadata.get("cache_policy_selection"))):
            return None
        bindings = self._replay_bindings(endpoint)
        if bindings != thaw_json(compiled.metadata.get(REPLAY_BINDINGS_KEY, ())):
            return None
        policy = original.policy
        levels = original.metadata.get("think_levels")
        if (policy.thinking_level is None and policy.thinking_selection != "lowest_supported"
                and not (isinstance(levels, Mapping) and endpoint.endpoint_id in levels)):
            selected = self._effective_thinking_level(endpoint)
            if selected != (compiled.policy.thinking_level.value if compiled.policy.thinking_level is not None else None):
                return None
        host = self._native_budget_host(endpoint, compiled)
        scope, boundary = self._native_budget_key(endpoint, compiled, host)
        limits = self._native_budget_limits(endpoint, compiled, verify=False,
            price=self._route_standard_input(endpoint), counter=adapter.input_counter)
        effort_updates=(bool(self.endpoint_invoker.model_binding_policy(endpoint,compiled.metadata).wire_options.get("effort_updates"))
                        if self._native_model_required() and isinstance(self.endpoint_invoker,ShapeEndpointInvoker) else None)
        return NativeCompactSuccessorContext(scope,boundary,self._native_replay_policy(endpoint,bindings,check_replay=True,host=host,
            effort_updates=effort_updates),limits)

    def _native_budget_host(self, endpoint, request: LLMRequestIR | None = None) -> NativeModelHost | None:
        invoker = self.endpoint_invoker
        if self._native_model_required() and isinstance(invoker, ShapeEndpointInvoker):
            if self._selection_store() is not None:
                return invoker.native_model_host
            if invoker.native_model_route(endpoint, self._native_route_request(endpoint, request), check_semantics=False) is NativeRouteReason.DIRECT:
                return invoker.native_model_host
            return None
        if self._native_direct_for(endpoint, request):
            assert isinstance(invoker, ShapeEndpointInvoker)
            return invoker.native_model_host
        return None

    def _native_budget_key(self, endpoint, request, host: NativeModelHost | None) -> tuple[str, NativeBoundaryValue]:
        scope = self._boundary_scope(request)
        if not scope:
            return "", ""
        generation = self.cache_profile_generation
        if (host is not None and host.retains_boundary_profile and type(scope) is str
                and type(generation) is int and 0 < generation < 2**64):
            # Effective policy belongs to the measured native request,
            # not to the Python cache key. Pass only live profile identity.
            return scope, (generation, self._native_boundary_config_digest(endpoint))
        key = self._boundary_key(endpoint, request)
        return str(key[0]), json.dumps(key, ensure_ascii=False, allow_nan=False, separators=(",", ":"))

    def _measure_native_budget(self, endpoint, request, *, replay_policy=None, host: NativeModelHost | None = None,
                               limits: BudgetLimits | None = None, retain_usage: bool = False, retain_generate: bool = False,
                               compact_preparation: NativeCompactPreparation | None = None, switch_advice: bool = False):
        if switch_advice and (retain_usage or retain_generate or compact_preparation is not None):
            raise LLMRequestPreparationError("Native switch measurement cannot retain a generation or usage boundary")
        if host is None:
            host = self._native_budget_host(endpoint, request)
        if host is None:
            raise RuntimeError("native budget host unavailable")
        scope, boundary = ((_SWITCH_HISTORY_SCOPE, "") if switch_advice else self._native_budget_key(endpoint, request, host))
        try:
            if limits is not None:
                return host.measure_budget(endpoint.endpoint_id, scope, boundary, request, replay_policy=replay_policy, limits=limits, retain_usage=retain_usage, retain_generate=retain_generate,
                                           compact_preparation=compact_preparation)
            return host.measure_budget(endpoint.endpoint_id, scope, boundary, request, replay_policy=replay_policy)
        except NativeBudgetError as exc:
            translated = self._native_budget_failure(exc)
            if translated is exc:
                raise
            raise translated from exc

    @staticmethod
    def _native_budget_failure(exc: NativeBudgetError) -> Exception:
        if exc.code is BudgetCode.STALE_CATALOG:
            return LLMEndpointSpecStaleError(exc.diagnostic)
        if exc.code is BudgetCode.REQUEST_FEATURE:
            if exc.diagnostic == "request-scoped instructions not supported":
                return LLMRequestPreparationError("Endpoint does not support request-scoped instructions")
            return LLMRequestPreparationError(f"native-only request route is not admitted (request_features): {exc.diagnostic}")
        if exc.code is BudgetCode.HISTORY_FEATURE:
            return LLMRequestPreparationError(f"native-only request route is not admitted (history_features): {exc.diagnostic}")
        if exc.code is BudgetCode.EFFORT_BINDING:
            return LLMRequestPreparationError("Retained effort updates require semantic handoff on the previous route")
        if exc.code is BudgetCode.WINDOW_SCHEMA:
            return ValueError("invalid native compaction window")
        if exc.code is BudgetCode.WINDOW_ORIGIN:
            return LLMRequestPreparationError("Native compact history belongs to another model or service; hand off on the previous endpoint first")
        if exc.code is BudgetCode.OPAQUE_BINDING:
            return LLMRequestPreparationError(
                "History contains reasoning/replay bound to another model. "
                "Complete /compact on the previous model before switching, or use /reset.")
        if exc.code is BudgetCode.REPLAY_PAYLOAD:
            return ProviderResponseHookError("Native continuation cannot be replayed: " + exc.diagnostic)
        return exc

    def _remember_usage(self, endpoint, request, response, prefix: NativeUsagePrefix | None = None):
        usage = response.usage
        if (response.provider_response_count != 1 or request.metadata.get("compaction_policy")
                or usage.usage_anomaly or response.finish_reason not in {LLMFinishReason.STOP, LLMFinishReason.TOOL_CALLS, LLMFinishReason.LENGTH}
                or not usage.has("input_tokens") or not usage.has("output_tokens")):
            return
        if not self._boundary_scope(request):
            return
        if (host := self._native_budget_host(endpoint, request)) is not None:
            scope, boundary = self._native_budget_key(endpoint, request, host)
            try:
                host.remember_budget(endpoint.endpoint_id, scope, boundary, request, response.message,
                                     usage.input_tokens + usage.output_tokens, usage_prefix=prefix)
            except (NativeBudgetError, NativeModelMountError) as exc:
                # Usage is advisory, not a second provider settlement.
                # Report refusal; do not fabricate a boundary or fail a
                # response whose provider operation has already joined.
                self._emit("llm_native_budget_boundary_refused", endpoint=endpoint, reason=exc.code.name.lower())
            return
        key = self._boundary_key(endpoint, request)
        prefix = tuple(message_fingerprint(m) for m in (*request.messages, response.message))
        if len(self._usage_boundaries) >= 256 and key not in self._usage_boundaries:
            self._usage_boundaries.pop(next(iter(self._usage_boundaries), None), None)
        self._usage_boundaries[key] = UsageBoundary(prefix, request.tools, request.policy.reasoning_context,
                                                     usage.input_tokens + usage.output_tokens, request.request_instructions)

    def _budget_request(self, endpoint, request, *, verify, control=None):
        return _run_native_sync(self._budget_program(endpoint, request, verify=verify, control=control, poll_native=False))

    def _budget_program(self, endpoint, request, *, verify, control=None,
                        poll_native: bool, replay_policy=None, retain_for: Literal["generate", "auxiliary"] | None = None,
                        compact_preparation: NativeCompactPreparation | None = None,
                        host: NativeModelHost | None = None, switch_advice: bool = False,
                        measured_override: NativeBudgetReceipt | None = None) -> Generator[NativePull, None, PreparedLLMRequest]:
        price = self._route_standard_input(endpoint)
        counter = self.model_adapters[endpoint.endpoint_id].input_counter
        if host is None:
            host = self._native_budget_host(endpoint, request)
        if compact_preparation is not None and host is None:
            raise LLMRequestPreparationError("Native compact source route changed during preparation")
        plan = None
        if host is not None:
            if measured_override is not None:
                measured = measured_override
                plan = measured.plan
                if plan is None:
                    raise NativeBudgetError(BudgetCode.INVALID, "native catalogue omitted its budget plan")
            else:
                limits = None
                if host.plans_budget:
                    limits = self._native_budget_limits(endpoint, request, verify=verify, price=price, counter=counter)
                measured = self._measure_native_budget(endpoint, request, host=host, replay_policy=replay_policy, limits=limits,
                                                       retain_generate=retain_for == "generate" or (retain_for == "auxiliary" and host.retains_aux_input),
                                                       retain_usage=retain_for == "generate" and not request.metadata.get("compaction_policy"),
                                                       compact_preparation=compact_preparation, switch_advice=switch_advice)
                plan = measured.plan
                if limits is not None and plan is None:
                    raise NativeBudgetError(BudgetCode.INVALID, "native measurement omitted its requested policy")
            estimate, growth, baseline = measured.estimate, measured.growth, measured.baseline
            matched, native, uncertain = measured.matched, measured.native_window, measured.uncertain
        else:
            boundary = self._usage_boundaries.get(self._boundary_key(endpoint, request))
            tail = boundary.tail(request) if boundary else None
            delta = replace(request, messages=tail, tools=(),
                            request_instructions="" if request.request_instructions == boundary.request_instructions else request.request_instructions) if tail is not None else request
            growth = _estimate_request_tokens(delta) if delta.messages or delta.tools or delta.request_instructions else 0
            matched = tail is not None
            baseline = boundary.tokens if matched else 0
            estimate = growth + baseline
            native = request_has_native_window(request)
            uncertain = request_has_image_input(delta)
        admission = plan.advice if measured_override is not None and plan is not None else None
        if plan is not None:
            physical, target, action, premium = plan.physical, plan.target, plan.action, plan.premium
        else:
            physical = self._physical_input_budget(endpoint, request.policy.max_output_tokens)
            target = min((cap for cap in (physical, price, endpoint.context_window) if cap), default=0)
            margin = min(self.safety_margin_tokens, max(1024, self._route_physical_window(endpoint) // 20))
            near = target and estimate + 3 * growth >= max(1, target - margin)
            action = BudgetCountAction.LOCAL
            if verify and counter and (near or uncertain or (native and not matched)):
                action = BudgetCountAction.REQUIRED if native and not matched else BudgetCountAction.PROBE
            elif verify and price and not counter and price <= (physical or price):
                target = min(target, max(1, price - margin))
            premium = False
        details = {"local_input_tokens": estimate, "increment_tokens": growth, "baseline_tokens": baseline,
                   "standard_input_limit": price, "physical_input_budget": physical, "compact_watermark": endpoint.context_window,
                   "budget_source": "usage_delta" if matched else "local"}
        if action is not BudgetCountAction.LOCAL:
            if plan is not None and host.owns_initial_count_settlement:
                # The FF count owner decides from the original admission
                # terms, retaining both missing-provider and actual-provider
                # evidence. Neither a Python exception nor an auxiliary
                # route mismatch is an implicit successful count.
                count = yield from self._count_native_program(endpoint, request, control=control,
                                                               poll_native=poll_native, budget_plan=plan)
                estimate, target, premium = count.input_tokens, count.target, count.premium
                if measured_override is not None:
                    admission = count.advice
                if count.count_failure is not None:
                    failure = count.count_failure
                    details.update(budget_source="local_after_count_failure",
                                   count_error=type(native_failure_exception(failure)).__name__,
                                   count_failure_kind=failure.kind.name.lower(),
                                   count_failure_extent=failure.extent.name.lower(),
                                   count_http_status=failure.http_status)
                else:
                    details["budget_source"] = "provider"
            else:
                if self._native_model_required():
                    raise LLMRequestPreparationError("native-only count settlement unavailable")
                try:
                    if plan is not None and host.joins_budget_count:
                        count = yield from self._count_native_program(endpoint, request, control=control, poll_native=poll_native, budget_plan=plan)
                    else:
                        count = yield from self._count_native_program(endpoint, request, control=control, poll_native=poll_native)
                except Exception as exc:
                    if action is BudgetCountAction.REQUIRED or (control and control.cancelled):
                        raise
                    count = None
                    details.update(budget_source="local_after_count_failure", count_error=type(exc).__name__)
                else:
                    details["budget_source"] = "provider"
                if isinstance(count, NativeBudgetCounted):
                    estimate, target, premium = count.input_tokens, count.target, count.premium
                elif plan is not None:
                    estimate, target, premium = host.settle_budget(plan, count)
                elif count is not None:
                    estimate = count
                else:
                    estimate = max(estimate, target + 1) if uncertain else estimate + 3 * growth + margin
        if (plan is None and request.metadata.get("purpose") == "memory_compaction_engine" and request.metadata.get("compaction_policy")
                and price and estimate > price and details["budget_source"] != "local_after_count_failure"):
            premium, target = True, physical
        if premium:
            details["premium_compact"] = True
        if measured_override is not None and (admission is None or admission.reserved_output != request.policy.max_output_tokens):
            raise LLMRequestPreparationError("native catalogue omitted its final generation budget advice")
        return PreparedLLMRequest(endpoint, request, estimate, target, details,
                                  measured.usage_prefix if host is not None else None,
                                  measured.generation_input if host is not None else None,
                                  native_budget_advice=admission)

    def _enabled_endpoints(self, request: LLMRequestIR | None) -> list[LLMEndpointModel]:
        metadata = dict(request.metadata) if request is not None else {}
        return self._enabled_endpoints_for_preference(
            preferred_endpoint_id=str(metadata.get("preferred_endpoint_id") or "").strip() or None,
            preferred_endpoint_source=str(metadata.get("preferred_endpoint_source") or "").strip() or None,
            endpoint_fallback_policy=str(metadata.get("endpoint_fallback_policy") or "").strip() or None,
            requires_vision=request is not None and request_has_image_input(request),
        )

    def _enabled_endpoints_for_preference(
        self,
        *,
        preferred_endpoint_id: str | None = None,
        preferred_endpoint_source: str | None = None,
        endpoint_fallback_policy: str | None = None,
        requires_vision: bool = False,
    ) -> list[LLMEndpointModel]:
        # Legacy metadata is accepted but cannot enable endpoint fallback.
        if self._selection_store() is not None:
            invoker = self.endpoint_invoker
            assert isinstance(invoker, ShapeEndpointInvoker)
            host = invoker.native_model_host
            if host is None:
                raise LLMRequestPreparationError("native catalogue route owner unavailable")
            preferred = str(preferred_endpoint_id).strip() if preferred_endpoint_id else None
            if preferred == "":
                return []
            try:
                selected = host.select_catalogue_route(
                    self.cache_profile_generation, preferred, requires_vision=requires_vision)
            except NativeBudgetError as exc:
                if exc.code is BudgetCode.STALE_CATALOG:
                    raise LLMEndpointSpecStaleError(exc.diagnostic) from exc
                raise LLMRequestPreparationError(exc.diagnostic) from exc
            if selected is None:
                return []
            endpoint = self._endpoint_by_id(selected)
            if endpoint is None:
                raise LLMEndpointSpecStaleError("native catalogue endpoint missing from its facade snapshot")
            return [endpoint]
        selected = str(preferred_endpoint_id or self.active_endpoint_id or "").strip()
        endpoint = self.endpoint_resolver.lookup(selected, requires_vision=requires_vision)
        return [endpoint] if endpoint is not None else []

    def _effort_declaration(self, endpoint: LLMEndpointModel) -> EffortDeclaration:
        declared = LLMEndpointSpec.from_value(endpoint).thinking_levels_blob
        allowed = None
        if self._native_model_required() and not _is_stub_endpoint(endpoint):
            invoker = self.endpoint_invoker
            assert isinstance(invoker, ShapeEndpointInvoker)
            allowed = invoker.model_binding_policy(endpoint, {}, require_hook=False).effort_allowed_levels
        default = str(getattr(endpoint, "default_thinking_level", None) or "")
        return endpoint.endpoint_id, declared, allowed, default

    def _native_effort_setting(self, endpoint: LLMEndpointModel, persisted: str | None, *, persist: bool = False) -> tuple[tuple[str, ...], str | None, bool]:
        invoker = self.endpoint_invoker
        assert isinstance(invoker, ShapeEndpointInvoker)
        host = invoker.native_model_host
        if host is None or host.resolve_effort_setting is None:
            raise RuntimeError("native model effort setting owner unavailable")
        _, declared, allowed, default = self._effort_declaration(endpoint)
        if persisted is None:
            assert isinstance(self.settings_repository, NativeRuntimeSettingsRepository)
            code, effective, needs_persistence = self.settings_repository.resolve_model_effort(
                endpoint.endpoint_id, declared, allowed, default, persist=persist)
        else:
            code, effective, needs_persistence = host.resolve_effort_setting((declared, allowed, persisted, default))
        if code != 0:
            raise ValueError(f"endpoint {endpoint.endpoint_id} declares unsupported thinking levels; allowed: {', '.join(allowed or ())}")
        return declared, effective, needs_persistence

    def _effective_thinking_level(self, endpoint: LLMEndpointModel | None, *, persist: bool = True) -> str | None:
        if endpoint is None:
            return None
        if self.role_effort_store is not None:
            entry = self._effort_declaration(endpoint)
            decisions = self.role_effort_store.resolve_model_effort_batch((entry,), persist=persist)
            if len(decisions) != 1:
                raise RuntimeError("native role effort receipt omitted its setting")
            code, effective, _ = decisions[0]
            if code != 0:
                raise ValueError(f"endpoint {endpoint.endpoint_id} declares unsupported thinking levels; allowed: {', '.join(entry[2] or ())}")
            return effective
        if self._native_model_required() and not _is_stub_endpoint(endpoint):
            if (isinstance(self.settings_repository, NativeRuntimeSettingsRepository)
                    and self.settings_repository.owns_effort_resolution):
                _, effective, _ = self._native_effort_setting(endpoint, None, persist=persist)
                return effective
            persisted = str(self.settings_repository.get_think_level(endpoint.endpoint_id) or "").strip().lower()
            _, effective, needs_persistence = self._native_effort_setting(endpoint, persisted)
            if persist and needs_persistence and effective is not None:
                self.settings_repository.set_think_level(endpoint.endpoint_id, effective)
            return effective
        levels = self._thinking_levels(endpoint)
        if not levels:
            return None
        persisted = str(self.settings_repository.get_think_level(endpoint.endpoint_id) or "").strip().lower()
        effective = (
            persisted
            if persisted in levels
            else str(getattr(endpoint, "default_thinking_level", None) or levels[0])
        )
        if effective not in levels:
            effective = levels[0]
        if persist and persisted != effective:
            self.settings_repository.set_think_level(endpoint.endpoint_id, effective)
        return effective

    def _thinking_levels(self, endpoint: LLMEndpointModel) -> tuple[str, ...]:
        if self._native_model_required() and not _is_stub_endpoint(endpoint):
            declared, _, _ = self._native_effort_setting(endpoint, "")
            return declared
        return LLMEndpointSpec.from_value(endpoint).thinking_levels_blob

    def _endpoint_by_id(self, endpoint_id: str | None) -> LLMEndpointModel | None:
        normalized = str(endpoint_id or "").strip()
        return self.endpoint_resolver.lookup(normalized)

    def _needs_compaction(self, endpoint: LLMEndpointModel, request: LLMRequestIR) -> bool:
        return self._budget_request(LLMEndpointSpec.from_value(endpoint), request, verify=True).compact_required

    def _physical_input_budget(self, endpoint, output_tokens: int) -> int:
        window = self._route_physical_window(endpoint)
        if not window:
            return 0
        margin = min(self.safety_margin_tokens, max(1024, window // 20))
        return min(self._route_max_input(endpoint) or window,
                   max(1, window - min(output_tokens, OUTPUT_LIMIT) - margin))

    def _target_input_budget(self, endpoint, output_tokens: int) -> int:
        limits = (endpoint.context_window, self._physical_input_budget(endpoint, output_tokens),
                  self._route_standard_input(endpoint))
        return min((limit for limit in limits if limit), default=0)

    def _compact_required_result(self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
                                 prepared: PreparedLLMRequest | None = None) -> LLMGenerationResult:
        response = _text_response("Context compaction is required before LLM invocation.", LLMFinishReason.COMPACT_REQUIRED)
        advice = prepared.native_budget_advice if prepared is not None else None
        return LLMGenerationResult(
            response=response,
            target_input_budget=(advice.generation_target if advice is not None
                                 else self._target_input_budget(LLMEndpointSpec.from_value(endpoint), request.policy.max_output_tokens)),
            reserved_output_tokens=advice.reserved_output if advice is not None else request.policy.max_output_tokens,
            preferred_endpoint_id=endpoint.endpoint_id,
            preferred_model_id=endpoint.model_id,
        )

    def _recover_length(
        self,
        endpoint: LLMEndpointModel,
        request: LLMRequestIR,
        first: LLMResponseIR,
        *,
        allow_discarded_retry: bool = True,
    ) -> LLMResponseIR:
        program = self._recover_length_program(
            endpoint, request, first, allow_discarded_retry=allow_discarded_retry,
            poll_native=False,
        )
        try:
            next(program)
        except StopIteration as settled:
            return settled.value
        finally:
            program.close()
        raise RuntimeError("synchronous recovery produced a native async effect")

    def _catalogue_terminal_program(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, first: LLMResponseIR, *,
        allow_discarded_retry: bool, poll_native: bool, stream_control: LLMStreamControl | None = None,
        authorized_output_ceiling: int | None = None, generation_call: int = 0,
    ) -> Generator[NativePull, None, tuple[LLMResponseIR, bool]]:
        invoker = self.endpoint_invoker
        host = invoker.native_model_host if isinstance(invoker, ShapeEndpointInvoker) else None
        pin = first.native_generation_terminal
        if pin is None:
            raise LLMRequestPreparationError("native catalogue generation omitted its terminal authority")
        try:
            if host is None:
                raise LLMRequestPreparationError("native catalogue generation lost its terminal owner")
            if stream_control is not None:
                stream_control.raise_if_cancelled()
            decision = host.finish_catalogue_generation(first, recovery_intent(request, authorized_output_ceiling),
                                                        allow_discarded_retry=allow_discarded_retry, generation_call=generation_call)
            if isinstance(decision, NativeGenerationSettled):
                if decision.usage.code != BudgetCode.OK:
                    self._emit("llm_native_budget_boundary_refused", endpoint=endpoint, reason=decision.usage.code.name.lower())
                if not decision.accepted:
                    raise _accounted_response_error(endpoint, first)
                return replace(first, native_generation_terminal=None), False
            recovered = yield from self._catalogue_recovery_program(host, endpoint, request, first, identity=decision,
                poll_native=poll_native, stream_control=stream_control)
            return recovered, True
        finally:
            pin.release()

    def _catalogue_recovery_program(
        self, host: NativeModelHost, endpoint: LLMEndpointModel, request: LLMRequestIR, first: LLMResponseIR, *,
        identity: int, poll_native: bool, stream_control: LLMStreamControl | None,
    ) -> Generator[NativePull, None, LLMResponseIR]:
        # Only native-issued physical effects reach the observer. Neither
        # recovery phase transitions nor transform/budget decisions are
        # interpreted at the application boundary.
        observer_request = request
        submitted: LLMResponseIR | None = None
        try:
            while True:
                if stream_control is not None:
                    stream_control.raise_if_cancelled()
                effect = host.advance_recovery_program(identity, timeout_ms=int(self._timeout_seconds(observer_request) * 1000),
                                                       poll=poll_native, submitted=submitted)
                submitted = None
                if isinstance(effect, NativeStreamReceipt):
                    control = stream_control.for_auxiliary_request() if stream_control is not None else None
                    yield from join_native_recovery_count(host, effect, poll=poll_native, control=control)
                    continue
                if isinstance(effect, NativeRecoveryFinished):
                    if effect.usage.code != BudgetCode.OK:
                        self._emit("llm_native_budget_boundary_refused", endpoint=endpoint, reason=effect.usage.code.name.lower())
                    if effect.event == 1:
                        self._emit("llm_output_limit_recovery_succeeded", endpoint=endpoint,
                                   stage="escalate" if effect.escalated else "continue",
                                   attempt=effect.attempt, max_output_tokens=effect.upper)
                    elif effect.event == 2:
                        self._emit("llm_output_limit_recovery_exhausted", endpoint=endpoint, stage="continue",
                                   attempt=effect.attempt, max_output_tokens=effect.upper)
                    return replace(effect.response if effect.response is not None else first, native_recovery_binding=None, native_generation_terminal=None)
                if not isinstance(effect, NativeRecoveryProposal):
                    raise LLMRequestPreparationError("native recovery omitted its physical effect")
                if effect.attempt == 0:
                    observer_request = with_recovery_stage(observer_request, stage="escalate", attempt=0, max_output_tokens=effect.upper)
                    stage = "escalate"
                else:
                    if effect.previous is None:
                        raise LLMRequestPreparationError("native recovery omitted sanitized observer response")
                    observer_request = continuation_request(observer_request, effect.previous, max_output_tokens=effect.upper,
                            attempt=effect.attempt, sanitized_message=effect.previous.message, instruction_message_id=effect.instruction_id)
                    stage = "continue"
                self._emit("llm_output_limit_recovery_started", endpoint=endpoint, stage=stage,
                           attempt=effect.attempt, max_output_tokens=effect.upper)
                invoker = self._invoker()
                if not isinstance(invoker, ShapeEndpointInvoker):
                    raise LLMRequestPreparationError("native output recovery lost its invoker")
                if poll_native:
                    submitted = yield from invoker.native_response_program(
                        endpoint, observer_request, timeout_seconds=self._timeout_seconds(observer_request),
                        stream_control=stream_control, recovery_permit=effect.permit)
                else:
                    submitted, _ = invoker.invoke(endpoint, observer_request, stream=False,
                        timeout_seconds=self._timeout_seconds(observer_request), recovery_permit=effect.permit)
        finally:
            primary = sys.exc_info()[1]
            try:
                host.abort_recovery_program(identity)
            except Exception as cleanup:
                if primary is None:
                    raise
                primary.add_note(f"native recovery program cleanup refused: {cleanup}")

    def _native_recover_length_program(
        self, host: NativeModelHost, endpoint: LLMEndpointModel, request: LLMRequestIR, first: LLMResponseIR, *,
        allow_discarded_retry: bool, poll_native: bool, stream_control: LLMStreamControl | None,
        default_attempts: int, authorized_output_ceiling: int | None = None,
    ) -> Generator[NativePull, None, LLMResponseIR]:
        owned_budget = host.owns_recovery_budget and first.native_recovery_binding is not None
        if self._native_model_required() and not owned_budget:
            raise LLMRequestPreparationError("native output recovery omitted its retained generation binding")
        transaction = host.recovery_transaction(
            endpoint.endpoint_id,
            recovery_policy_input(endpoint, request, default_attempts=default_attempts,
                                  authorized_output_ceiling=authorized_output_ceiling),
            first, allow_discarded_retry=allow_discarded_retry,
        )
        step = transaction.step()
        current, current_request = first, request
        candidate: LLMRequestIR | None = None
        generation_input: NativeGenerationInput | None = None
        stage = "continue"
        try:
            while True:
                action = RecoveryAction(step[0])
                _, ticket, attempt, upper = step
                if action in (RecoveryAction.ORIGINAL, RecoveryAction.COMPLETE):
                    return replace(current, native_recovery_binding=None)
                if action in (RecoveryAction.SANITIZE_ONLY, RecoveryAction.SANITIZE_FRAGMENT):
                    current = host.transform_recovery_step(transaction.transform(ticket))
                    step = transaction.sanitized(ticket, host.recovery_fragment(current))
                    continue
                if action in (RecoveryAction.PROBE_ESCALATION, RecoveryAction.PROBE_CONTINUATION):
                    # The admitted candidate and exact count are owned by the
                    # retained model generation; the application mirrors only
                    # admitted messages for cache/presentation accounting.
                    if owned_budget:
                        count_control = stream_control.for_auxiliary_request() if stream_control is not None else None
                        if count_control is not None:
                            count_control.raise_if_cancelled()
                        opening = host.prepare_recovery_budget(
                            transaction.probe(ticket), timeout_ms=int(self._timeout_seconds(current_request) * 1000), poll=poll_native,
                        )
                        if isinstance(opening, NativeStreamReceipt):
                            yield from join_native_recovery_count(host, opening, poll=poll_native, control=count_control)
                            opening = host.finish_recovery_budget(
                                transaction.finish_probe(ticket), cancelled=bool(count_control and count_control.cancelled),
                            )
                        if not isinstance(opening, NativeRecoveryBudgetReceipt) or opening.ticket != ticket:
                            raise LLMRequestPreparationError("native recovery budget omitted its exact decision")
                        generation_input = None
                        candidate = None
                        if opening.admitted:
                            if action == RecoveryAction.PROBE_ESCALATION:
                                candidate = with_recovery_stage(current_request, stage="escalate", attempt=attempt, max_output_tokens=upper)
                            else:
                                if not opening.instruction_id:
                                    raise LLMRequestPreparationError("native recovery omitted the continuation observer identity")
                                candidate = continuation_request(current_request, current, max_output_tokens=upper,
                                    attempt=attempt, sanitized_message=current.message, instruction_message_id=opening.instruction_id)
                        step = transaction.budget(ticket, opening.admitted)
                    else:
                        if action == RecoveryAction.PROBE_ESCALATION:
                            candidate = with_recovery_stage(current_request, stage="escalate", attempt=attempt, max_output_tokens=upper)
                        else:
                            candidate = continuation_request(current_request, current, max_output_tokens=upper,
                                attempt=attempt, sanitized_message=current.message)
                        prepared = yield from self._budget_program(
                            LLMEndpointSpec.from_value(endpoint), candidate, verify=True,
                            control=stream_control, poll_native=poll_native, retain_for="generate",
                        )
                        generation_input = prepared.generation_input
                        step = transaction.budget(ticket, not prepared.compact_required)
                    continue
                if action in (RecoveryAction.SUBMIT_ESCALATION, RecoveryAction.SUBMIT_CONTINUATION):
                    if candidate is None:
                        raise LLMRequestPreparationError("native output recovery omitted its admitted request")
                    permit = transaction.permit(ticket)
                    if first.native_recovery_binding is not None and permit is None:
                        raise LLMRequestPreparationError("native output recovery omitted its exact submission permit")
                    stage = "escalate" if action == RecoveryAction.SUBMIT_ESCALATION else "continue"
                    self._emit("llm_output_limit_recovery_started", endpoint=endpoint, stage=stage,
                               attempt=attempt, max_output_tokens=upper)
                    current_request = candidate
                    invoker = self._invoker()
                    if not isinstance(invoker, ShapeEndpointInvoker):
                        raise LLMRequestPreparationError("native output recovery lost its invoker")
                    if poll_native:
                        current = yield from invoker.native_response_program(
                            endpoint, current_request, timeout_seconds=self._timeout_seconds(current_request),
                            stream_control=stream_control, generation_input=generation_input, recovery_permit=permit,
                        )
                    else:
                        current, _ = invoker.invoke(
                            endpoint, current_request, stream=False, timeout_seconds=self._timeout_seconds(current_request),
                            generation_input=generation_input, recovery_permit=permit,
                        )
                    step = transaction.accepted(ticket, host.recovery_fragment(current))
                    continue
                if action in (RecoveryAction.MERGE_SUCCESS, RecoveryAction.MERGE_COMMITTED, RecoveryAction.MERGE_EXHAUSTED):
                    current = host.transform_recovery_step(transaction.transform(ticket))
                    step = transaction.merged(ticket, host.recovery_fragment(current))
                    if action == RecoveryAction.MERGE_SUCCESS:
                        self._emit("llm_output_limit_recovery_succeeded", endpoint=endpoint, stage=stage,
                                   attempt=attempt, max_output_tokens=upper)
                    elif action == RecoveryAction.MERGE_EXHAUSTED:
                        self._emit("llm_output_limit_recovery_exhausted", endpoint=endpoint, stage="continue",
                                   attempt=attempt, max_output_tokens=upper)
                    continue
                raise LLMRequestPreparationError("native output recovery refused an exact effect receipt")
        finally:
            if RecoveryAction(step[0]) not in (RecoveryAction.COMPLETE, RecoveryAction.ORIGINAL, RecoveryAction.ABORTED):
                transaction.abort(step[1])

    def _default_recovery_attempts(self) -> int:
        return max(0, int(getattr(self.config, "llm_max_output_recovery_attempts", 3) or 0))

    def _recover_length_program(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, first: LLMResponseIR, *,
        allow_discarded_retry: bool, poll_native: bool,
        stream_control: LLMStreamControl | None = None,
        authorized_output_ceiling: int | None = None,
    ) -> Generator[NativePull, None, LLMResponseIR]:
        if self._selection_store() is not None and first.native_generation_terminal is not None:
            # Recovery-only clients retain their own logical accounting boundary.
            # Ordinary Generation enters finish_catalogue_generation instead.
            invoker = self.endpoint_invoker
            host = invoker.native_model_host if isinstance(invoker, ShapeEndpointInvoker) else None
            pin = first.native_generation_terminal
            try:
                if host is None:
                    raise LLMRequestPreparationError("native catalogue generation lost its terminal owner")
                if stream_control is not None:
                    stream_control.raise_if_cancelled()
                identity = host.start_recovery_program(first, recovery_intent(request, authorized_output_ceiling),
                                                       allow_discarded_retry=allow_discarded_retry)
                return (yield from self._catalogue_recovery_program(host, endpoint, request, first, identity=identity,
                    poll_native=poll_native, stream_control=stream_control))
            finally:
                pin.release()
        if first.finish_reason != LLMFinishReason.LENGTH:
            return first
        invoker = self.endpoint_invoker
        binding = first.native_recovery_binding
        native_host = invoker.native_model_host if isinstance(invoker, ShapeEndpointInvoker) and (
            binding is not None or self._native_direct_for(endpoint, request)
        ) else None
        native = native_host is not None and native_host.owns_recovery_transaction
        if not native:
            if binding is not None:
                binding.release()
                raise LLMRequestPreparationError("native output recovery lost its retained owner")
            if self._native_model_required():
                raise LLMRequestPreparationError("native output recovery transaction unavailable")
            # A committed provider item belongs to the normal tool loop.
            if has_committed_tool_calls(first):
                return first
        try:
            default_attempts = 0 if native and self._selection_store() is not None else self._default_recovery_attempts()
        except (TypeError, ValueError, OverflowError):
            if binding is not None:
                binding.release()
            raise
        if native_host is not None and native:
            try:
                return (yield from self._native_recover_length_program(
                    native_host, endpoint, request, first, allow_discarded_retry=allow_discarded_retry,
                    poll_native=poll_native, stream_control=stream_control, default_attempts=default_attempts,
                    authorized_output_ceiling=authorized_output_ceiling,
                ))
            finally:
                if binding is not None:
                    binding.release()
        settings = recovery_settings(
            endpoint,
            request,
            default_attempts=default_attempts,
        )
        if not settings.enabled:
            return safe_truncated_response(first)

        discarded: tuple[LLMResponseIR, ...] = ()
        responses: list[LLMResponseIR] = []
        current_request = request
        current = first
        if (
            allow_discarded_retry
            and request.policy.max_output_tokens < settings.upper_limit
        ):
            escalated = with_recovery_stage(
                request,
                stage="escalate",
                attempt=0,
                max_output_tokens=settings.upper_limit,
            )
            if not self._needs_compaction(endpoint, escalated):
                self._emit(
                    "llm_output_limit_recovery_started",
                    endpoint=endpoint,
                    stage="escalate",
                    attempt=0,
                    max_output_tokens=settings.upper_limit,
                )
                discarded = (first,)
                current_request = escalated
                if poll_native:
                    invoker = self._invoker()
                    if not isinstance(invoker, ShapeEndpointInvoker):
                        raise RuntimeError("native recovery lost its invoker")
                    current = yield from invoker.native_response_program(
                        endpoint, current_request, timeout_seconds=self._timeout_seconds(current_request),
                        stream_control=stream_control,
                    )
                else:
                    current, _ = self._invoker().invoke(
                        endpoint, current_request, stream=False,
                        timeout_seconds=self._timeout_seconds(current_request),
                    )
                if has_committed_tool_calls(current):
                    return merge_responses([current], discarded=discarded)
                if current.finish_reason != LLMFinishReason.LENGTH:
                    recovered = merge_responses([current], discarded=discarded)
                    self._emit(
                        "llm_output_limit_recovery_succeeded",
                        endpoint=endpoint,
                        stage="escalate",
                        attempt=0,
                        max_output_tokens=settings.upper_limit,
                    )
                    return recovered

        responses.append(safe_truncated_response(current))
        for attempt in range(1, settings.max_continuations + 1):
            candidate = continuation_request(
                current_request,
                current,
                max_output_tokens=settings.upper_limit,
                attempt=attempt,
            )
            if self._needs_compaction(endpoint, candidate):
                break
            self._emit(
                "llm_output_limit_recovery_started",
                endpoint=endpoint,
                stage="continue",
                attempt=attempt,
                max_output_tokens=settings.upper_limit,
            )
            current_request = candidate
            if poll_native:
                invoker = self._invoker()
                if not isinstance(invoker, ShapeEndpointInvoker):
                    raise RuntimeError("native recovery lost its invoker")
                current = yield from invoker.native_response_program(
                    endpoint, current_request, timeout_seconds=self._timeout_seconds(current_request),
                    stream_control=stream_control,
                )
            else:
                current, _ = self._invoker().invoke(
                    endpoint, current_request, stream=False,
                    timeout_seconds=self._timeout_seconds(current_request),
                )
            if has_committed_tool_calls(current):
                return merge_responses(
                    [*responses, current],
                    discarded=discarded,
                )
            if current.finish_reason != LLMFinishReason.LENGTH:
                recovered = merge_responses(
                    [*responses, current],
                    discarded=discarded,
                )
                self._emit(
                    "llm_output_limit_recovery_succeeded",
                    endpoint=endpoint,
                    stage="continue",
                    attempt=attempt,
                    max_output_tokens=settings.upper_limit,
                )
                return recovered
            responses.append(safe_truncated_response(current))

        exhausted = merge_responses(responses, discarded=discarded)
        self._emit(
            "llm_output_limit_recovery_exhausted",
            endpoint=endpoint,
            stage="continue",
            attempt=max(0, len(responses) - 1),
            max_output_tokens=settings.upper_limit,
        )
        return exhausted

    def _success(
        self,
        endpoint: LLMEndpointModel,
        response: LLMResponseIR,
        *,
        projection_receipt: ProjectionSendReceipt | None = None,
        owner_settled: bool = False,
    ) -> LLMGenerationResult:
        self.last_endpoint_id = endpoint.endpoint_id
        if (facts := _CALL_FACTS.get()) is not None:
            facts["preferred_endpoint_id"] = endpoint.endpoint_id
        self.last_model_id = endpoint.model_id
        if (facts := _CALL_FACTS.get()) is not None:
            facts["preferred_model_id"] = endpoint.model_id
        if not owner_settled:
            self._record_success(endpoint, response)
        return LLMGenerationResult(
            response=response,
            preferred_endpoint_id=endpoint.endpoint_id,
            preferred_model_id=endpoint.model_id,
            projection_receipt=projection_receipt,
        )

    def _record_success(self, endpoint: LLMEndpointModel, response: LLMResponseIR) -> None:
        if response.finish_reason == LLMFinishReason.ERROR:
            raise LLMEndpointResponseError(
                f"endpoint {endpoint.endpoint_id} returned finish_reason=error"
            )
        self.usage_ledger.record_success(
            endpoint_id=endpoint.endpoint_id,
            model_id=endpoint.model_id,
            provider=endpoint.provider,
            usage=response.usage,
            provider_response_count=response.provider_response_count,
            usage_accounted=bool(response.attempt_ids) and self._managed_invoker() is not None,
        )

    def _native_retry_delay(self, decision, attempt: int, control: LLMStreamControl | None = None) -> NativeDelay:
        invoker = self.endpoint_invoker
        host = invoker.native_model_host if isinstance(invoker, ShapeEndpointInvoker) and decision is not None else None
        return NativeDelay(decision.delay_ms / 1000 if decision is not None else _retry_delay(attempt + 1), host, control)

    def _native_retry_decision(self, exc: Exception, *, attempt: int, limit: int, accepted: bool, semantic: bool):
        invoker = self.endpoint_invoker
        host = invoker.native_model_host if isinstance(invoker, ShapeEndpointInvoker) else None
        compiler = host.compile_retry_policy if host is not None else None
        if compiler is None:
            return None
        from pal.llm.native_retry import decide_retry

        return decide_retry(compiler, exc, attempt=attempt, limit=limit, accepted=accepted, semantic=semantic,
                            fallback=lambda: self._native_local_failure(exc) if self._native_model_required() else _classify_retry_error(exc))

    @staticmethod
    def _native_local_failure(exc: Exception) -> str:
        # No lower native evidence means there is no positive proof of
        # rejection. The bridge identifies local admission errors only;
        # arbitrary exception text cannot authorize a second submission.
        if isinstance(exc, (NativeModelMountError, sqlite3.DatabaseError)):
            return "local_state"
        if isinstance(exc, NativeLeftError):
            return "request" if exc.code in {LeftCode.INVALID, LeftCode.SYNTAX, LeftCode.SCHEMA, LeftCode.LIMIT} else "local_state"
        if isinstance(exc, (LLMRequestPreparationError, CacheProfileError)):
            return "request"
        if isinstance(exc, LLMCredentialUnavailableError):
            return "credential"
        if isinstance(exc, LLMEndpointSpecStaleError):
            return "endpoint_spec_stale"
        return "provider_started"


    def _record_failure(self, endpoint: LLMEndpointModel, exc: Exception, attempt: int, *, provider_attempt: bool = True,
                        error_kind: str | None = None) -> str:
        error_kind = _classify_retry_error(exc) if error_kind is None else error_kind
        if provider_attempt and not getattr(exc, "llm_attempt_recorded", False):
            self.usage_ledger.record_failed_attempt(
                endpoint_id=endpoint.endpoint_id,
                model_id=endpoint.model_id,
                provider=endpoint.provider,
            )
        self._emit(
            "llm_endpoint_attempt_failed",
            endpoint=endpoint,
            attempt=attempt + 1,
            error_kind=error_kind,
            error_type=type(exc).__name__,
        )
        return error_kind

    def _timeout_seconds(self, request: LLMRequestIR) -> float:
        value = request.metadata.get("timeout_seconds")
        if value is None:
            purpose = str(request.metadata.get("purpose") or "").lower()
            setting = "llm_compaction_timeout_seconds" if "compact" in purpose else "llm_request_timeout_seconds"
            value = getattr(self.config, setting, _DEFAULT_TIMEOUT_SECONDS)
        try:
            return max(1.0, float(value))
        except (TypeError, ValueError):
            return _DEFAULT_TIMEOUT_SECONDS

    def _stream_wall_timeout_seconds(self, request: LLMRequestIR) -> float:
        value = request.metadata.get("stream_wall_timeout_seconds")
        if value is None:
            value = getattr(
                self.config,
                "llm_stream_wall_timeout_seconds",
                1_800.0,
            )
        try:
            return max(1.0, float(value))
        except (TypeError, ValueError):
            return 1_800.0

    def _stream_cleanup_timeout_seconds(self) -> float:
        value = getattr(
            self.config,
            "llm_stream_cleanup_timeout_seconds",
            2.0,
        )
        try:
            return max(0.01, float(value))
        except (TypeError, ValueError):
            return 2.0

    def _emit(self, phase: str, *, endpoint: LLMEndpointModel, **payload: Any) -> None:
        event = {"phase": phase, "endpoint_id": endpoint.endpoint_id, "model_id": endpoint.model_id, **payload}
        sink = _CALL_EVENT_SINK.get() or self.event_sink
        if sink is not None:
            sink(dict(event))

    def _managed_invoker(self) -> ManagedEndpointInvokerPort | None:
        invoker = self.endpoint_invoker
        return invoker if isinstance(invoker, ManagedEndpointInvokerPort) else None

    def _invoker(self) -> LLMEndpointInvokerPort:
        if self.endpoint_invoker is None:
            raise LLMEndpointInvocationError("LLM endpoint invoker is not configured")
        return self.endpoint_invoker


def _text_response(
    text: str,
    reason: LLMFinishReason,
    *,
    metadata: Mapping[str, Any] | None = None,
) -> LLMResponseIR:
    return LLMResponseIR(
        message=LLMMessageIR(
            role=MessageRole.ASSISTANT,
            parts=(TextPartIR(str(text)),) if str(text) else (),
            state=MessageState.COMPLETE,
            metadata=dict(metadata or {}),
        ),
        finish_reason=reason,
        provider_response_count=0 if reason in {LLMFinishReason.ERROR, LLMFinishReason.COMPACT_REQUIRED} else 1,
    )


def _failure_result(
    text: str,
    *,
    exc: Exception | None = None,
    failure_attempts: list[dict[str, Any]] | None = None,
    error_kind: str | None = None,
) -> LLMGenerationResult:
    detail = _llm_failure_reason(exc) if exc is not None else ""
    text = diagnostic_text(text, limit=None)
    if detail and detail not in text:
        text += "\n" + detail
    metadata = _failure_metadata(exc, error_kind=error_kind)
    if failure_attempts:
        metadata["failure_attempts"] = failure_attempts
    return LLMGenerationResult(
        response=_text_response(
            text,
            LLMFinishReason.ERROR,
            metadata=metadata,
        )
    )


def _response_with_failure(
    response: LLMResponseIR,
    exc: Exception,
    *,
    partial_output_chars: int = 0,
    error_kind: str | None = None,
) -> LLMResponseIR:
    response = replace(response, message=replace(
        response.message,
        parts=(TextPartIR(_public_failure_text(exc, error_kind=error_kind) + "\n" + _llm_failure_reason(exc)),),
        replay=None,
    ))
    metadata = dict(response.message.metadata)
    metadata.update(_failure_metadata(exc, error_kind=error_kind))
    if partial_output_chars > 0:
        metadata["partial_output_chars"] = int(partial_output_chars)
        metadata["failure_evidence"]["partial_output_chars"] = int(partial_output_chars)
    return replace(
        response,
        message=replace(response.message, metadata=metadata),
        finish_reason=LLMFinishReason.ERROR,
        native_recovery_binding=None, native_generation_terminal=None,
    )


def _log_decode_failure(exc: Exception | None, endpoint_id: str) -> None:
    if isinstance(exc, ShapeDecodeError):
        logging.getLogger(__name__).error(
            "LLM generation failed endpoint=%s failure_kind=decode_error failed_at=%s\n%s",
            endpoint_id, datetime.now(timezone.utc).isoformat(), exception_report(exc),
        )


def _failure_metadata(exc: Exception | None, *, error_kind: str | None = None) -> dict[str, Any]:
    error_kind = error_kind if error_kind is not None else (_classify_retry_error(exc) if exc is not None else "unknown")
    subscription = exception_error(exc) if exc is not None else None
    native = next((item for item in _exception_chain(exc) if isinstance(item, NativeModelError)), None) if exc is not None else None
    native_evidence = (
        {"native_failure_kind": native.failure.kind.name.lower(),
         "native_submission_extent": native.failure.extent.name.lower()}
        if native is not None else {}
    )
    return {
        **({"chatgpt_failure": subscription.to_dict(), "user_guidance": subscription.user_message}
           if subscription is not None else {}),
        "failure_subsystem": (
            "persistence" if error_kind == "local_state" else "llm"
        ),
        "failure_kind": error_kind,
        "error_type": type(exc).__name__ if exc is not None else "UnknownError",
        "failure_evidence": {"failure_kind": error_kind, "error_type": type(exc).__name__ if exc is not None else "UnknownError", **native_evidence},
        **({"error_diagnostic": exception_report(exc)} if exc is not None else {}),
    }


def _classify_retry_error(exc: Exception) -> str:
    subscription = exception_error(exc)
    if subscription is not None:
        if subscription.code == QUOTA_CODE:
            return "subscription_usage_limit"
        if subscription.code in {"reauthorization_required", "plan_permission_missing"}:
            return "subscription_auth"
        return "server" if subscription.retryable else "subscription_request"
    if any(isinstance(item, sqlite3.DatabaseError) for item in _exception_chain(exc)):
        return "local_state"
    # A rejected replay item cannot be repaired by resubmitting the same
    # history. Preserve its specificity across a Manager proxy error wrapper.
    from pal.llm.transport_contracts import LLMHTTPTransportError
    from pal.llm.sdk_errors import is_openai_item_conflict
    http_errors = [item for item in _exception_chain(exc) if isinstance(item, LLMHTTPTransportError)]
    if any(is_openai_item_conflict(item) or (
        isinstance(item, LLMHTTPTransportError) and isinstance(item.payload.get("error"), Mapping)
        and item.payload["error"].get("code") == "item_conflict"
    ) or (
        "item_conflict" in str(item).lower() and "invalid_request_error" in str(item).lower()
    ) for item in _exception_chain(exc)):
        return "item_conflict"
    if isinstance(exc, LLMEndpointSpecStaleError):
        return "endpoint_spec_stale"
    if isinstance(exc, LLMProviderStartedError):
        return "provider_started"
    if isinstance(exc, NativePollError):
        return "provider_started"  # receipt bridge cannot prove an absent physical send
    if isinstance(exc, NativeModelMountError):
        return "local_state"
    if isinstance(exc, NativeLeftError):
        return "request" if exc.code in {LeftCode.INVALID, LeftCode.SYNTAX, LeftCode.SCHEMA, LeftCode.LIMIT} else "local_state"
    if isinstance(exc, NativeModelError):
        if exc.failure.extent != SubmissionExtent.NOT_SUBMITTED:
            return "provider_started"
        if exc.failure.kind in {FailureKind.INVALID_REQUEST, FailureKind.UNSUPPORTED}:
            return "request"
        if exc.failure.kind == FailureKind.TRANSPORT:
            return "connection"
        return "local_state"

    if isinstance(exc, LLMCredentialUnavailableError):
        return "credential"
    if isinstance(exc, LLMRequestPreparationError):
        return "request"
    if isinstance(exc, LLMEndpointResponseError):
        return "response_error"
    if isinstance(exc, ProviderResponseHookError):
        return "response_error"
    if isinstance(exc, ShapeDecodeError):
        return "decode_error"
    if http_errors:
        status = http_errors[0].status
        if status in {401, 403}:
            return "credential"
        if status == 400:
            return "bad_request"
        if status == 429:
            return "rate_limit"
        if status in {500, 502, 503, 504, 529}:
            return "server"
    from pal.foundation.http_contracts import FailureExtent, HttpTransportError
    if any(isinstance(item, HttpTransportError) and item.extent == FailureExtent.NOT_CONNECTED
           for item in _exception_chain(exc)):
        return "connection"
    message = str(exc).lower()
    error_type = type(exc).__name__.lower()
    if any(
        marker in message
        for marker in (
            "error code: 401",
            "status code: 401",
            "http 401",
            "unauthorized",
            "invalid api key",
            "invalid_api_key",
            "error code: 403",
            "status code: 403",
            "http 403",
            "forbidden",
        )
    ):
        return "credential"
    if "timeout" in message or "timed out" in message or "timeout" in error_type:
        return "timeout"
    if any(marker in message for marker in ("error code: 400", "status code: 400", "bad request")):
        return "bad_request"
    if any(marker in message for marker in ("connection refused", "connection reset", "broken pipe")) or "connection" in error_type:
        return "connection"
    if "429" in message or "rate limit" in message:
        return "rate_limit"
    if any(marker in message for marker in ("500", "502", "503", "504", "529", "overload")):
        return "server"
    return "unknown"


def _exception_chain(exc: BaseException) -> tuple[BaseException, ...]:
    chain: list[BaseException] = []
    seen: set[int] = set()
    current: BaseException | None = exc
    while current is not None and id(current) not in seen:
        seen.add(id(current))
        chain.append(current)
        current = current.__cause__ or current.__context__
    return tuple(chain)


def _retryable_error_kind(error_kind: str) -> bool:
    return error_kind in {
        "timeout",
        "connection",
        "rate_limit",
        "server",
        "response_error",
        "decode_error",
        "unknown",
    }


def _public_failure_text(exc: Exception | None, *, error_kind: str | None = None) -> str:
    subscription = exception_error(exc) if exc is not None else None
    if subscription is not None:
        return subscription.user_message
    if exc is None:
        return "LLM invocation failed; no error detail was provided."
    if (error_kind if error_kind is not None else _classify_retry_error(exc)) == "item_conflict":
        return "Provider rejected the replayed input (409 item_conflict). Repeating the unchanged request cannot resolve it."
    return "LLM invocation failed."


_NativeResult = TypeVar("_NativeResult")


def _run_native_sync(program: Generator[NativePull, None, _NativeResult]) -> _NativeResult:
    try:
        try:
            next(program)
        except StopIteration as result:
            return result.value
        raise RuntimeError("synchronous native program yielded an asynchronous effect")
    finally:
        program.close()


async def _run_native_async(program: Generator[NativePull, None, _NativeResult]) -> _NativeResult:
    try:
        while True:
            try:
                effect = next(program)
            except StopIteration as result:
                return result.value
            await effect.execute()
    finally:
        program.close()


def _estimate_request_tokens(request: LLMRequestIR) -> int:
    chars = len(request.request_instructions.encode())
    native_tokens = 0
    from pal.llm.ir import InstructionScopeIR
    last_user = max((i for i, message in enumerate(request.messages)
                     if message.role in {MessageRole.USER, MessageRole.TOOL}), default=-1)
    for index, message in enumerate(request.messages):
        if index < last_user and message.instruction_scope == InstructionScopeIR.NEXT_USER_MESSAGE:
            continue  # Provider preserves the record but no longer tokenizes it.
        if is_native_window(message):
            # Advice can use a provider-counted upper bound. Actual sends count
            # the complete effective input; ciphertext length is never a proxy.
            native_tokens += int(message.replay.payload[NATIVE_WINDOW_KEY].get("input_token_upper_bound", 0))
            continue
        if message.replay is not None:
            # The continuation replaces the semantic representation on the
            # wire. Count it once; source_payload is local provenance only.
            chars += len(json.dumps(thaw_json(message.replay.payload), ensure_ascii=False).encode())
            continue
        chars += len(message.text.encode()) + len(message.reasoning_text.encode()) + 16
        native_tokens += 2048 * sum(isinstance(part, ImagePartIR) for part in message.parts)
        for call in message.tool_calls:
            chars += len(call.name) + len(json.dumps(thaw_json(call.arguments), ensure_ascii=False).encode())
    for tool in request.tools:
        chars += len(tool.name) + len(tool.description) + len(json.dumps(thaw_json(tool.input_schema), ensure_ascii=False).encode())
    return max(1, native_tokens + (chars + 3) // 4)


def _retry_delay(attempt: int) -> float:
    base = min(0.5 * (2 ** max(0, attempt - 1)), 32.0)
    return base + random.random() * base * 0.25


def _is_stub_endpoint(endpoint: LLMEndpointModel) -> bool:
    capabilities = dict(getattr(endpoint, "capabilities_blob", None) or {})
    return bool(
        capabilities.get("stub")
        or str(endpoint.base_url).startswith("stub://")
    )


def _provider_error_reason(detail: Any) -> str:
    if isinstance(detail, str):
        try:
            detail = json.loads(detail)
        except (ValueError, RecursionError):
            pass
    # Codecs retain complete provider error envelopes privately. Select the
    # error within the known response/event envelopes before public rendering.
    for _ in range(3):
        if not isinstance(detail, Mapping):
            break
        if isinstance(detail.get("response"), Mapping):
            detail = detail["response"]
        elif detail.get("error"):
            detail = detail["error"]
        else:
            break
    return diagnostic_reason(detail or "Provider returned an error response.")


def _llm_failure_reason(exc: Exception) -> str:
    from pal.llm.chatgpt import ChatGPTError
    from pal.llm.transport_contracts import LLMHTTPTransportError

    chain = _exception_chain(exc)
    native = next((item for item in chain if isinstance(item, NativeModelError)), None)
    # Native receipts already carry a typed provider error. Do not import
    # or reflect on the Python SDK just to render a native failure.
    if native is not None:
        for item in chain:
            if isinstance(item, ChatGPTError):
                return _provider_error_reason(item.diagnostic or {"code": item.code})
            if isinstance(item, LLMHTTPTransportError):
                return _provider_error_reason(item.payload)
        return diagnostic_text(native.failure.diagnostic, limit=500) if native.failure.diagnostic else exception_reason(exc)
    if isinstance(exc, (NativeBudgetError, NativeLeftError, NativePollError, NativeModelMountError, LLMRequestPreparationError)):
        return exception_reason(exc)

    from pal.llm.sdk_errors import sdk_status_error
    for current in chain:
        if isinstance(current, ChatGPTError):
            detail = current.diagnostic or {"code": current.code}
        elif isinstance(current, LLMHTTPTransportError):
            detail = current.payload
        elif (sdk_error := sdk_status_error(current)) is not None:
            detail = sdk_error.body or str(sdk_error)
        else:
            continue
        logging.getLogger(__name__).warning("%s", exception_report(exc))
        return _provider_error_reason(detail)
    return exception_reason(exc)

def _accounted_response_error(endpoint: Any, response: LLMResponseIR) -> LLMEndpointResponseError:
    reason = _provider_error_reason(thaw_json(response.message.metadata.get("provider_error")) or response.text)
    error = LLMEndpointResponseError(diagnostic_text(
        f"endpoint {endpoint.endpoint_id} returned finish_reason=error\n{response.text}\n"
        + json.dumps(thaw_json(response.message.metadata), ensure_ascii=False, default=str), limit=None),
        public_reason=f"endpoint {endpoint.endpoint_id}: {reason}")
    error.llm_attempt_recorded = bool(response.attempt_ids)
    return error
