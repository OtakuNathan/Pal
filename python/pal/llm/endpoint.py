from __future__ import annotations

import asyncio
import contextlib
import json
import logging
import random
import time
from collections.abc import Callable, Generator, Iterable, Iterator, Mapping
from dataclasses import dataclass, field, replace
from datetime import datetime, timezone
from threading import RLock
from typing import Any
from uuid import uuid4

from pal.foundation.diagnostics import diagnostic_text, exception_report
from pal.llm.response_lineage import ResponseLineage
from pal.llm.ir import (
    LLMResponseDeltaKind,
    LLMRequestIR,
    LLMResponseIR,
    LLMResponseUpdate,
    NativePresentationUpdate,
    MessageState,
    WireShape,
)
from pal.llm.attempts import LLMAttemptResult
from pal.llm.cache_capabilities import KeepaliveProfile, keepalive_profile
from pal.llm.cache_keepalive import CacheKeepalive, NativeCacheKeepalive, NativeKeepaliveMaterial, NativeAnthropicKeepaliveMaterial, KeepaliveMaterial
from pal.llm.native_anthropic_evidence import NativeKeepaliveToken
from pal.llm.decode_diagnostics import DecodeFailureCapture
from pal.llm.native_diagnostic_values import NativeDiagnosticFrames
from pal.llm.response_evidence import WireResponseEvidence
from pal.llm.models import LLMEndpointModel
from pal.llm.model_hooks import ModelHookRegistry
from pal.llm.native_model_service import NativeCarrierSettlement, NativeCacheLifetime, NativeBindingPolicy, NativeSelectionTransaction, NativeHistoryAdmission, NativeGenerationContext
from pal.llm.native_model_service import NativeAttemptRejected, NativeAuxKind, NativeBudgetPlan, NativeCompactionEvidence, NativeCompactDescription, NativeCompactionProposal, NativeCounted, NativeSourceTier, NativeCompactCount, NativeCompactProgramResult, NativeStreamReceipt, CompactCountQuery, OwnedCompactQuery, OwnedSuccessorQuery, NativeCountMode, NativeModelHost, NativeModelError, NativeFailure, FailureKind, SubmissionExtent
from pal.llm.request_contracts import NativeGenerationInput
from pal.llm.native_model_invocation import marker_keepalive_supported, native_cache_lifetime, native_binding_policy, native_observer_context, apply_native_user_selection, commit_native_selection, native_history_admission
from pal.llm.native_model_invocation import _failure as native_failure_exception, native_subscription_available, NativePreparedEvidence, NativeGenerationSettlement, NativeProjectionBridge, NativePull, NativeRouteAdmission, NativeRouteReason, NativeRetainedPrefix, NativeUpdate, anthropic_keepalive_supported, invoke_native_anthropic_keepalive, describe_native_compact_pair, advance_native_compact_program, iterate_native_auxiliary, iterate_native_model
from pal.llm.endpoint_components import EndpointCodec, LLMEndpoint, compile_endpoint_codec
from pal.llm.endpoint_spec import LLMEndpointSpec, endpoint_spec_fingerprint
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.response_hooks import ProviderResponseHookRegistry
from pal.llm.response_hook_contracts import ProviderResponseHookContext, ProviderResponseHookError
from pal.llm.response_blocks import decode_response_blocks, materialize_replay
from pal.llm.request_hooks import apply_provider_request_hooks
from pal.llm.shapes.base import EncodedRequest, ShapeDecodeError
from pal.llm.transport_contracts import LLMEndpointSpecStaleError, LLMTransportAttemptReporter, LLMTransportUsageReporter, LLMTransportError
from pal.llm.transport import (
    DirectEndpointTransport,
    RequestSubmission,
    EncodedTransportRequest,
    LLMJSONTransportPort,
    LLMStreamControl,
    LLMStreamCancelledError,
    SDKJSONTransport,
)
from pal.shared import LLMFinishReason
from pal.shared.json_values import thaw_json


CredentialResolver = Callable[[LLMEndpointSpec], str | None]
logger = logging.getLogger(__name__)


def _log_input_transformations(
    evidence: WireResponseEvidence, *, endpoint: LLMEndpointSpec,
    request_id: str, operation: str, status: str, turn_id: str = "",
    round_index: int | None = None, prefix_diagnostics: dict[str, Any] | None = None,
) -> None:
    if evidence.wire_shape != WireShape.OPENAI_RESPONSE:
        return
    if endpoint.provider != "openai" and evidence.input_transformations is None:
        return
    # Record only the provider's diagnostic fields; never input/output text
    # or opaque reasoning ciphertext. Empty and unreported are distinct.
    differences = prefix_diagnostics or {}
    logger.info("llm_input_transformations %s", json.dumps({
        "endpoint_id": endpoint.endpoint_id, "model_id": endpoint.model_id,
        "request_id": request_id, "response_id": evidence.provider_generation_id,
        "operation": operation, "status": status, "turn_id": turn_id,
        "round_index": round_index, "reasoning_context": evidence.reasoning_context,
        "input_transformations": evidence.input_transformations,
        "output_reasoning_ids": evidence.output_reasoning_ids,
        "prefix_comparison": {key: differences[key] for key in (
            "change_reason", "prefix_preserved", "first_different_item", "first_different_component"
        ) if key in differences},
    }, ensure_ascii=True))


@dataclass
class ShapeEndpointInvoker:
    # credential_resolver remains as a constructor compatibility shim. New
    # runtimes inject a complete transport and keep credentials below it.
    credential_resolver: CredentialResolver | None = None
    transport: LLMJSONTransportPort | Any | None = None
    response_hooks: ProviderResponseHookRegistry = field(
        default_factory=ProviderResponseHookRegistry.builtin
    )
    prompt_cache: PromptCacheCoordinator = field(default_factory=PromptCacheCoordinator)
    keepalive: CacheKeepalive = field(default_factory=CacheKeepalive)
    attempt_sink: Callable[[LLMAttemptResult], Any] | None = None
    model_hooks: ModelHookRegistry = field(default_factory=lambda: ModelHookRegistry({}))
    native_model_host: NativeModelHost | None = None
    native_model_auto: bool = False
    native_model_required: bool = False
    native_projection_bridge: NativeProjectionBridge | None = None
    _codecs: dict[str, tuple[str, EndpointCodec]] = field(default_factory=dict, init=False, repr=False)
    lineage: ResponseLineage = field(default_factory=ResponseLineage, init=False, repr=False)
    _binding_lock: RLock = field(default_factory=RLock, init=False, repr=False)
    _native_closing: bool = field(default=False, init=False, repr=False)
    _keepalive_generation: int = field(default=0, init=False, repr=False)

    @property
    def native_direct_projection(self) -> bool:
        return bool(self.native_projection_bridge is not None and self.native_projection_bridge.direct)

    def model_binding_policy(self, endpoint: LLMEndpointModel, metadata: Mapping[str, Any], *,
                             require_hook: bool = True, observe_cold: bool = False,
                             default_recovery_attempts: int = 3) -> NativeBindingPolicy:
        host=self.native_model_host
        if host is None or not self.native_model_required:
            raise RuntimeError("native endpoint policy owner unavailable")
        return native_binding_policy(host,self._binding(endpoint),metadata,
            minimum=self.prompt_cache.minimum_prefix_tokens,threshold=self.prompt_cache.rolling_net_threshold_tokens,
            require_hook=require_hook, observe_cold=observe_cold,
            default_recovery_attempts=default_recovery_attempts)

    def native_model_for(self, endpoint: LLMEndpointModel, request: LLMRequestIR | None = None, *,
                         allow_marker_generation: bool = True) -> bool:
        return self.native_model_route(endpoint, request, allow_marker_generation=allow_marker_generation) is NativeRouteReason.DIRECT

    def native_model_route(self, endpoint: LLMEndpointModel, request: LLMRequestIR | None = None, *,
                           allow_marker_generation: bool = True, check_semantics: bool = True) -> NativeRouteReason:
        if self.native_model_host is None:
            return NativeRouteReason.ACCESS
        if not self.native_model_auto:
            return NativeRouteReason.DIRECT
        with self._binding_lock:
            binding=self._binding(endpoint)
            if self.native_model_required and not check_semantics:
                policy = native_binding_policy(self.native_model_host, binding, request.metadata if request is not None else {},
                    minimum=self.prompt_cache.minimum_prefix_tokens, threshold=self.prompt_cache.rolling_net_threshold_tokens)
                if not allow_marker_generation and (policy.marker is not None or policy.economic is not None):
                    return NativeRouteReason.WIRE_POLICY
                if request is not None and binding.spec.supports_response_continuation:
                    context = NativeGenerationContext.from_request(request)
                    if context != NativeGenerationContext() and not self.native_model_host.supports_generation_context:
                        raise self._native_required_error("native generation context")
                return NativeRouteReason.DIRECT
            policy=None
            if self.native_model_required:
                from pal.llm.cache_policy import CacheProfileError
                try:
                    policy=native_binding_policy(self.native_model_host,binding,request.metadata if request is not None else {},
                        minimum=self.prompt_cache.minimum_prefix_tokens,threshold=self.prompt_cache.rolling_net_threshold_tokens)
                except CacheProfileError:
                    return NativeRouteReason.WIRE_POLICY
            return NativeRouteAdmission.select(binding, request,
                                               root_instructions=self.native_model_host.supports_root_instructions,
                                               shape_policy=self.native_model_host.supports_shape_policy,
                                               anthropic_scope=self.native_model_host.supports_anthropic_scope,
                                               automatic_cache=self.native_model_host.supports_automatic_cache,
                                               response_markers=allow_marker_generation and self._native_marker_generation(self.native_model_host),
                                               completion_markers=allow_marker_generation and self._native_completion_marker_generation(self.native_model_host),
                                               anthropic_economics=allow_marker_generation and self._native_anthropic_generation(self.native_model_host),
                                               gemini_evidence=self.native_model_host.supports_gemini_provider_evidence,
                                               generation_context=self.native_model_host.supports_generation_context,
                                               subscription_access=self.native_direct_projection and native_subscription_available(self.native_model_host),
                                               vision_projection=self.native_model_host.supports_vision_projection,
                                               native_binding=policy, check_semantics=check_semantics)

    def native_history_admission(self, endpoint: LLMEndpointModel, policy: NativeBindingPolicy) -> NativeHistoryAdmission:
        with self._binding_lock:
            host = self.native_model_host
            if host is None or not self.native_model_required:
                raise self._native_required_error("native history admission")
            return native_history_admission(host, self._binding(endpoint), policy)

    def _native_marker_generation(self, host: NativeModelHost) -> bool:
        return (self.native_direct_projection and host.supports_marker_evidence and host.supports_wire_diagnostics
                and host.supports_complete_provider_evidence and host.supports_automatic_cache)

    def _native_completion_marker_generation(self, host: NativeModelHost) -> bool:
        return (self.native_direct_projection and host.supports_completion_wire_diagnostics
                and host.supports_completion_provider_evidence and host.supports_automatic_cache)

    def _native_anthropic_generation(self, host: NativeModelHost) -> bool:
        return (self.native_direct_projection and host.supports_automatic_cache and host.supports_anthropic_wire_diagnostics
                and host.supports_anthropic_provider_evidence and host.supports_anthropic_acceptance
                and host.supports_anthropic_scope_retirement and host.supports_anthropic_ledger_observation
                and host.supports_anthropic_keepalive_host and host.supports_anthropic_compact_claim)

    def native_direct_for(self, endpoint: LLMEndpointModel, request: LLMRequestIR | None = None, *,
                          allow_marker_generation: bool = True) -> bool:
        return self.native_direct_projection and self.native_model_for(endpoint, request, allow_marker_generation=allow_marker_generation)

    def __post_init__(self) -> None:
        if self.native_model_required:
            host = self.native_model_host
            if (not self.native_model_auto or not self.native_direct_projection or host is None
                    or not host.secret_store_configured or not host.supports_api_key_access
                    or not host.supports_subscription_access or not host.supports_user_selection or not host.supports_retained_marker_keepalive or not host.owns_cache_lifetime
                    or not host.owns_binding_policy or not host.owns_switch_assessment or host.resolve_effort_setting is None or not host.owns_initial_count_settlement or not host.owns_anchor_source
                    or not host.plans_budget or not host.joins_budget_count or not host.retains_count_input):
                raise RuntimeError("native-only model composition is missing its direct access capabilities")
            self.keepalive = NativeCacheKeepalive(host, strict_carrier=True)
            self.prompt_cache.use_native_reminders(host)
            self.response_hooks = self.response_hooks.native_only()
            if self.model_hooks.hooks:
                raise RuntimeError("native-only model composition refuses Python model hooks")
            if not isinstance(self.transport, DirectEndpointTransport):
                raise RuntimeError("native-only model composition requires cold endpoint bindings")
            self.transport.require_native_only(host.route_identity)
        if isinstance(self.transport, DirectEndpointTransport):
            self.transport.configure_response_hooks(self.response_hooks)
            self.transport.configure_model_hooks(self.model_hooks)
            return
        if self.credential_resolver is not None:
            self.transport = DirectEndpointTransport(
                credential_resolver=self.credential_resolver,
                sdk_transport=self.transport or SDKJSONTransport(),
                response_hooks=self.response_hooks, model_hooks=self.model_hooks,
            )
            return
        if self.transport is None:
            raise TypeError("ShapeEndpointInvoker requires an LLM JSON transport")

    def refresh_credentials(self) -> bool:
        with self._binding_lock:
            refresh = getattr(self.transport, "refresh_credentials", None)
            refreshed = bool(refresh() if callable(refresh) else False)
            if refreshed:
                self.clear_keepalive()
                if self.native_model_host is not None:
                    self.native_model_host.clear_endpoint_plans()
                    if self.native_model_host.supports_transport_retirement:
                        self.native_model_host.activate_endpoint("")
            return refreshed

    def user_selected(self, endpoint: LLMEndpointModel) -> str | None:
        with self._binding_lock:
            host = self.native_model_host
            if self.native_model_required:
                if host is None or not self.native_direct_projection:
                    raise self._native_required_error("model access selection")
                return apply_native_user_selection(host, self._binding(endpoint))
            if host is not None and self.native_direct_projection and host.supports_user_selection:
                return apply_native_user_selection(host, self._binding(endpoint))
            if isinstance(self.transport, DirectEndpointTransport):
                self.transport.resume_subscription(endpoint)
            return None

    @contextlib.contextmanager
    def selection_observer_scope(self) -> Iterator[None]:
        # Existing Python binding fence, only while the compatibility observer
        # still holds cache/readback state. The native model lane owns effects.
        with self._binding_lock:
            yield

    def commit_native_selection(self, endpoint: LLMEndpointModel, observed: str | None, level: str,
                                 digest: str, generation: int) -> NativeSelectionTransaction:
        with self._binding_lock:
            host = self.native_model_host
            if host is None or not self.native_model_required or not self.native_direct_projection:
                raise self._native_required_error("model selection transaction")
            return commit_native_selection(host, self._binding(endpoint), observed, level, digest, generation)

    def discard_native_keepalive_observation(self) -> None:
        with self._binding_lock:
            self._keepalive_generation += 1
            if not isinstance(self.keepalive, NativeCacheKeepalive):
                raise RuntimeError("native selection requires native cache keepalive ownership")
            self.keepalive.discard_native_observation()

    def observe_native_catalog(self, endpoints: Iterable[LLMEndpointModel], models: ModelHookRegistry,
                               responses: ProviderResponseHookRegistry) -> bool:
        # The native catalog transaction has already retired native transports
        # and removed native endpoint owners. Only the Python fence is rebuilt.
        with self._binding_lock:
            host = self.native_model_host
            if host is None or not isinstance(self.transport, DirectEndpointTransport) or not self.transport.native_only:
                raise RuntimeError("native catalogue observer unavailable")
            endpoints = tuple(endpoints)
            self.model_hooks = models
            self.response_hooks = responses.native_only()
            self._codecs.clear()
            self.transport.configure_model_hooks(models)
            self.transport.configure_response_hooks(self.response_hooks)
            refreshed = self.transport.refresh_credentials()
            host.clear_endpoint_plans()
            self.transport.prepare_endpoints(endpoints)
            if self.native_projection_bridge is not None:
                self.native_projection_bridge.retain_endpoints(tuple(str(endpoint.endpoint_id) for endpoint in endpoints))
            return refreshed

    def observe_native_selection(self, *, keepalive_cleared: bool, transport_retired: bool, endpoint_id: str) -> None:
        with self._binding_lock:
            if keepalive_cleared:
                self.discard_native_keepalive_observation()
            if transport_retired:
                # Observer/legacy injected transport cleanup only. The model
                # lane has already retired the actual image transports.
                if not isinstance(self.transport, DirectEndpointTransport):
                    raise RuntimeError("native selection observer requires cold endpoint transport")
                self.transport.activate_endpoint(endpoint_id)

    def resume_subscription(self, endpoint: LLMEndpointModel) -> None:
        """Legacy explicit user-action spelling; not used by the control plane."""
        self.user_selected(endpoint)

    def activate_endpoint(self, endpoint_id: str) -> None:
        if self.native_model_host is not None and self.native_model_host.supports_transport_retirement:
            self.native_model_host.activate_endpoint(endpoint_id)
        activate = getattr(self.transport, "activate_endpoint", None)
        if callable(activate):
            activate(endpoint_id)

    def close(self) -> None:
        with self._binding_lock:
            self._native_closing = True
            self.clear_keepalive()
        if self.native_model_host is not None:
            self.native_model_host.close()
        close = getattr(self.transport, "close", None)
        if callable(close):
            close()
        with self._binding_lock:
            self._codecs.clear()

    def prepare_endpoints(self, endpoints: Iterable[LLMEndpointModel]) -> None:
        endpoints = tuple(endpoints)
        with self._binding_lock:
            self.clear_keepalive()
            if isinstance(self.transport, DirectEndpointTransport):
                self.transport.prepare_endpoints(endpoints)
            else:
                self._codecs = {
                    str(endpoint.endpoint_id): (endpoint_spec_fingerprint(endpoint),
                        compile_endpoint_codec(LLMEndpointSpec.from_value(endpoint), self.response_hooks, self.model_hooks))
                    for endpoint in endpoints
                }

            if self.native_model_host is not None:
                ids = tuple(str(endpoint.endpoint_id) for endpoint in endpoints)
                self.native_model_host.retain_endpoints(ids)
                if self.native_projection_bridge is not None:
                    self.native_projection_bridge.retain_endpoints(ids)

    @contextlib.contextmanager
    def _native_admission(self, binding: LLMEndpoint):
        # Short compatibility publication fence only: native mount and
        # Generate pin the exact generation; no provider I/O until first pull.
        with self._binding_lock:
            if (self._native_closing or not isinstance(self.transport, DirectEndpointTransport)
                    or not self.transport.is_current_binding(binding)):
                raise LLMEndpointSpecStaleError("native endpoint composition retired before admission")
            yield

    @contextlib.contextmanager
    def _native_recovery_admission(self, binding: LLMEndpoint):
        # The native permit proves the original generation. An observer
        # descriptor must never republish it into the active route index.
        with self._binding_lock:
            if self._native_closing or not isinstance(self.transport, DirectEndpointTransport) or not self.transport.native_only:
                raise LLMEndpointSpecStaleError("native recovery owner is closing")
            yield

    def _binding(self, endpoint: LLMEndpointModel) -> EndpointCodec:
        with self._binding_lock:
            if isinstance(self.transport, DirectEndpointTransport):
                return self.transport.bind(endpoint)
            fingerprint = endpoint_spec_fingerprint(endpoint)
            current = self._codecs.get(str(endpoint.endpoint_id))
            if current is None or current[0] != fingerprint:
                current = (fingerprint, compile_endpoint_codec(LLMEndpointSpec.from_value(endpoint), self.response_hooks, self.model_hooks))
                self._codecs[str(endpoint.endpoint_id)] = current
            return current[1]

    def configure_response_hooks(self, registry: ProviderResponseHookRegistry) -> None:
        if self.native_model_required:
            registry = registry.native_only()
        with self._binding_lock:
            self.clear_keepalive()
            self.response_hooks = registry
            self._codecs.clear()
            if isinstance(self.transport, DirectEndpointTransport):
                self.transport.configure_response_hooks(registry)

    def configure_model_hooks(self, registry: ModelHookRegistry) -> None:
        if self.native_model_required and registry.hooks:
            raise RuntimeError("native-only model composition refuses Python model hooks")
        with self._binding_lock:
            self.clear_keepalive()
            self.model_hooks = registry
            self._codecs.clear()
            if isinstance(self.transport, DirectEndpointTransport):
                self.transport.configure_model_hooks(registry)

    def end_prompt_cache_turn(self, turn_id: str) -> None:
        if not turn_id:
            return
        # Close admission in the observer before crossing to the native
        # economic owner. The native host independently fences new admission
        # and retires scopes even on previously replaced endpoint images.
        self.prompt_cache.end_turn(turn_id)
        host = self.native_model_host
        if host is not None and host.supports_anthropic_scope_retirement:
            with self._binding_lock:
                host.retire_cache_turn(turn_id)

    def _drop_keepalive(self, token: NativeKeepaliveToken | None) -> None:
        if token is None:
            return
        host = self.native_model_host
        if host is None:
            logger.error("Native keepalive carrier has no host for release")
            return
        try:
            host.drop_keepalive(token)
        except Exception:
            # Retire the upper authorization even if native release is refused.
            # Exact token identity prevents it from revoking a newer carrier.
            logger.exception("Native keepalive carrier release failed")

    def keepalive_snapshot(self, endpoint: LLMEndpointModel) -> dict[str, Any]:
        self._drop_keepalive(self.keepalive.retire_inactive_anthropic())
        return self.keepalive.snapshot(endpoint_spec_fingerprint(endpoint))

    def clear_keepalive(self) -> None:
        with self._binding_lock:
            self._keepalive_generation += 1
            previous = self.keepalive.clear()
            if previous is not None and isinstance(previous.native, NativeAnthropicKeepaliveMaterial):
                self._drop_keepalive(previous.native.token)

    def claim_keepalive_compact(self, endpoint: LLMEndpointModel, epoch: str) -> bool:
        return self.keepalive.claim_compact(epoch, endpoint_spec_fingerprint(endpoint))

    def keepalive_compact_valid(self, endpoint: LLMEndpointModel, epoch: str) -> bool:
        return self.keepalive.compact_valid(epoch, endpoint_spec_fingerprint(endpoint))

    def invoke_keepalive(self, endpoint: LLMEndpointModel, epoch: str, control: LLMStreamControl) -> bool:
        binding = self._binding(endpoint)
        anchor = self.keepalive.begin(epoch, endpoint_spec_fingerprint(binding.spec))
        if anchor is None:
            self._drop_keepalive(self.keepalive.retire_inactive_anthropic())
            return False
        attempt_id = f"llm_keepalive_{uuid4().hex}"
        started = time.monotonic()
        evidence = WireResponseEvidence(binding.context.wire_shape)
        accepted = False
        error = ""
        try:
            control.raise_if_cancelled()
            timeout = min(60., max(1., anchor.expires_at - started))
            if isinstance(anchor.native, NativeAnthropicKeepaliveMaterial):
                host = self.native_model_host
                if (host is None or not isinstance(binding, LLMEndpoint) or not
                        (anthropic_keepalive_supported(host,binding) or marker_keepalive_supported(host,binding))):
                    raise ValueError("native retained keepalive carrier no longer supported")
                accepted = invoke_native_anthropic_keepalive(host, binding, anchor.native.token,
                    timeout_seconds=timeout, control=control,
                    current=lambda: self.keepalive.current_heartbeat(anchor),
                    admission=self._native_admission, on_evidence=evidence.observe_native)
            elif isinstance(anchor.native, NativeKeepaliveMaterial):
                if self.native_model_required:
                    raise self._native_required_error("semantic keepalive reconstruction")
                host = self.native_model_host
                material = anchor.native
                heartbeat_request = material.heartbeat(binding.context, anchor.epoch)
                if (host is None or not host.supports_marker_evidence or not host.supports_provider_evidence
                        or not isinstance(binding, LLMEndpoint) or heartbeat_request is None):
                    raise ValueError("native keepalive carrier no longer supported")
                head_accepted = False
                def head(status: int, _bytes: int) -> None:
                    nonlocal head_accepted
                    head_accepted = 200 <= status < 300
                def prepared(value: NativePreparedEvidence) -> None:
                    if not self.keepalive.current_heartbeat(anchor) or not material.proves_heartbeat(value.markers):
                        raise ValueError("native keepalive prefix no longer matches")
                decoded = iterate_native_model(host, binding, heartbeat_request, None, stream=False,
                    timeout_seconds=timeout, response_id=attempt_id, chain=False, control=control,
                    on_head=head, on_prepared=prepared, admission=self._native_admission,
                    retained_prefix=NativeRetainedPrefix(material.left), on_evidence=evidence.observe_native)
                with contextlib.closing(decoded):
                    for update in decoded:
                        if not isinstance(update, LLMResponseUpdate):
                            raise RuntimeError("unexpected native keepalive update")
                        response = update.response
                        evidence.usage = response.usage
                        evidence.provider_generation_id = evidence.provider_generation_id or response.provider_generation_id
                        evidence.returned_model = evidence.returned_model or response.returned_model
                        evidence.actual_provider = evidence.actual_provider or response.actual_provider
                        evidence.service_tier = evidence.service_tier or response.service_tier
                        if response.reasoning_context:
                            evidence.reasoning_context = response.reasoning_context
                        accepted = head_accepted and response.message.state is MessageState.COMPLETE and response.finish_reason is not LLMFinishReason.ERROR
            else:
                if self.native_model_required:
                    raise self._native_required_error("compatibility keepalive carrier")
                if anchor.encoded is None:
                    raise ValueError("keepalive carrier missing")
                heartbeat = binding.codec.prepare_keepalive(anchor.encoded, binding.context)
                if heartbeat is None:
                    raise ValueError("keepalive carrier no longer supported")
                request = EncodedTransportRequest(request_id=attempt_id, wire_shape=binding.context.wire_shape,
                    timeout_seconds=timeout, payload=heartbeat.payload, extra_body=heartbeat.extra_body,
                    stream=False, stream_control=control)
                frames = binding.frames(request) if isinstance(binding, LLMEndpoint) else self._transport().frames(binding.spec, request)
                with contextlib.closing(frames):
                    for frame in frames:
                        evidence.observe(frame)
                        body = frame.payload.get("response", frame.payload)
                        accepted = (not body.get("error") and body.get("status") not in {"failed", "cancelled"}
                                    and frame.payload.get("type") not in {"error", "response.failed"})
            accepted = accepted and not control.cancelled
        except Exception as exc:
            error = type(exc).__name__
            accepted = False
        finally:
            reasoning_removed = any(item.get("action") == "removed" and (
                item.get("type") == "reasoning" or item.get("reason") == "prefix_mismatch"
            ) for item in evidence.input_transformations or ())
            _log_input_transformations(evidence, endpoint=binding.spec, request_id=attempt_id,
                operation="keepalive", status="success" if accepted else "failed",
                turn_id=anchor.turn_id)
            renewed = self.keepalive.settle(anchor, evidence.usage, started_at=started,
                accepted=accepted, provider=evidence.actual_provider,
                rejection_reason="reasoning_removed" if reasoning_removed else "")
            self._drop_keepalive(self.keepalive.retire_inactive_anthropic())
            logger.info("keepalive_settlement endpoint=%s epoch=%s renewed=%s read=%s write=%s reason=%s",
                binding.spec.endpoint_id, anchor.epoch, renewed, evidence.usage.cached_input_tokens,
                evidence.usage.cache_write_input_tokens, anchor.stopped or ("renewed" if renewed else "stale_anchor"))
            if renewed:
                self.prompt_cache.renew_keepalive(anchor.epoch, anchor.scope_key, plan_sequence=anchor.plan_sequence, started_at=started)
            attempt = LLMAttemptResult(attempt_id, binding.spec.endpoint_id, binding.spec.model_id,
                binding.spec.provider, "success" if accepted else "failed", evidence.usage,
                actual_provider=evidence.actual_provider, returned_model=evidence.returned_model,
                service_tier=evidence.service_tier, elapsed_seconds=time.monotonic()-started,
                error_type=error, operation="keepalive",
                estimated_cost=anchor.last_cost * anchor.profile.input_price / 1_000_000)
            if self.attempt_sink is not None:
                self.attempt_sink(attempt)
        return renewed

    @staticmethod
    def _native_required_error(operation: str) -> NativeModelError:
        return NativeModelError(NativeFailure(FailureKind.UNSUPPORTED, SubmissionExtent.NOT_SUBMITTED,
                                              "native-only model service refuses " + operation))

    def encode_request(self, endpoint: LLMEndpointModel, request: LLMRequestIR) -> EncodedRequest:
        if self.native_model_required:
            raise self._native_required_error("compatibility encoding")
        from pal.llm.replay_compatibility import REPLAY_BINDINGS_KEY
        binding = self._binding(endpoint)
        context = replace(binding.context, capabilities={
            **binding.context.capabilities,
            REPLAY_BINDINGS_KEY: request.metadata.get(REPLAY_BINDINGS_KEY, ()),
        })
        return apply_provider_request_hooks(binding.codec.encode(request, context), context)

    def encode_compact_request(self, endpoint: LLMEndpointModel, request: LLMRequestIR,
                               encoded: EncodedRequest) -> EncodedRequest:
        if self.native_model_required:
            raise self._native_required_error("compatibility compaction encoding")
        binding = self._binding(endpoint)
        context = replace(binding.context, capabilities={**binding.context.capabilities,
            "prompt_cache": request.metadata.get("cache_policy_selection", binding.context.capabilities.get("prompt_cache", {}))})
        from pal.llm.cache_policy import resolve_mode
        from pal.llm.ir import PromptRegionIR
        raw = replace(encoded, payload=binding.adapter.compact_payload(encoded.payload), extra_body={})
        if len(raw.payload["input"]) != len(encoded.payload["input"]):
            from pal.llm.projection_spans import map_span
            from pal.llm.shapes.base import finalize_cache_spans
            indexes = {old: new for new, old in enumerate(
                i for i, item in enumerate(encoded.payload["input"])
                if item.get("type") != "configuration_update")}

            def remap(path):
                if len(path) >= 2 and path[0] == "input":
                    return ("input", indexes[path[1]], *path[2:]) if path[1] in indexes else None
                return path

            raw = finalize_cache_spans(replace(raw, message_spans=tuple(
                map_span(span, remap) for span in encoded.message_spans)))
        if resolve_mode(context) != "explicit":
            return raw
        # Actual compact schema has no tools or ephemeral instructions. Its
        # cache opportunity must not replace resident warm/reminder evidence.
        messages = []
        preamble = True
        for message in request.messages:
            preamble = preamble and message.role.value in {"system", "developer"}
            messages.append(replace(message, prompt_region=PromptRegionIR.STABLE_SYSTEM if preamble else PromptRegionIR.SETTLED_HISTORY))
        source = replace(request, logical_scope_id=request.logical_scope_id or str(request.metadata.get("prompt_cache_scope_id") or "pal:resident"),
                         messages=tuple(messages),
                         metadata={**request.metadata, "transient_history": True, "turn_id": "compact:" + uuid4().hex})
        plan = self.prompt_cache.plan(source, context, raw)
        result = self.prompt_cache.inject(raw, plan)
        from pal.llm.cache_wire import audit
        if not audit(result, tuple(p.path for p in plan.breakpoints), lookup_limit=plan.lookup_limit)[0]:
            raise ValueError("invalid native compact cache markers")
        return result

    def invoke_operation(
        self, endpoint: LLMEndpointModel, payload: dict[str, Any], *, operation: str,
        extra_body: dict[str, Any] | None = None,
        timeout_seconds: float = 180.0, stream_control: LLMStreamControl | None = None,
    ) -> dict[str, Any]:
        if self.native_model_required:
            raise self._native_required_error("encoded provider operation")
        from pal.llm.usage_normalization import usage_from_mapping
        binding = self._binding(endpoint)
        from pal.llm.model_adapter import supports_native_compaction
        if operation == "input_tokens":
            supported = binding.adapter is not None and binding.adapter.input_counter is not None
        else:
            supported = operation == "compact" and supports_native_compaction(binding.spec)
        if not supported:
            raise ValueError(f"endpoint does not support {operation}")
        request_id = f"llm_{operation}_{uuid4().hex}"
        request = EncodedTransportRequest(
            request_id=request_id, wire_shape=binding.context.wire_shape,
            timeout_seconds=timeout_seconds, payload=payload, extra_body=extra_body or {}, stream=False,
            operation=operation, stream_control=stream_control,
        )
        started = time.monotonic()
        evidence = WireResponseEvidence(binding.context.wire_shape)
        result: dict[str, Any] = {}
        status, error_type = "failed", ""
        try:
            frames = (binding.frames(request) if isinstance(binding, LLMEndpoint)
                      else self.transport.frames(binding.spec, request))
            with contextlib.closing(frames):
                for frame in frames:
                    evidence.observe(frame)
                    result = dict(frame.payload)
            if not result or result.get("error"):
                raise ValueError(f"{operation} returned no successful result")
            status = "success"
            return result
        except Exception as exc:
            error_type = type(exc).__name__
            raise
        finally:
            if operation == "compact":
                _log_input_transformations(evidence, endpoint=binding.spec, request_id=request_id,
                    operation=operation, status=status)
                usage = usage_from_mapping(result.get("usage") or None, input_accounting="inclusive_cache", final=True)
                from pal.llm.cache_wire import protocol_nodes
                marker_count = sum("prompt_cache_breakpoint" in node for _, node in protocol_nodes(payload))
                logger.info("prompt_cache_usage operation=compact endpoint=%s status=%s markers=%d input=%s read=%s write=%s elapsed=%.3f",
                            binding.spec.endpoint_id, status, marker_count, usage.input_tokens if usage.has("input_tokens") else None,
                            usage.cached_input_tokens if usage.has("cached_input_tokens") else None,
                            usage.cache_write_input_tokens if usage.has("cache_write_input_tokens") else None,
                            time.monotonic() - started)
            if operation == "compact":
                raw = result.get("usage") or {}
                attempt = LLMAttemptResult(
                    attempt_id=request_id, endpoint_id=binding.spec.endpoint_id,
                    model_id=binding.spec.model_id, provider=binding.spec.provider,
                    status=status, usage=usage_from_mapping(raw or None, input_accounting="inclusive_cache", final=True),
                    elapsed_seconds=time.monotonic() - started, error_type=error_type,
                    provider_generation_id=evidence.provider_generation_id,
                    returned_model=evidence.returned_model, actual_provider=evidence.actual_provider,
                    service_tier=evidence.service_tier, operation="compact",
                )
                if self.attempt_sink is not None:
                    self.attempt_sink(attempt)
                transport = self._transport()
                if isinstance(transport, LLMTransportAttemptReporter):
                    transport.report_attempt(endpoint, attempt)

    def configure_attempt_sink(self, sink: Callable[[LLMAttemptResult], Any]) -> None:
        self.attempt_sink = sink

    def invoke(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
        stream: bool = False, timeout_seconds: float = 600.0,
        projection: EncodedRequest | None = None,
        generation_input: NativeGenerationInput | None = None,
        native_sink: Callable[["NativeCandidate"], None] | None = None,
        submission_sink: Callable[[RequestSubmission], None] | None = None,
        recovery_permit: object | None = None,
    ) -> tuple[LLMResponseIR, tuple[LLMResponseUpdate, ...]]:
        updates = tuple(self._sync_updates(self._iterate(endpoint, request, stream=stream,
                                      timeout_seconds=timeout_seconds,
                                      projection=projection, generation_input=generation_input,
                                      native_sink=native_sink, submission_sink=submission_sink, recovery_permit=recovery_permit)))
        return updates[-1].response, updates

    def invoke_updates(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
        timeout_seconds: float = 600.0, stream_control: LLMStreamControl | None = None,
        projection: EncodedRequest | None = None,
        generation_input: NativeGenerationInput | None = None,
        native_sink: Callable[["NativeCandidate"], None] | None = None,
        submission_sink: Callable[[RequestSubmission], None] | None = None,
    ) -> Iterator[LLMResponseUpdate]:
        yield from self._sync_updates(self._update_program(
            endpoint, request, timeout_seconds=timeout_seconds, stream_control=stream_control,
            projection=projection, generation_input=generation_input, native_sink=native_sink, submission_sink=submission_sink,
            poll_native=False,
        ))

    @staticmethod
    def _sync_updates(program: Iterator[NativeUpdate]) -> Iterator[LLMResponseUpdate]:
        for value in program:
            if isinstance(value, (NativePull, NativePresentationUpdate, NativeAttemptRejected)):
                raise RuntimeError("synchronous native invocation received a private native effect")
            yield value

    def native_update_program(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
        timeout_seconds: float = 600.0, stream_control: LLMStreamControl | None = None,
        projection: EncodedRequest | None = None,
        generation_input: NativeGenerationInput | None = None,
        native_sink: Callable[["NativeCandidate"], None] | None = None,
        submission_sink: Callable[[RequestSubmission], None] | None = None,
        presentation: bool = False,
        stream: bool | None = None, retry_limit: int = 1,
    ) -> Iterator[NativeUpdate]:
        if self.native_model_host is None:
            raise RuntimeError("native update program requires the model host")
        yield from self._update_program(
            endpoint, request, timeout_seconds=timeout_seconds, stream_control=stream_control,
            projection=projection, generation_input=generation_input, native_sink=native_sink, submission_sink=submission_sink,
            poll_native=True, presentation=presentation, stream=stream, retry_limit=retry_limit,
        )

    def native_compact_program_advance(
        self, endpoint: LLMEndpointModel, attempt: int, measured: tuple[LLMRequestIR, NativeGenerationInput] | None = None,
        *, control: LLMStreamControl, start: bool = False, submit: bool = False, timeout_ms: int = 0, poll: bool,
    ) -> NativeCompactProgramResult:
        host, bridge = self.native_model_host, self.native_projection_bridge
        if host is None or bridge is None or not self.native_direct_projection:
            raise RuntimeError("native compact program owner unavailable")
        return advance_native_compact_program(host, self._binding(endpoint), attempt, measured,
            start=start, submit=submit, timeout_ms=timeout_ms, control=control, admission=self._native_admission,
            projection_bridge=bridge, poll=poll)

    def native_compact_descriptions(
        self, endpoint: LLMEndpointModel, attempt: int,
        source: tuple[LLMRequestIR, NativeGenerationInput],
        pending: tuple[LLMRequestIR, NativeGenerationInput] | None, *, control: LLMStreamControl,
    ) -> None:
        host, bridge = self.native_model_host, self.native_projection_bridge
        if host is None or bridge is None or not self.native_direct_projection:
            raise RuntimeError("native compact description owner unavailable")
        describe_native_compact_pair(host, self._binding(endpoint), attempt, source, pending,
                                     control=control, admission=self._native_admission, projection_bridge=bridge)

    def native_auxiliary_program(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *, kind: NativeAuxKind,
        mode: NativeCountMode = NativeCountMode.GENERATION, target: int = 0,
        timeout_seconds: float = 180.0, stream_control: LLMStreamControl | None = None,
        poll_native: bool, budget_plan: NativeBudgetPlan | None = None, measured_input: NativeGenerationInput | None = None,
        compact_count: CompactCountQuery | None = None, owned_compact: OwnedCompactQuery | None = None,
        owned_successor: OwnedSuccessorQuery | None = None,
        opening: Callable[[], NativeStreamReceipt] | None = None,
    ) -> Generator[NativePull, None, NativeCounted | NativeSourceTier | NativeCompactCount | NativeCompactionProposal | NativeCompactionEvidence | NativeCompactDescription]:
        if (self.native_model_host is None or not self.native_direct_projection or
                (not self.native_model_required and self.native_model_route(endpoint, request) is not NativeRouteReason.DIRECT)):
            raise RuntimeError("native auxiliary program requires the admitted direct model host")
        binding = self._binding(endpoint)
        marker_count: int | None = None
        def prepared_compact(count: int | None) -> None:
            nonlocal marker_count
            marker_count = count
        host = self.native_model_host
        from pal.llm.cache_policy import request_cache_context,binding_economic
        if self.native_model_required:
            economic=binding_economic(native_binding_policy(host,binding,request.metadata,
                minimum=self.prompt_cache.minimum_prefix_tokens,threshold=self.prompt_cache.rolling_net_threshold_tokens))
        else:
            economic = (self.prompt_cache.anthropic_policy(request_cache_context(binding.context, request.metadata))
                        if host.supports_anthropic_wire_diagnostics and host.supports_anthropic_provider_evidence
                        and host.supports_anthropic_acceptance else None)
        program = iterate_native_auxiliary(
            self.native_model_host, binding, request, kind=kind, mode=mode, target=target,
            timeout_seconds=timeout_seconds, control=stream_control, admission=self._native_admission,
            poll=poll_native, projection_bridge=self.native_projection_bridge, budget_plan=budget_plan, measured_input=measured_input,
            compact_count=compact_count, owned_compact=owned_compact, owned_successor=owned_successor,
            on_compact_prepared=prepared_compact if kind is NativeAuxKind.COMPACT else None,
            anthropic_policy=economic, opening=opening,
        )
        if kind is not NativeAuxKind.COMPACT:
            return (yield from program)
        # Report the same attempt and safe provider diagnostics as the
        # compatibility operation, without reconstructing its wire payload.
        from pal.llm.usage_normalization import usage_from_mapping
        request_id = f"llm_compact_{uuid4().hex}"
        started = time.monotonic()
        status, error_type = "failed", ""
        proposal: NativeCompactionProposal | None = None
        try:
            value = yield from program
            if not isinstance(value, NativeCompactionProposal):
                raise RuntimeError("invalid native compact receipt")
            proposal = value
            status = "success"
            return proposal
        except Exception as exc:
            error_type = type(exc).__name__
            raise
        finally:
            evidence = WireResponseEvidence(binding.context.wire_shape)
            raw = proposal.usage if proposal is not None else {}
            if proposal is not None:
                facts = proposal.diagnostics
                evidence.provider_generation_id = str(facts.get("id", "")).strip()
                evidence.returned_model = str(facts.get("model", "")).strip()
                evidence.actual_provider = str(facts.get("provider", "")).strip()
                evidence.service_tier = str(facts.get("service_tier", "")).strip()
                evidence.reasoning_context = str(facts.get("reasoning_context", "")).strip()
                evidence.input_transformations = thaw_json(facts.get("input_transformations"))
                evidence.output_reasoning_ids = tuple(facts.get("output_reasoning_ids", ()))
            _log_input_transformations(evidence, endpoint=binding.spec, request_id=request_id,
                operation="compact", status=status)
            usage = usage_from_mapping(raw or None, input_accounting="inclusive_cache", final=True)
            elapsed = time.monotonic() - started
            logger.info("prompt_cache_usage operation=compact endpoint=%s status=%s markers=%s input=%s read=%s write=%s elapsed=%.3f",
                        binding.spec.endpoint_id, status, marker_count if marker_count is not None else "unknown",
                        usage.input_tokens if usage.has("input_tokens") else None,
                        usage.cached_input_tokens if usage.has("cached_input_tokens") else None,
                        usage.cache_write_input_tokens if usage.has("cache_write_input_tokens") else None, elapsed)
            attempt = LLMAttemptResult(
                attempt_id=request_id, endpoint_id=binding.spec.endpoint_id,
                model_id=binding.spec.model_id, provider=binding.spec.provider,
                status=status, usage=usage, elapsed_seconds=elapsed, error_type=error_type,
                provider_generation_id=evidence.provider_generation_id,
                returned_model=evidence.returned_model, actual_provider=evidence.actual_provider,
                service_tier=evidence.service_tier, operation="compact",
            )
            if self.attempt_sink is not None:
                self.attempt_sink(attempt)
            transport = self._transport()
            if isinstance(transport, LLMTransportAttemptReporter):
                transport.report_attempt(endpoint, attempt)

    def native_response_program(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *, timeout_seconds: float,
        stream_control: LLMStreamControl | None = None, generation_input: NativeGenerationInput | None = None,
        recovery_permit: object | None = None,
    ):
        if self.native_model_host is None:
            raise RuntimeError("native response program requires the model host")
        terminal = None
        with contextlib.closing(self._iterate(
            endpoint, request, stream=False, timeout_seconds=timeout_seconds,
            stream_control=stream_control, poll_native=True, generation_input=generation_input, recovery_permit=recovery_permit,
        )) as updates:
            for value in updates:
                if isinstance(value, NativePull):
                    yield value
                else:
                    terminal = value.response
        if terminal is None:
            raise RuntimeError("native recovery produced no response")
        return terminal

    def _update_program(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
        timeout_seconds: float, stream_control: LLMStreamControl | None,
        projection: EncodedRequest | None,
        generation_input: NativeGenerationInput | None = None,
        native_sink: Callable[["NativeCandidate"], None] | None,
        submission_sink: Callable[[RequestSubmission], None] | None, poll_native: bool,
        presentation: bool = False, stream: bool | None = None, retry_limit: int = 1,
    ) -> Iterator[NativeUpdate]:
        streaming = bool(endpoint.supports_streaming and stream is not False)
        updates = self._iterate(endpoint, request, stream=streaming,
                                timeout_seconds=timeout_seconds, stream_control=stream_control,
                                projection=projection, generation_input=generation_input, native_sink=native_sink,
                                submission_sink=submission_sink, poll_native=poll_native, presentation=presentation and streaming, retry_limit=retry_limit)
        with contextlib.closing(updates):
            if streaming:
                yield from updates
            else:
                terminal = None
                for update in updates:
                    if isinstance(update, (NativePull, NativeAttemptRejected)):
                        yield update
                    elif isinstance(update, NativePresentationUpdate):
                        raise RuntimeError("presentation received on a non-streaming route")
                    else:
                        terminal = update.response
                if terminal is not None:
                    yield LLMResponseUpdate(terminal, delta_kind=LLMResponseDeltaKind.STATE)

    def _iterate(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
        stream: bool, timeout_seconds: float, stream_control: LLMStreamControl | None = None,
        projection: EncodedRequest | None = None,
        generation_input: NativeGenerationInput | None = None,
        native_sink: Callable[["NativeCandidate"], None] | None = None,
        submission_sink: Callable[[RequestSubmission], None] | None = None,
        poll_native: bool = False,
        presentation: bool = False,
        retry_limit: int = 1,
        recovery_permit: object | None = None,
    ) -> Iterator[NativeUpdate]:
        if recovery_permit is not None:
            if not isinstance(self.transport, DirectEndpointTransport):
                raise LLMTransportError("native recovery requires a detached endpoint descriptor")
            binding = self.transport.detached_native_binding(endpoint)
        else:
            binding = self._binding(endpoint)
        if isinstance(binding, LLMEndpoint):
            stream = stream or binding.auth.force_stream
        endpoint = binding.spec
        native_host = self.native_model_host
        selected_policy = (native_binding_policy(native_host,binding,request.metadata,
            minimum=self.prompt_cache.minimum_prefix_tokens,threshold=self.prompt_cache.rolling_net_threshold_tokens)
            if self.native_model_required and native_host is not None else None)
        if self.native_model_required and projection is not None:
            raise self._native_required_error("wire_policy")
        if native_host is not None and self.native_model_auto and recovery_permit is None and not self.native_model_required:
            with self._binding_lock:
                reason = NativeRouteAdmission.select(binding, request, root_instructions=native_host.supports_root_instructions,
                                                   shape_policy=native_host.supports_shape_policy,
                                                   anthropic_scope=native_host.supports_anthropic_scope,
                                                   automatic_cache=native_host.supports_automatic_cache,
                                                   response_markers=self._native_marker_generation(native_host),
                                                   completion_markers=self._native_completion_marker_generation(native_host),
                                                   anthropic_economics=self._native_anthropic_generation(native_host),
                                                   gemini_evidence=native_host.supports_gemini_provider_evidence,
                                                   generation_context=native_host.supports_generation_context,
                                                   subscription_access=self.native_direct_projection and native_subscription_available(native_host),
                                                   vision_projection=native_host.supports_vision_projection,native_binding=selected_policy,
                                                   check_semantics=True)
            if projection is not None and reason is NativeRouteReason.DIRECT:
                reason = NativeRouteReason.WIRE_POLICY  # pinned compatibility plan
            if reason is not NativeRouteReason.DIRECT:
                native_host = None
                logger.info("LLM shape route endpoint=%s route=compatibility reason=%s", endpoint.endpoint_id, reason.value)
            else:
                logger.debug("LLM shape route endpoint=%s route=native_direct", endpoint.endpoint_id)
        if self.native_model_required and native_host is None:
            raise self._native_required_error("missing native route")
        if poll_native and native_host is None:
            # A concurrently retired profile cannot enter the blocking
            # compatibility worker from a prepared owner-loop program.
            raise LLMEndpointSpecStaleError("native route no longer admitted")
        native_direct = self.native_direct_projection and native_host is not None
        if recovery_permit is not None and (not native_direct or native_host is None or not native_host.owns_recovery_binding):
            raise LLMTransportError("native recovery cannot enter compatibility invocation")
        if retry_limit > 1 and (not native_direct or native_host is None or not native_host.owns_logical_retry or not poll_native):
            raise LLMTransportError("native logical retry cannot enter compatibility invocation")
        shape = binding.context.wire_shape
        # Runtime installs the validated turn snapshot; direct invoker callers
        # still resolve trusted endpoint capabilities.
        from pal.llm.cache_policy import request_cache_context
        observer = (native_observer_context(binding,request.metadata,selected_policy) if selected_policy is not None else
                    request_cache_context(binding.context,request.metadata))
        capabilities=dict(observer.capabilities)
        from pal.llm.replay_compatibility import REPLAY_BINDINGS_KEY
        capabilities[REPLAY_BINDINGS_KEY] = request.metadata.get(REPLAY_BINDINGS_KEY, ())
        context = replace(observer,capabilities=capabilities)
        codec = binding.codec
        # N3 (review NEXT_STEPS §4.1): the owner may hand the immutable,
        # already-projected wire encode for THIS attempt — typed input, not
        # a mutable session smuggled through metadata.  Prepared owner-side
        # against the resolved endpoint, it replaces the raw codec encode
        # exactly here; every downstream consumer (cache coordinator,
        # transport, decode) sees the same bytes it would have produced.
        request_id = f"llm_{uuid4().hex}"
        started_at = time.monotonic()
        evidence = WireResponseEvidence(shape)
        lifetime_resolver = None
        if native_direct and self.native_model_required:
            def lifetime_resolver(ttls: tuple[str, ...]) -> NativeCacheLifetime:
                assert native_host is not None
                return native_cache_lifetime(native_host,binding,context,ttls)
        if native_direct:
            if projection is not None:
                raise ValueError("legacy encoded projection cannot enter the native direct path")
            plan, diagnostics = self.prompt_cache.prepare_native_attempt(request, context, request_id,
                marker_evidence=native_host is not None and native_host.supports_marker_evidence,
                completion_marker_evidence=native_host is not None and native_host.supports_completion_wire_diagnostics
                    and native_host.supports_completion_provider_evidence,
                anthropic_evidence=native_host is not None and native_host.supports_anthropic_wire_diagnostics
                    and native_host.supports_anthropic_provider_evidence and native_host.supports_anthropic_acceptance,
                native_lifetime=lifetime_resolver,native_binding=selected_policy)
            encoded = None
        else:
            raw_encoded = projection if projection is not None else codec.encode(request, context)
            plan, encoded, diagnostics = self.prompt_cache.prepare_attempt(
                request, context, raw_encoded, request_id,
                finalize_request=lambda value: apply_provider_request_hooks(value, context),
            )
        epoch = str(request.metadata.get("keepalive_compact_epoch") or "")
        resident = request.logical_scope_id == "pal:resident" and not request.metadata.get("transient_history")
        # A semantic warm compact is transient history under the resident
        # logical scope. It can consume an existing claim, but must not
        # publish a new Python keepalive anchor from the compact response.
        carrier_admission = resident or bool(epoch and request.logical_scope_id == "pal:resident")
        marker_carrier = (self.native_model_required and native_host is not None and plan.native_marker_policy is not None
                          and plan.mode == "explicit" and marker_keepalive_supported(native_host,binding))
        keepalive_requested = (carrier_admission and native_host is not None and (
            (plan.native_anthropic_policy is not None and anthropic_keepalive_supported(native_host,binding)) or marker_carrier))
        compact_token: NativeKeepaliveToken | None = None
        capture_generation = 0
        with self._binding_lock:
            if epoch:
                fingerprint = endpoint_spec_fingerprint(binding.spec)
                if plan.native_anthropic_policy is not None or marker_carrier:
                    compact_token = self.keepalive.anthropic_compact_token(epoch, fingerprint)
                    valid = keepalive_requested and compact_token is not None
                else:
                    valid = (self.keepalive.prove_compact(epoch, fingerprint, encoded) if encoded is not None
                             else native_direct and self.keepalive.compact_valid(epoch, fingerprint))
                if not valid:
                    raise ValueError("hot cache compaction prefix no longer matches")
            if resident:
                if not (epoch and native_direct):
                    self.clear_keepalive()
                else:
                    self._keepalive_generation += 1
                capture_generation = self._keepalive_generation
        submitted = False

        def observe_submission() -> None:
            nonlocal submitted
            if submitted:
                return
            submitted = True
            self.prompt_cache.submit_attempt(plan, request_id=request_id, diagnostics=diagnostics)
            if submission_sink is not None:
                submission_sink(RequestSubmission(
                    request_id=request_id,
                    endpoint_id=str(endpoint.endpoint_id),
                    model_id=str(endpoint.model_id),
                    message_ids=request.message_ids(),
                ))

        scope_id = request.logical_scope_id or request.metadata.get("prompt_cache_scope_id")
        chain = bool(
            encoded is not None and scope_id and isinstance(binding, LLMEndpoint) and binding.spec.supports_response_continuation
            and not encoded.applied_cache_breakpoint_message_ids
            and not {"input", "model", "instructions", "system_instruction"}.intersection(encoded.extra_body)
        )
        scope = (scope_id, binding.lineage_generation) if isinstance(binding, LLMEndpoint) else None
        prefix = self.lineage.match(scope, request.messages, encoded.payload,
                                    instructions_are_suffix=encoded.instructions_are_suffix) if chain else None
        wire_sends = []
        first_frame_seconds = None

        def record_send(chained: bool, size: int) -> None:
            wire_sends.append({"mode": "previous_id" if chained else "full", "bytes": size})

        transport_request = None if encoded is None else EncodedTransportRequest(
            on_wire_send=record_send, request_id=request_id, wire_shape=shape, timeout_seconds=float(timeout_seconds),
            payload=encoded.payload, extra_body=encoded.extra_body, response_prefix=prefix,
            stream=stream, stream_control=stream_control,
            on_submitted=observe_submission,
        )
        status, error_type = "failed", ""
        last: LLMResponseUpdate | None = None
        last_preview: NativePresentationUpdate | None = None
        frames = None
        decoded = None
        frame_count = 0
        last_event_type = ""
        completed_output = None
        failure_capture = DecodeFailureCapture()
        native_capture_observed = False

        def observe_native_failure(capture: NativeDiagnosticFrames | None) -> None:
            nonlocal native_capture_observed, frame_count
            native_capture_observed = True
            try:
                failure_capture.observe_native_failure(capture)
            except Exception:
                # Optional diagnostics cannot supersede the model failure.
                failure_capture.capture_errors += 1
            frame_count = failure_capture.total_frames

        def save_failure(exc: BaseException) -> None:
            if native_host is not None and not native_capture_observed:
                # A legacy image or an adapter failure may not have a
                # joined frame receipt. Empty evidence is not a complete
                # record of the provider response.
                observe_native_failure(None)
            capture_path = failure_capture.save(
                exc, endpoint_id=str(endpoint.endpoint_id), model_id=str(endpoint.model_id),
                wire_shape=shape.value, attempt_id=request_id, streaming=stream,
                provider_generation_id=evidence.provider_generation_id,
                actual_provider=evidence.actual_provider,
                returned_model=evidence.returned_model,
                request_context=request.metadata.get("failure_context"),
                request_context_reader=(request.native_failure_context.materialize
                                        if request.native_failure_context is not None else None),
                turn_id=str(request.metadata.get("turn_id") or ""),
                llm_round_index=request.metadata.get("llm_round_index"),
            )
            # Raw response frames and R stay in the private capture. Service
            # logs identify the attempt and preserve the redacted exception.
            logger.warning(
                "LLM %s failed endpoint=%s model=%s shape=%s attempt=%s "
                "generation=%s frames=%s last_event=%r reason=%r capture=%s failed_at=%s\n%s",
                "decode" if isinstance(exc, ShapeDecodeError) else "response",
                endpoint.endpoint_id, endpoint.model_id, shape.value, request_id,
                evidence.provider_generation_id, frame_count, last_event_type,
                diagnostic_text(exc, limit=500), capture_path or "unavailable",
                datetime.now(timezone.utc).isoformat(), exception_report(exc),
            )

        def observed_frames():
            nonlocal frames, frame_count, last_event_type, first_frame_seconds, completed_output
            if transport_request is None:
                raise RuntimeError("native direct request entered the legacy frame path")
            frames = iter(binding.frames(transport_request) if isinstance(binding, LLMEndpoint)
                          else self._transport().frames(endpoint, transport_request))
            for frame in frames:
                failure_capture.observe(frame)
                if frame_count == 0:
                    first_frame_seconds = time.monotonic() - started_at
                frame_count += 1
                last_event_type = str(frame.payload.get("event_type") or frame.payload.get("type") or "")[:120]
                if chain and shape == WireShape.OPENAI_RESPONSE and last_event_type == "response.completed":
                    completed_output = frame.payload.get("response", {}).get("output")
                observe_submission()
                evidence.observe(frame)
                yield frame

        # P4: capture native continuation material BEFORE response hooks can
        # drop it; semantics flow through untouched (pass-through iterator).
        from pal.llm.native_capture import decode_with_capture

        capture = None

        prepared_receipt: NativePreparedEvidence | None = None

        native_settlement: NativeGenerationSettlement | None = None
        offered_token: NativeKeepaliveToken | None = None

        def joined_generation(value: NativeGenerationSettlement) -> None:
            nonlocal native_settlement
            if native_settlement is not None:
                raise LLMTransportError("duplicate native generation acceptance authority")
            native_settlement = value

        def native_prepared(value: NativePreparedEvidence) -> None:
            nonlocal plan, prepared_receipt
            if native_direct:
                if (plan.native_marker_policy is not None and native_host is not None
                        and (self._native_marker_generation(native_host) if shape is WireShape.OPENAI_RESPONSE
                             else self._native_completion_marker_generation(native_host)) and value.wire_description is None):
                    raise LLMTransportError("native marker generation omitted wire diagnostics")
                plan = self.prompt_cache.bind_native_markers(plan, request, context, value.markers,
                    request_id=request_id, diagnostics=diagnostics, wire_description=value.wire_description)
                plan = self.prompt_cache.bind_native_anthropic(plan, request, context, value.anthropic,
                    request_id=request_id, diagnostics=diagnostics, wire_description=value.wire_description)
                if epoch:
                    fingerprint = endpoint_spec_fingerprint(binding.spec)
                    # Successful prepare is the native proof receipt. The upper
                    # expiry/claim must still be current before first pull.
                    consumed = (self.keepalive.consume_anthropic_compact(epoch, fingerprint, compact_token)
                                if compact_token is not None
                                else self.keepalive.consume_native_compact(epoch, fingerprint, value.markers))
                    if not consumed:
                        raise ValueError("hot cache compaction prefix no longer matches")
            prepared_receipt = value
            diagnostics.update(
                native_projection_source=value.source.value, native_left_count=value.left_count,
                native_right_count=value.right_count, native_wire_bytes_prepared=value.wire_bytes,
            )

        attempt_settled = False

        def reset_attempt(identity: str) -> None:
            nonlocal request_id, started_at, evidence, submitted, plan, diagnostics, prepared_receipt
            nonlocal failure_capture, native_capture_observed, frame_count, last_event_type, wire_sends, first_frame_seconds
            nonlocal attempt_settled, last, last_preview
            if not attempt_settled or not identity or identity == request_id or submitted:
                raise LLMTransportError("invalid logical retry observer transition")
            request_id = identity
            started_at = time.monotonic()
            evidence = WireResponseEvidence(shape)
            plan, diagnostics = self.prompt_cache.prepare_native_attempt(request, context, request_id,
                marker_evidence=native_host is not None and native_host.supports_marker_evidence,
                completion_marker_evidence=native_host is not None and native_host.supports_completion_wire_diagnostics
                    and native_host.supports_completion_provider_evidence,
                anthropic_evidence=native_host is not None and native_host.supports_anthropic_wire_diagnostics
                    and native_host.supports_anthropic_provider_evidence and native_host.supports_anthropic_acceptance,
                native_lifetime=lifetime_resolver,native_binding=selected_policy)
            submitted = False
            prepared_receipt = None
            failure_capture = DecodeFailureCapture()
            native_capture_observed = False
            frame_count = 0
            last_event_type = ""
            wire_sends = []
            first_frame_seconds = None
            last = None
            last_preview = None
            attempt_settled = False

        def retry_opened(identity: str, prepared: NativePreparedEvidence) -> None:
            reset_attempt(identity)
            native_prepared(prepared)

        def attempt_facts(status: str, error_type: str):
            usage = evidence.usage
            attempt = LLMAttemptResult(
                attempt_id=request_id, endpoint_id=str(endpoint.endpoint_id),
                model_id=str(endpoint.model_id), provider=str(endpoint.provider),
                status=status, usage=usage,
                provider_generation_id=evidence.provider_generation_id,
                returned_model=evidence.returned_model, actual_provider=evidence.actual_provider,
                service_tier=evidence.service_tier, elapsed_seconds=time.monotonic() - started_at,
                error_type=error_type,
                native_payload_json=(
                    _captured_native_payload(capture) if capture is not None else ""
                ),
            )
            diag = dict(
                diagnostics, request_id=request_id, endpoint_id=attempt.endpoint_id,
                model_id=attempt.model_id, provider_id=attempt.provider, wire_shape=shape.value,
                finish_reason=(last.response.finish_reason.value if last is not None else
                               last_preview.finish_reason.value if last_preview is not None else ""),
                elapsed_seconds=attempt.elapsed_seconds, provider_generation_id=attempt.provider_generation_id,
                returned_model=attempt.returned_model, actual_provider=attempt.actual_provider,
                service_tier=attempt.service_tier,
                reasoning_context=evidence.reasoning_context, wire_sends=wire_sends,
                first_frame_seconds=first_frame_seconds,
                prompt_cache_diagnostics=evidence.prompt_cache_diagnostics,
                input_transformations=evidence.input_transformations,
                output_reasoning_ids=evidence.output_reasoning_ids,
            )
            return usage, attempt, diag

        def report_attempt(attempt: LLMAttemptResult) -> None:
            transport = self._transport()
            if isinstance(transport, LLMTransportAttemptReporter):
                transport.report_attempt(endpoint, attempt)
            elif isinstance(transport, LLMTransportUsageReporter):
                transport.report_usage(endpoint, request_id=attempt.attempt_id, usage=attempt.usage, provider_response_count=1)

        def rejected_attempt(receipt: NativeAttemptRejected) -> None:
            nonlocal attempt_settled
            if receipt.response_id != request_id:
                reset_attempt(receipt.response_id)
            if attempt_settled or submitted:
                raise LLMTransportError("native retry rejected an already settled or accepted attempt")
            if receipt.failure.evidence is not None:
                evidence.observe_native(receipt.failure.evidence)
            observe_native_failure(receipt.failure.diagnostic_frames)
            if not receipt.delay_ms:
                # The native invocation raises the exact final failure on
                # its next resume. Ordinary terminal settlement owns it.
                return
            error = native_failure_exception(receipt.failure)
            save_failure(error)
            usage, attempt, diag = attempt_facts("failed", type(error).__name__)
            first = self.attempt_sink(attempt) if self.attempt_sink is not None else True
            if first is False:
                self.prompt_cache.discard_accounted_attempt(plan, request_id)
            else:
                if plan.native_anthropic_policy is not None and plan.native_anthropic is not None:
                    diag["native_economic_settlement"] = "discarded"
                _log_input_transformations(evidence, endpoint=endpoint, request_id=request_id,
                    operation=str(diagnostics.get("operation") or "generate"), status="failed",
                    turn_id=str(diagnostics.get("turn_id") or ""), round_index=diagnostics.get("round_index"),
                    prefix_diagnostics=diagnostics)
                self.prompt_cache.record_attempt(plan, status="failed", usage=usage,
                    applied_cache_breakpoint_message_ids=tuple(point.message_id for point in plan.native_markers.points)
                    if plan.native_markers is not None else plan.native_anthropic.applied if plan.native_anthropic is not None else (),
                    error=type(error).__name__, **diag)
                report_attempt(attempt)
            attempt_settled = True

        def native_head(http_status: int, wire_size: int, previous_parent: bool = False) -> None:
            nonlocal first_frame_seconds
            first_frame_seconds = time.monotonic() - started_at
            record_send(previous_parent, wire_size)
            if 200 <= http_status < 300:
                observe_submission()

        def native_socket_send(wire_size: int, previous_parent: bool) -> None:
            record_send(previous_parent, wire_size)
            observe_submission()

        def native_socket_frame() -> None:
            nonlocal first_frame_seconds
            if first_frame_seconds is None:
                first_frame_seconds = time.monotonic() - started_at

        try:
            if native_host is not None:
                decoded = iterate_native_model(
                    native_host, binding, request, encoded, stream=stream,
                    timeout_seconds=timeout_seconds, response_id=request_id, chain=chain,
                    control=stream_control, on_head=native_head, on_prepared=native_prepared,
                    admission=self._native_recovery_admission if recovery_permit is not None else self._native_admission, poll=poll_native,
                    projection_bridge=self.native_projection_bridge, generation_input=generation_input if native_direct else None,
                    presentation=presentation, on_evidence=lambda value: evidence.observe_native(value), on_parent_head=native_head,
                    on_socket_send=native_socket_send, on_socket_frame=native_socket_frame,
                    on_failure_frames=observe_native_failure,
                    anthropic_policy=plan.native_anthropic_policy,
                    on_settlement=joined_generation if (plan.native_anthropic_policy is not None or keepalive_requested
                        or self.native_model_required and plan.native_marker_policy is not None) else None,
                    keepalive_requested=keepalive_requested, compact_token=compact_token,
                    retry_limit=retry_limit, retry_entropy=random.randrange(1_000_001) if retry_limit > 1 else 0,
                    on_retry_opened=retry_opened if retry_limit > 1 else None,
                    retain_recovery_binding=native_direct and self.native_model_required and recovery_permit is None,
                    recovery_permit=recovery_permit,
                )
            else:
                hook_context = ProviderResponseHookContext(
                    str(endpoint.endpoint_id), str(endpoint.provider), str(endpoint.model_id), shape, request,
                )
                capture = decode_with_capture(
                    codec.split(observed_frames(), context),
                    endpoint_id=str(endpoint.endpoint_id), model_id=str(endpoint.model_id),
                )
                decoded = decode_response_blocks(binding.response_hooks.normalize_blocks(hook_context, capture))
            for update in decoded:
                if isinstance(update, NativeAttemptRejected):
                    rejected_attempt(update)
                    if update.delay_ms:
                        yield update
                    continue
                if isinstance(update, NativePull):
                    yield update
                    continue
                if isinstance(update, NativePresentationUpdate):
                    if not presentation:
                        raise RuntimeError("unexpected native presentation receipt")
                    last_preview = update
                    yield update
                    continue
                response = replace(update.response, attempt_ids=(request_id,))
                if native_host is not None:
                    if response.usage.reported:
                        evidence.usage = response.usage
                    prefer_wire = (shape is WireShape.OPENAI_RESPONSE and native_host.supports_complete_provider_evidence
                                   or shape is WireShape.OPENAI_COMPLETION and native_host.supports_completion_provider_evidence
                                   or shape is WireShape.ANTHROPIC_MESSAGES and native_host.supports_anthropic_provider_evidence
                                   or shape is WireShape.GEMINI_INTERACTIONS and native_host.supports_gemini_provider_evidence)
                    if response.provider_generation_id and (not prefer_wire or not evidence.provider_generation_id):
                        evidence.provider_generation_id = response.provider_generation_id
                    if response.returned_model and (not prefer_wire or not evidence.returned_model):
                        evidence.returned_model = response.returned_model
                    if response.actual_provider and (not prefer_wire or not evidence.actual_provider):
                        evidence.actual_provider = response.actual_provider
                    if response.service_tier and (not prefer_wire or not evidence.service_tier):
                        evidence.service_tier = response.service_tier
                    if response.reasoning_context:
                        evidence.reasoning_context = response.reasoning_context
                if response.message.has_certified_native_replay:
                    # The selected native shape already accepted replay
                    # against its exact semantic result. No Python replay
                    # decode or hook repair is authorized on this path.
                    replay = response.message.replay
                    if native_host is None or replay is None or not replay.matches(
                            wire_shape=shape, endpoint_id=str(endpoint.endpoint_id), model_id=str(endpoint.model_id)):
                        raise ProviderResponseHookError("native accepted replay belongs to a different endpoint")
                elif native_direct and self.native_model_required and response.message.state == MessageState.COMPLETE:
                    # No Python replay repair/codec is authorized by a native
                    # terminal. A missing replay is explicit; an uncertified
                    # nonempty replay is a protocol failure, not a fallback.
                    if response.message.native_response_pin is None:
                        raise ProviderResponseHookError("native terminal omitted its response pin")
                    if response.message.replay is not None and response.finish_reason not in {LLMFinishReason.ERROR, LLMFinishReason.CONTENT_FILTER}:
                        raise ProviderResponseHookError("native terminal omitted accepted replay proof")
                elif (response.message.state == MessageState.COMPLETE
                        and response.finish_reason not in {LLMFinishReason.ERROR, LLMFinishReason.CONTENT_FILTER}):
                    from pal.llm.replay_acceptance import bind_accepted_replay

                    message = bind_accepted_replay(
                        response.message,
                        materialize_replay(response.message.replay or (capture.replay if capture is not None else None), response.tool_calls),
                        provider_id=str(endpoint.provider),
                    )
                    # An equivalent acceptance keeps the exact native
                    # message pin. Actual authored transformations lose it.
                    if response.message.native_response_pin is not None and message == response.message:
                        message = response.message
                    response = replace(response, message=message)
                last = replace(update, response=response)
                yield last
            if last is None or (not last.response.message.parts and last.response.finish_reason not in {LLMFinishReason.LENGTH, LLMFinishReason.ERROR}):
                raise RuntimeError("LLM stream completed without semantic output")
            status = "failed" if last.response.finish_reason == LLMFinishReason.ERROR else "success"
            replay = last.response.message.replay
            if (chain and capture is not None and status == "success" and replay and not replay.source_payload and
                    last.response.finish_reason in {LLMFinishReason.STOP, LLMFinishReason.TOOL_CALLS} and
                    request.metadata.get("purpose") != "memory_compaction_engine" and
                    capture.replay and capture.replay.payload == replay.payload):
                key = "steps" if shape == WireShape.GEMINI_INTERACTIONS else "output"
                output = replay.payload.get(key)
                if shape == WireShape.GEMINI_INTERACTIONS or (completed_output and completed_output == output):
                    self.lineage.remember(scope, last.response.message.message_id, evidence.provider_generation_id,
                                          encoded.payload, output,
                                          instructions_are_suffix=encoded.instructions_are_suffix)
            if status == "failed":
                save_failure(RuntimeError("Provider returned finish_reason=error"))
        except BaseException as exc:
            status = "cancelled" if isinstance(exc, (GeneratorExit, asyncio.CancelledError, LLMStreamCancelledError)) or bool(
                stream_control and stream_control.cancelled
            ) else "failed"
            error_type = type(exc).__name__
            if status == "failed" and not attempt_settled:
                save_failure(exc)
            elif status == "failed":
                logger.warning("Native logical retry failed after settlement: %s", diagnostic_text(exc, limit=500))
            # Preserve the original exception type for existing retry policy.
            with contextlib.suppress(AttributeError, TypeError):
                exc.llm_attempt_recorded = attempt_settled or self.attempt_sink is not None
            raise
        finally:
            try:
                # Compatibility observer: expose a derived view of accepted replay,
                # never the independent pre-hook capture used for diagnostics.
                if native_sink is not None and status == "success" and last is not None:
                    try:
                        from pal.llm.replay_acceptance import native_candidate_from_accepted_message

                        candidate = native_candidate_from_accepted_message(last.response.message)
                    except Exception:
                        candidate = None
                    if candidate is not None:
                        try:
                            native_sink(candidate)
                        except Exception:
                            pass
                for iterator in (decoded, frames):
                    close = getattr(iterator, "close", None)
                    if callable(close):
                        with contextlib.suppress(Exception):
                            close()
                if not attempt_settled:
                    usage, attempt, diag = attempt_facts(status, error_type)
                    first_settlement = self.attempt_sink(attempt) if self.attempt_sink is not None else True
                    if native_settlement is not None:
                        accepted = (status == "success" and first_settlement is not False
                                    and (self.prompt_cache.native_anthropic_accepts(plan) if plan.native_anthropic_policy is not None
                                         else self.prompt_cache.native_markers_accepts(plan))
                                    and not (stream_control and stream_control.cancelled))
                        settlement = native_settlement.finish(accepted)
                        if isinstance(settlement, NativeCarrierSettlement):
                            offered_token = settlement.keepalive_token
                        elif settlement is not None:
                            offered_token = settlement.keepalive_token
                            self.prompt_cache.bind_native_anthropic_settlement(plan, settlement)
                            diag["native_economic_settlement"] = settlement.kind.name.lower()
                        elif accepted and plan.native_anthropic_policy is not None and native_host is not None and native_host.supports_anthropic_ledger_observation:
                            raise LLMTransportError("native Anthropic settlement observation missing")
                        else:
                            diag["native_economic_settlement"] = "unavailable" if accepted else "discarded"
                    elif plan.native_anthropic_policy is not None:
                        if status == "success":
                            raise LLMTransportError("native Anthropic success omitted acceptance authority")
                        if plan.native_anthropic is not None:
                            diag["native_economic_settlement"] = "discarded"
                    if first_settlement is False:
                        self.prompt_cache.discard_accounted_attempt(plan, request_id)
                    else:
                        _log_input_transformations(evidence, endpoint=endpoint, request_id=request_id,
                            operation=str(diagnostics.get("operation") or "generate"), status=status,
                            turn_id=str(diagnostics.get("turn_id") or ""),
                            round_index=diagnostics.get("round_index"), prefix_diagnostics=diagnostics)
                        if status == "success":
                            self.prompt_cache.record_success(plan, usage,
                                applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids if encoded is not None else
                                    tuple(point.message_id for point in plan.native_markers.points) if plan.native_markers is not None else
                                    plan.native_anthropic.applied if plan.native_anthropic is not None else (), **diag)
                            if (resident and submitted and plan.reminder and plan.mode == "explicit"
                                    and (prepared_receipt is None or prepared_receipt.current_generation)
                                    and (encoded is not None and encoded.applied_cache_breakpoint_message_ids
                                         or plan.native_markers is not None and plan.native_markers.points or offered_token is not None)):
                                try:
                                    ttls = tuple(p.ttl for p in plan.breakpoints)
                                    if lifetime_resolver is not None:
                                        lifetime = lifetime_resolver(ttls)
                                        if lifetime.paid is None:
                                            profile = None
                                        else:
                                            read, write, output, price, ttl, output_limit = lifetime.paid
                                            profile = KeepaliveProfile(read, write, output, ttl, output_limit, price)
                                    else:
                                        profile = keepalive_profile(binding.spec, ttls)
                                    if profile is not None and plan.reminder.ttl_seconds < profile.ttl_seconds:
                                        profile = replace(profile, ttl_seconds=plan.reminder.ttl_seconds)
                                    if profile is not None:
                                        material: KeepaliveMaterial | None = None
                                        heartbeat = codec.prepare_keepalive(encoded, context) if encoded is not None else None
                                        if (not self.native_model_required and encoded is None and prepared_receipt is not None and plan.native_markers is not None and
                                                native_host is not None and native_host.supports_provider_evidence):
                                            material_candidate = NativeKeepaliveMaterial(request, plan.native_markers, prepared_receipt.left)
                                            if material_candidate.supported(context):
                                                material = material_candidate
                                        if offered_token is not None:
                                            material = NativeAnthropicKeepaliveMaterial(offered_token)
                                        if heartbeat is not None or material is not None:
                                            with self._binding_lock:
                                                if capture_generation == self._keepalive_generation and not self._native_closing:
                                                    retained = self.keepalive.capture(epoch=plan.reminder.observation_id, endpoint_id=binding.spec.endpoint_id,
                                                        binding=endpoint_spec_fingerprint(binding.spec), scope_key=plan.scope_key,
                                                        turn_id=str(request.metadata.get("turn_id") or ""), encoded=encoded,
                                                        native=material, plan_sequence=plan.plan_sequence, profile=profile, usage=usage, started_at=started_at,
                                                        provider=evidence.actual_provider)
                                                    if retained and isinstance(material, NativeAnthropicKeepaliveMaterial):
                                                        offered_token = None
                                                    self._drop_keepalive(self.keepalive.retire_inactive_anthropic())
                                except Exception:
                                    # Optional idle optimization must never fail an accepted response.
                                    logger.exception("Could not retain a keepalive anchor")
                        else:
                            self.prompt_cache.record_attempt(plan, status=status, usage=usage,
                                applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids if encoded is not None else
                                    tuple(point.message_id for point in plan.native_markers.points) if plan.native_markers is not None else
                                    plan.native_anthropic.applied if plan.native_anthropic is not None else (),
                                error=error_type, **diag)
                        report_attempt(attempt)
            finally:
                try:
                    if native_settlement is not None and not native_settlement.settled:
                        native_settlement.finish(False)
                finally:
                    if compact_token is not None:
                        self.keepalive.discard_anthropic_compact(compact_token)
                        self._drop_keepalive(compact_token)
                    self._drop_keepalive(offered_token)

    def _transport(self) -> LLMJSONTransportPort:
        if self.transport is None:
            raise RuntimeError("LLM JSON transport is not configured")
        return self.transport


def _captured_native_payload(capture) -> str:
    """Best-effort native payload for diagnostics; authoritative capture is
    consumed by the projection session owner, not by the attempt record."""

    try:
        candidate = capture.result()
    except Exception:
        return ""
    if candidate is None:
        return ""
    return candidate.payload_json
