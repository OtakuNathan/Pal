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
from collections.abc import AsyncGenerator, Iterable
from dataclasses import dataclass, field, replace
from typing import Any

from pal.bunshin.llm_admission import RoleSemanticRequest, SemanticOperation
from pal.bunshin.llm_proxy import LLMProxyError
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import LLMFinishReason, LLMMessageIR, LLMRequestIR, LLMResponseDeltaKind, LLMResponseIR, MessageState
from pal.llm.models import LLMEndpointModel
from pal.llm.native_model_invocation import NativePull
from pal.llm.native_model_service import NativeAuxKind, NativeCompactionProposal, NativeCountMode, NativeCounted
from pal.llm.request_contracts import NATIVE_LOCAL_REQUEST_FIELDS
from pal.llm.serde import message_to_payload, part_to_payload, response_to_payload
from pal.llm.transport_contracts import LLMStreamControl
from pal.llm.usage import LLMUsageLedger
from pal.shared.json_values import thaw_json


_ROLE_LOCAL_REQUEST = frozenset({"bunshin_run_id", "max_output_tokens_source", "prompt_observation_tag"})
_ROLE_LOCAL_MESSAGE = frozenset({"_pal_input_id", "recovery_of", "retry_note"})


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


@dataclass
class NativeSemanticBroker:
    invoker: ShapeEndpointInvoker
    usage: LLMUsageLedger = field(default_factory=lambda: LLMUsageLedger(scope="bunshin_manager_semantic"))
    _replay: dict[str, set[str]] = field(default_factory=dict, init=False, repr=False)
    _requests: dict[str, str] = field(default_factory=dict, init=False, repr=False)
    _seeded: set[str] = field(default_factory=set, init=False, repr=False)
    _proof_count: int = field(default=0, init=False, repr=False)
    _active: dict[str, LLMStreamControl] = field(default_factory=dict, init=False, repr=False)
    _closed: bool = field(default=False, init=False, repr=False)
    _idle: asyncio.Event = field(default_factory=asyncio.Event, init=False, repr=False)
    # Scope books are seeded only from the exact Manager-selected restart
    # snapshot. No worker-supplied replay metadata can authorize itself.
    _receipt_limit: int = 32768

    def __post_init__(self) -> None:
        host = self.invoker.native_model_host
        if host is None or not self.invoker.native_direct_projection or not host.secret_store_configured:
            raise RuntimeError("semantic broker requires a direct native model and secret capability")
        if not (host.supports_api_key_access and host.supports_subscription_access):
            raise RuntimeError("semantic broker requires native credential ownership")
        self.invoker.configure_attempt_sink(self.usage.record_attempt)
        self._idle.set()

    def has_seeded_scope(self, scope: str) -> bool:
        return scope in self._seeded

    def seed_scope(self, scope: str, messages: Iterable[LLMMessageIR]) -> None:
        if scope in self._seeded:
            raise LLMProxyError("semantic checkpoint scope was already seeded")
        proofs = {proof for message in messages if (proof := _replay_digest(message)) is not None}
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

    def _prepare(self, command: RoleSemanticRequest) -> LLMRequestIR:
        request = command.request
        scope = request.logical_scope_id
        if not scope.startswith("bunshin:") or scope == "pal:resident":
            raise LLMProxyError("unbound semantic broker scope")
        if set(request.metadata) - NATIVE_LOCAL_REQUEST_FIELDS - _ROLE_LOCAL_REQUEST:
            raise LLMProxyError("unsupported semantic broker request metadata")
        accepted = self._replay.get(scope, set())
        messages = []
        for message in request.messages:
            proof = _replay_digest(message)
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
        return replace(request, messages=tuple(messages), metadata=metadata)

    def _remember(self, scope: str, response: LLMResponseIR) -> None:
        if response.finish_reason not in {LLMFinishReason.STOP, LLMFinishReason.TOOL_CALLS} or response.message.state is not MessageState.COMPLETE:
            return
        proof = _replay_digest(response.message)
        if proof is not None:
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
            if not self.invoker.native_direct_for(endpoint, request):
                raise LLMProxyError("semantic broker native route is not admitted", kind="native_route")
            if command.operation is SemanticOperation.GENERATE:
                async with contextlib.aclosing(self._generate(command, endpoint, request, control)) as updates:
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

    async def _generate(self, command, endpoint, request, control) -> AsyncGenerator[dict[str, Any], None]:
        sequence = 0
        provider_announced = False
        terminal: LLMResponseIR | None = None
        program = self.invoker.native_update_program(endpoint, request, timeout_seconds=command.timeout_seconds,
            stream_control=control, stream=command.stream)
        with contextlib.closing(program):
            for effect in program:
                if isinstance(effect, NativePull):
                    await effect.execute()
                    continue
                if control.provider_started and not provider_announced:
                    provider_announced = True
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
        if terminal.finish_reason is not LLMFinishReason.ERROR:
            self._remember(request.logical_scope_id, terminal)
            self.usage.record_success(endpoint_id=endpoint.endpoint_id, model_id=endpoint.model_id,
                                      provider=endpoint.provider, usage=terminal.usage,
                                      provider_response_count=terminal.provider_response_count, usage_accounted=True)
        yield {"event": "semantic_update", "sequence": sequence, "delta_kind": "state", "text_delta": "",
               "tool_call": None, "item_id": "", "item_kind": None, "response": response_to_payload(terminal)}

    async def _auxiliary(self, command, endpoint, request, control) -> dict[str, Any]:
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
        self.invoker.close()
        self._replay.clear()
        self._requests.clear()
        self._seeded.clear()
        self._proof_count = 0
