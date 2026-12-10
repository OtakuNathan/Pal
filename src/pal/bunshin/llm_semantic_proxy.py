"""Native semantic model execution behind the Manager's authorized RPC boundary.

Only admitted value requests cross this seam. The native image owns provider
encoding, authorization, transport and response acceptance. No provider
transport or SDK is exposed to a role.
"""
from __future__ import annotations

import asyncio
import contextlib
import hashlib
import json
from collections.abc import AsyncGenerator, Iterable, Mapping
from contextvars import ContextVar
from copy import deepcopy
from dataclasses import asdict, dataclass, field, replace
from pathlib import Path
from functools import partial
from typing import Any, Protocol

from pal.bunshin.llm_admission import RoleSemanticRequest, SemanticOperation, authorize_role_semantic_request
from pal.bunshin.native_role_model_data import NativeManagerModelData
from pal.bunshin.native_role_settings import NativeRoleSettingsSnapshot
from pal.bunshin.llm_proxy import LLMProxyError
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.attempts import LLMAttemptResult
from pal.llm.output_recovery import stream_recovery_updates
from pal.llm.ir import LLMFinishReason, LLMMessageIR, LLMRequestIR, LLMResponseDeltaKind, LLMResponseIR, LLMResponseUpdate, MessageRole, MessageState, ReplayEnvelope
from pal.llm.models import LLMEndpointModel
from pal.llm.native_model_invocation import NativePull
from pal.llm.native_model_service import NativeAttemptRejected, NativeAuxKind, NativeCompactionProposal, NativeCountMode, NativeCounted
from pal.llm.request_contracts import NATIVE_LOCAL_REQUEST_FIELDS, RequestSubmission
from pal.llm.runtime import LLMRuntime
from pal.llm.compaction import NATIVE_WINDOW_KEY, validate_native_window
from pal.llm.serde import message_to_payload, part_to_payload, response_to_payload
from pal.llm.transport_contracts import LLMStreamControl
from pal.llm.usage import LLMUsageLedger
from pal.llm.native_usage import NativeUsageLedger
from pal.shared.json_values import thaw_json


_ROLE_LOCAL_REQUEST = frozenset({"bunshin_run_id", "max_output_tokens_source", "prompt_observation_tag"})
_ROLE_LOCAL_MESSAGE = frozenset({"_pal_input_id", "recovery_of", "retry_note"})
_ATTEMPT_RECEIPTS: ContextVar[list[LLMAttemptResult] | None] = ContextVar("semantic_attempt_receipts", default=None)


def _receive_next(program, receipts):
    # The sidecar may advance a generator in different asyncio tasks.
    # Bind the observation sink only for one synchronous owner step.
    token = _ATTEMPT_RECEIPTS.set(receipts)
    try:
        return next(program)
    finally:
        _ATTEMPT_RECEIPTS.reset(token)


def _attempt_value(attempt: LLMAttemptResult) -> dict[str, Any]:
    usage = asdict(attempt.usage)
    usage["reported_fields"] = list(usage["reported_fields"])
    usage["raw_counters"] = [list(item) for item in usage["raw_counters"]]
    return {"event": "semantic_attempt", "attempt_id": attempt.attempt_id, "status": attempt.status,
            "usage": usage, "provider_generation_id": attempt.provider_generation_id,
            "returned_model": attempt.returned_model, "actual_provider": attempt.actual_provider,
            "service_tier": attempt.service_tier, "error_type": attempt.error_type}


def _replay_digest(message: LLMMessageIR) -> str | None:
    if message.replay is None:
        return None
    value = message_to_payload(message)
    # Prompt region and record satellites may change when R settles into L;
    # neither grants a worker authority over a provider replay payload.
    proof = {"message_id": value["message_id"], "role": value["role"], "state": value["state"],
             "parts": value["parts"], "replay": value["replay"]}
    return hashlib.sha256(json.dumps(proof, sort_keys=True, ensure_ascii=False,
                                     allow_nan=False, separators=(",", ":")).encode()).hexdigest()


def _compact_replay_value(replay: ReplayEnvelope) -> dict[str, Any]:
    return {"wire_shape": replay.wire_shape.value, "endpoint_id": replay.endpoint_id,
            "model_id": replay.model_id, "payload": thaw_json(replay.payload),
            "source_payload": thaw_json(replay.source_payload) if replay.source_payload is not None else None}


def _compact_digest(replay: ReplayEnvelope) -> str:
    validate_native_window(replay)
    return "compact:" + hashlib.sha256(json.dumps(_compact_replay_value(replay), sort_keys=True,
        ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()).hexdigest()


def _message_proof(message: LLMMessageIR) -> str | None:
    replay = message.replay
    if (replay is not None and NATIVE_WINDOW_KEY in replay.payload and message.role is MessageRole.ASSISTANT
            and message.state is MessageState.COMPLETE and not message.parts
            and message.semantic_kind in {"conversation_continuity", "runtime_context_summary"}):
        # A compact transaction's output becomes a new continuity seed;
        # the Memory owner assigns its ID only when it installs the window.
        return _compact_digest(replay)
    return _replay_digest(message)


class _NativeCredentialFence:
    def resolve(self, _endpoint) -> str | None:
        raise RuntimeError("semantic native broker refused portable credential resolution")

    def refresh(self) -> None:
        # A cold generation fence, never a Python secret-store read.
        pass


class SemanticRequestAuthorizer(Protocol):
    def __call__(self, pack_metadata: Mapping[str, Any], params: Mapping[str, Any], *,
                 run_id: str, attempt_id: str) -> RoleSemanticRequest: ...


@dataclass
class NativeSemanticBroker:
    invoker: ShapeEndpointInvoker
    usage: LLMUsageLedger | NativeUsageLedger = field(default_factory=lambda: LLMUsageLedger(scope="bunshin_manager_semantic"))
    runtime: LLMRuntime | None = None
    authorize: SemanticRequestAuthorizer = field(default=authorize_role_semantic_request, repr=False)
    local_settings: NativeRoleSettingsSnapshot | None = field(default=None, repr=False)
    _replay: dict[str, set[str]] = field(default_factory=dict, init=False, repr=False)
    _requests: dict[str, str] = field(default_factory=dict, init=False, repr=False)
    _seeded: set[str] = field(default_factory=set, init=False, repr=False)
    _proof_count: int = field(default=0, init=False, repr=False)
    _active: dict[str, LLMStreamControl] = field(default_factory=dict, init=False, repr=False)
    _closed: bool = field(default=False, init=False, repr=False)
    _idle: asyncio.Event = field(default_factory=asyncio.Event, init=False, repr=False)
    _closing_usage: dict[str, Any] | None = field(default=None, init=False, repr=False)
    _terminal_usage: dict[str, Any] | None = field(default=None, init=False, repr=False)
    # Scope books are seeded only from the exact Manager-selected restart
    # snapshot. No worker-supplied replay metadata can authorize itself.
    _receipt_limit: int = 32768

    @classmethod
    def from_runtime_root(cls, runtime_root: Path, *, database_path: Path) -> NativeSemanticBroker:
        from pal.core.native_backend import load_native_extension
        from pal.core.runtime_config import RuntimeConfig
        from pal.llm.native_model_invocation import NativeProjectionBridge
        from pal.llm.native_model_service import NativeModelHost
        from pal.bunshin.llm_output_budget import BunshinEndpointResolver
        from pal.llm.transport import DirectEndpointTransport

        extension = load_native_extension()
        data = NativeManagerModelData(extension, database_path)
        capture = data.capture()
        with contextlib.ExitStack() as cleanup:
            settings = data.local_settings(capture)
            cleanup.callback(settings.close)
            host = NativeModelHost(extension)
            cleanup.callback(host.close)
            host.configure_secrets(runtime_root)
            usage = NativeUsageLedger(host, scope="bunshin_manager_transport")
            from pal.llm.response_hooks import ProviderResponseHookRegistry
            hooks = ProviderResponseHookRegistry.native_builtin()
            invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=_NativeCredentialFence().resolve, response_hooks=hooks),
                response_hooks=hooks, native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True),
                native_model_auto=True, native_model_required=True)
            endpoints = BunshinEndpointResolver(repository=data.endpoint_repository, initial_capture=capture.endpoints)
            runtime = LLMRuntime(endpoint_resolver=endpoints, settings_repository=settings,
                endpoint_invoker=invoker, config=RuntimeConfig.load(runtime_root), usage_ledger=usage)
            broker = cls(invoker, usage=usage, runtime=runtime, local_settings=settings,
                authorize=partial(authorize_role_semantic_request, observe_endpoint=data.observe_endpoint))
            cleanup.pop_all()
            return broker

    def health(self) -> dict[str, Any]:
        return {"llm_semantic_request_count": len(self._requests),
                "llm_semantic_active_count": len(self._active),
                "llm_semantic_replay_proof_count": self._proof_count}

    def refresh_endpoints(self) -> dict[str, Any]:
        if self._closed or self.runtime is None:
            raise RuntimeError("native semantic broker has no active endpoint runtime")
        return self.runtime.refresh_llm_endpoints()

    def __post_init__(self) -> None:
        host = self.invoker.native_model_host
        if host is None or not self.invoker.native_direct_projection or not host.secret_store_configured:
            raise RuntimeError("semantic broker requires a direct native model and secret capability")
        if not (host.supports_api_key_access and host.supports_subscription_access):
            raise RuntimeError("semantic broker requires native credential ownership")
        if self.runtime is not None and (self.runtime.endpoint_invoker is not self.invoker
                or self.runtime.usage_ledger is not self.usage or not self.invoker.native_model_required or not host.owns_logical_retry):
            raise RuntimeError("semantic compact runtime must own the same native invoker and usage")
        if isinstance(self.usage, NativeUsageLedger) and not self.usage.belongs_to(host):
            raise RuntimeError("semantic Broker usage ledger belongs to another Model Host")
        if self.local_settings is not None and (self.runtime is None or self.runtime.settings_repository is not self.local_settings):
            raise RuntimeError("semantic Broker local settings owner differs from runtime")
        self.invoker.configure_attempt_sink(self._record_attempt)
        self._idle.set()

    def _record_attempt(self, attempt: LLMAttemptResult) -> bool:
        accepted = self.usage.record_attempt(attempt)
        if accepted and (receipts := _ATTEMPT_RECEIPTS.get()) is not None:
            receipts.append(attempt)
        return accepted

    def has_seeded_scope(self, scope: str) -> bool:
        return scope in self._seeded

    def seed_scope(self, scope: str, messages: Iterable[LLMMessageIR]) -> None:
        if scope in self._seeded:
            raise LLMProxyError("semantic checkpoint scope was already seeded")
        proofs = {proof for message in messages if (proof := _message_proof(message)) is not None}
        accepted = self._replay.setdefault(scope, set())
        new = proofs - accepted
        if self._proof_count + len(new) > self._receipt_limit:
            raise LLMProxyError("semantic replay receipt capacity exhausted")
        accepted.update(new)
        self._proof_count += len(new)
        self._seeded.add(scope)

    def retain_scopes(self, scopes: set[str]) -> None:
        # Active streams retain their scope until their exact join.
        retained = scopes | {self._requests[identity] for identity in self._active}
        for scope in tuple(self._replay):
            if scope not in retained:
                self._proof_count -= len(self._replay.pop(scope))
        self._seeded.intersection_update(retained)
        self._requests = {identity: scope for identity, scope in self._requests.items() if scope in retained}

    def _prepare(self, command: RoleSemanticRequest, request: LLMRequestIR | None = None) -> LLMRequestIR:
        request = command.request if request is None else request
        scope = request.logical_scope_id
        if not scope.startswith("bunshin:") or scope == "pal:resident":
            raise LLMProxyError("unbound semantic broker scope")
        if set(request.metadata) - NATIVE_LOCAL_REQUEST_FIELDS - _ROLE_LOCAL_REQUEST:
            raise LLMProxyError("unsupported semantic broker request metadata")
        accepted = self._replay.get(scope, set())
        messages = []
        for message in request.messages:
            proof = _message_proof(message)
            if proof is not None and proof not in accepted:
                raise LLMProxyError("semantic replay has no Manager-owned receipt")
            metadata = {name: value for name, value in message.metadata.items() if name not in _ROLE_LOCAL_MESSAGE}
            messages.append(replace(message, metadata=metadata))
        metadata = {name: value for name, value in request.metadata.items() if name not in _ROLE_LOCAL_REQUEST}
        # Never let a worker choose another ledger's cache turn or its
        # keepalive claim. Endpoint replay aliases require separate authority.
        metadata["turn_id"] = scope
        metadata["artifact_turn_id"] = scope
        metadata.pop("_pal_replay_compatible_bindings", None)
        metadata.pop("cache_policy_selection", None)
        metadata.pop("cache_policy_snapshot", None)
        metadata.pop("keepalive_compact_epoch", None)
        metadata["preferred_endpoint_id"] = command.endpoint.endpoint_id
        metadata["endpoint_fallback_policy"] = "none"
        return replace(request, messages=tuple(messages), metadata=metadata)

    def _remember(self, scope: str, response: LLMResponseIR) -> None:
        normal = (response.finish_reason in {LLMFinishReason.STOP, LLMFinishReason.TOOL_CALLS}
                  and response.message.state is MessageState.COMPLETE)
        # Strict native recovery has already authenticated the exact final
        # replay fragment even when LENGTH remains (e.g. a committed tool).
        # Never authorize a raw partial response from an unowned fixture.
        certified_length = (self.runtime is not None and response.finish_reason is LLMFinishReason.LENGTH
                            and response.message.native_response_pin is not None and response.native_recovery_binding is None)
        if not (normal or certified_length):
            return
        proof = _replay_digest(response.message)
        if proof is not None:
            self._record_proof(scope, proof)

    def _record_proof(self, scope: str, proof: str) -> None:
        accepted = self._replay.setdefault(scope, set())
        if proof not in accepted:
            if self._proof_count >= self._receipt_limit:
                raise LLMProxyError("semantic replay receipt capacity exhausted", provider_started=True, kind="local_state")
            accepted.add(proof)
            self._proof_count += 1

    def _reserve(self, command: RoleSemanticRequest) -> LLMStreamControl:
        if self._closed:
            raise LLMProxyError("semantic broker is closed")
        if command.request_id in self._requests:
            raise LLMProxyError("semantic RPC request identity already used", kind="request_replay")
        if len(self._requests) >= self._receipt_limit or self._proof_count >= self._receipt_limit:
            raise LLMProxyError("semantic RPC receipt capacity exhausted")
        self._requests[command.request_id] = command.request.logical_scope_id
        control = LLMStreamControl()
        self._idle.clear()
        self._active[command.request_id] = control
        return control

    async def stream(self, command: RoleSemanticRequest) -> AsyncGenerator[dict[str, Any], None]:
        control = self._reserve(command)
        try:
            request = self._prepare(command)
            endpoint = LLMEndpointModel(**command.configured_endpoint.to_payload())
            admission_request = None if command.operation is SemanticOperation.COMPACT_TRANSACTION else request
            if not self.invoker.native_direct_for(endpoint, admission_request):
                raise LLMProxyError("semantic broker native route is not admitted", kind="native_route")
            if command.operation is SemanticOperation.GENERATE:
                receipts: list[LLMAttemptResult] = []
                async with contextlib.aclosing(self._generate(command, endpoint, request, control, receipts)) as updates:
                    async for update in updates:
                        yield update
            else:
                result = await self._auxiliary(command, endpoint, request, control)
                if control.provider_started:
                    yield {"event": "provider_started"}
                yield result
        except LLMProxyError:
            raise
        except Exception as exc:
            raise LLMProxyError.from_transport(exc, control) from exc
        finally:
            self._active.pop(command.request_id, None)
            if not self._active:
                self._idle.set()

    async def _generate(self, command, endpoint, request, control, receipts: list[LLMAttemptResult]) -> AsyncGenerator[dict[str, Any], None]:
        sequence = 0
        provider_announced = False
        terminal: LLMResponseIR | None = None
        # Trusted Manager settings bound retries. A role cannot submit a
        # provider-specific retry limit or resend the same logical request.
        runtime = self.runtime
        owned = runtime is not None
        prepared = None
        if runtime is not None:
            # Count and preparation bind the same native request as Generate.
            # The trusted role cap may exceed the resident output preference,
            # but cannot change the mounted image or go beyond the assignment.
            compile_program = runtime._compile_request_program(endpoint, request, retain_for="generate",
                poll_native=True, stream_control=control, authorized_output_ceiling=command.endpoint.max_output_tokens)
            with contextlib.closing(compile_program):
                while True:
                    try:
                        effect = next(compile_program)
                    except StopIteration as settled:
                        prepared = settled.value
                        break
                    await effect.execute()
            if prepared.compact_required:
                result = runtime._compact_required_result(endpoint, prepared.request)
                yield {"event": "semantic_preflight", "target_input_budget": prepared.target_input_budget,
                       "reserved_output_tokens": result.reserved_output_tokens, "response": response_to_payload(result.response)}
                return
            request = prepared.request
        retry_limit = runtime.endpoint_retry_attempts if runtime is not None and not request.metadata.get("single_compaction_attempt") else 1
        submitted: list[RequestSubmission] = []
        rejected: set[str] = set()
        program = self.invoker.native_update_program(endpoint, request, timeout_seconds=command.timeout_seconds,
            stream_control=control, stream=command.stream, retry_limit=retry_limit,
            generation_input=prepared.generation_input if prepared is not None else None,
            submission_sink=submitted.append if owned else None)
        with contextlib.closing(program):
            while True:
                try:
                    effect = _receive_next(program, receipts)
                except StopIteration:
                    break
                if isinstance(effect, NativePull):
                    await effect.execute()
                    continue
                if isinstance(effect, NativeAttemptRejected):
                    if not owned or control.provider_started or terminal is not None or sequence:
                        raise LLMProxyError("invalid native semantic retry receipt", provider_started=control.provider_started)
                    evidence = effect.failure.evidence
                    usage = None if evidence is None or evidence.usage is None else asdict(evidence.usage)
                    if usage is not None:
                        usage["reported_fields"] = list(usage["reported_fields"])
                        usage["raw_counters"] = [list(item) for item in usage["raw_counters"]]
                    # Never put provider bodies, credentials or raw frame
                    # captures on the role socket.
                    rejected.add(effect.response_id)
                    yield {"event": "semantic_retry", "attempt_id": effect.response_id, "index": effect.index,
                           "delay_ms": effect.delay_ms, "reason_code": effect.reason_code, "usage": usage}
                    continue
                if control.provider_started and not provider_announced:
                    provider_announced = True
                    if owned:
                        if len(submitted) != 1:
                            raise LLMProxyError("native semantic acceptance omitted exact attempt identity", provider_started=True)
                        yield {"event": "provider_started", "attempt_id": submitted[0].request_id}
                    else:
                        yield {"event": "provider_started"}
                if effect.delta_kind is LLMResponseDeltaKind.STATE:
                    if terminal is not None:
                        raise LLMProxyError("duplicate native semantic terminal", provider_started=control.provider_started)
                    terminal = effect.response
                    continue
                if terminal is not None:
                    raise LLMProxyError("semantic update after native terminal", provider_started=control.provider_started)
                # Value serialization is confined to the process boundary.
                yield {"event": "semantic_update", "sequence": sequence, "delta_kind": effect.delta_kind.value,
                       "text_delta": effect.text_delta, "tool_call": part_to_payload(effect.tool_call) if effect.tool_call else None,
                       "item_id": effect.item_id, "item_kind": effect.item_kind.value if effect.item_kind else None,
                       "response": response_to_payload(effect.response)}
                sequence += 1
        # A terminal cannot outrun native stream join/attempt settlement.
        if terminal is None:
            raise LLMProxyError("native semantic stream omitted terminal", provider_started=control.provider_started)
        if runtime is not None and terminal.finish_reason is LLMFinishReason.LENGTH:
            initial = terminal
            recovery = runtime._recover_length_program(endpoint, request, initial,
                allow_discarded_retry=not command.stream, poll_native=True, stream_control=control,
                authorized_output_ceiling=command.endpoint.max_output_tokens)
            with contextlib.closing(recovery):
                while True:
                    try:
                        effect = _receive_next(recovery, receipts)
                    except StopIteration as settled:
                        terminal = settled.value
                        break
                    await effect.execute()
            if command.stream:
                for effect in stream_recovery_updates(initial, terminal):
                    if effect.delta_kind is LLMResponseDeltaKind.STATE:
                        continue
                    yield {"event": "semantic_update", "sequence": sequence, "delta_kind": effect.delta_kind.value,
                           "text_delta": effect.text_delta, "tool_call": part_to_payload(effect.tool_call) if effect.tool_call else None,
                           "item_id": effect.item_id, "item_kind": effect.item_kind.value if effect.item_kind else None,
                           "response": response_to_payload(effect.response)}
                    sequence += 1
        if runtime is not None:
            assert prepared is not None
            # Manager records physical attempts in the native invoker.
            # Transfer detached attempt facts to the worker without raw wire.
            for receipt in receipts:
                if receipt.attempt_id not in rejected and receipt.operation == "generate":
                    yield _attempt_value(receipt)
            runtime._remember_usage(endpoint, request, terminal, prepared.usage_prefix)
        if terminal.finish_reason is not LLMFinishReason.ERROR:
            self._remember(request.logical_scope_id, terminal)
            self.usage.record_success(endpoint_id=endpoint.endpoint_id, model_id=endpoint.model_id,
                                      provider=endpoint.provider, usage=terminal.usage,
                                      provider_response_count=terminal.provider_response_count, usage_accounted=True)
        yield {"event": "semantic_update", "sequence": sequence, "delta_kind": "state", "text_delta": "",
               "tool_call": None, "item_id": "", "item_kind": None, "response": response_to_payload(terminal)}

    async def _auxiliary(self, command, endpoint, request, control) -> dict[str, Any]:
        if command.operation is SemanticOperation.PREFLIGHT:
            if self.runtime is None:
                raise LLMProxyError("semantic preflight owner is not configured")
            program = self.runtime._compile_request_program(endpoint, request, poll_native=True,
                stream_control=control, authorized_output_ceiling=command.endpoint.max_output_tokens)
            with contextlib.closing(program):
                while True:
                    try:
                        effect = next(program)
                    except StopIteration as settled:
                        advice = self.runtime._preflight_advice(settled.value)
                        break
                    await effect.execute()
            return {"event": "semantic_preflight_advice", "advice": asdict(advice)}
        if command.operation is SemanticOperation.COMPACT_TRANSACTION:
            if self.runtime is None:
                raise LLMProxyError("semantic compact transaction owner is not configured")
            successor = self._prepare(command, command.successor) if command.successor is not None else None
            replay, count, usage = await self.runtime.acompact_native(request, next_request=successor,
                timeout_seconds=command.timeout_seconds, stream_control=control)
            if replay.endpoint_id != command.endpoint.endpoint_id or replay.model_id != command.endpoint.model_id:
                raise LLMProxyError("native compact transaction changed bound endpoint", provider_started=control.provider_started)
            self._record_proof(request.logical_scope_id, _compact_digest(replay))
            return {"event": "semantic_compact_transaction", "replay": _compact_replay_value(replay),
                    "input_tokens": count, "usage": thaw_json(usage)}
        if command.operation is SemanticOperation.COMPACT and self.runtime is not None:
            raise LLMProxyError("complete compact transaction is required")
        program = self.invoker.native_auxiliary_program(endpoint, request,
            kind=NativeAuxKind.COUNT if command.operation is SemanticOperation.COUNT else NativeAuxKind.COMPACT,
            mode=NativeCountMode.COMPACT_SOURCE if command.compact_source else NativeCountMode.GENERATION,
            target=command.compact_target, timeout_seconds=command.timeout_seconds, stream_control=control, poll_native=True)
        with contextlib.closing(program):
            while True:
                try:
                    effect = next(program)
                except StopIteration as result:
                    value = result.value
                    break
                await effect.execute()
        if command.operation is SemanticOperation.COUNT and isinstance(value, NativeCounted):
            return {"event": "semantic_count", "input_tokens": value.input_tokens}
        if command.operation is SemanticOperation.COMPACT and isinstance(value, NativeCompactionProposal):
            return {"event": "semantic_compact", "output": thaw_json(value.output),
                    "usage": thaw_json(value.usage), "diagnostics": thaw_json(value.diagnostics)}
        raise LLMProxyError("native semantic auxiliary omitted its typed result")

    async def aclose(self) -> None:
        self._closed = True
        for control in tuple(self._active.values()):
            control.cancel("semantic_broker_close")
        await self._idle.wait()
        self.close()

    def close(self) -> None:
        self._closed = True
        if self._active:
            for control in self._active.values():
                control.cancel("semantic_broker_close")
            raise RuntimeError("semantic broker must join its active operations before close")
        if self._terminal_usage is not None:
            return
        # The physical operations have joined. Preserve only their final
        # detached observation for status while the IPC endpoints drain.
        if isinstance(self.usage, NativeUsageLedger) and self._closing_usage is None:
            self._closing_usage = self.usage.snapshot()
        if self.runtime is not None:
            self.runtime.close()
        else:
            self.invoker.close()
        if self.local_settings is not None:
            self.local_settings.close()
        self._terminal_usage = self._closing_usage
        self._closing_usage = None
        self._replay.clear()
        self._requests.clear()
        self._seeded.clear()
        self._proof_count = 0

    def terminal_usage_snapshot(self) -> dict[str, Any]:
        if self._terminal_usage is None:
            raise RuntimeError("native semantic Broker has no joined usage snapshot")
        return deepcopy(self._terminal_usage)
