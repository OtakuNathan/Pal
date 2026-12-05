"""Role-side semantic RPC facade. It owns no provider codec or credentials."""
from __future__ import annotations

import os
from collections.abc import Callable, Iterable, Iterator, Mapping
from dataclasses import dataclass, field
from pathlib import Path
from threading import RLock
from typing import Any
from uuid import uuid4

from pal.bunshin.ipc import BunshinManagerClient, BunshinRoleGatewayClient, LLM_SEMANTIC_STREAM_METHOD, ROLE_GATEWAY_TOKEN_ENV
from pal.foundation.fd_lease import FdCloseOutcome, FdLease
from pal.foundation.sidecar import SidecarRpcError
from pal.llm.attempts import LLMAttemptResult
from pal.llm.contracts import LLMGenerationResult, LLMPreflightAdvice
from pal.llm.endpoint_spec import endpoint_spec_fingerprint
from pal.llm.ir import LLMFinishReason, LLMRequestIR, LLMResponseDeltaKind, LLMResponseIR, LLMResponseUpdate, LLMUsageIR, ReplayEnvelope, WireShape
from pal.llm.models import LLMEndpointModel
from pal.llm.request_contracts import RequestSubmission
from pal.llm.response_hooks import ProviderResponseHookRegistry
from pal.llm.response_evidence import NativeProviderEvidence
from pal.llm.native_retry import retry_reason
from pal.llm.serde import part_from_payload, request_to_payload, response_from_payload
from pal.llm.shapes.base import EncodedRequest
from pal.llm.transport_contracts import LLMEndpointSpecStaleError, LLMHTTPTransportError, LLMProviderStartedError, LLMStreamControl, LLMTransportError
from pal.shared.tool_protocol import ToolCallIR


@dataclass
class _SemanticStream:
    stream: Any = None

    def close(self) -> FdCloseOutcome:
        if self.stream is not None:
            self.stream.close()
        return FdCloseOutcome.detached()

    def interrupt(self, _reason: str) -> None:
        if self.stream is not None:
            self.stream.interrupt()

    def open(self, client, parameters):
        if self.stream is not None:
            raise RuntimeError("semantic broker stream already opened")
        self.stream = client.stream_sync(LLM_SEMANTIC_STREAM_METHOD, parameters)

    def next(self):
        if self.stream is None:
            raise RuntimeError("semantic broker stream not opened")
        return next(self.stream)


@dataclass(frozen=True, slots=True)
class SemanticCompactResult:
    output: tuple[Mapping[str, Any], ...]
    usage: Mapping[str, Any]
    diagnostics: Mapping[str, Any]


@dataclass
class ManagerSemanticInvoker:
    runtime_root: Path
    run_id: str
    response_hooks: ProviderResponseHookRegistry = field(default_factory=ProviderResponseHookRegistry.native_builtin)
    _attempt_sink: Callable[[LLMAttemptResult], Any] | None = field(default=None, init=False, repr=False)
    _controls: dict[str, LLMStreamControl] = field(default_factory=dict, init=False, repr=False)
    _lock: RLock = field(default_factory=RLock, init=False, repr=False)
    _closed: bool = field(default=False, init=False, repr=False)

    @property
    def owns_logical_retry(self) -> bool:
        return True  # native v3 Manager, not a provider-frame client

    @property
    def owns_logical_generation(self) -> bool:
        return True  # semantic requests enter the Manager's retained native service

    def _client(self, timeout: float):
        token = str(os.environ.get(ROLE_GATEWAY_TOKEN_ENV) or "").strip()
        if token:
            return BunshinRoleGatewayClient(self.runtime_root, token, request_timeout_seconds=timeout)
        if os.environ.get("PAL_BUNSHIN_SANDBOXED") == "1":
            raise LLMTransportError("sandboxed role has no assignment-scoped gateway token")
        return BunshinManagerClient(self.runtime_root, request_timeout_seconds=timeout)

    def configure_response_hooks(self, registry: ProviderResponseHookRegistry) -> None:
        # Introspection compatibility only. The Manager owns actual hooks.
        self.response_hooks = registry.native_only()

    def configure_attempt_sink(self, sink: Callable[[LLMAttemptResult], Any]) -> None:
        self._attempt_sink = sink

    def prepare_endpoints(self, _endpoints: Iterable[LLMEndpointModel]) -> None:
        pass

    def resume_subscription(self, _endpoint: LLMEndpointModel) -> None:
        raise PermissionError("role cannot resume a host subscription")

    def refresh_credentials(self) -> bool:
        return False

    def close(self) -> None:
        with self._lock:
            self._closed = True
            controls = tuple(self._controls.values())
        for control in controls:
            control.cancel("semantic_invoker_close")

    def _events(self, endpoint, request, *, operation, stream, timeout, control, request_id, **options):
        parameters = {
            "run_id": self.run_id, "request_id": request_id, "endpoint_id": str(endpoint.endpoint_id),
            "endpoint_spec_fingerprint": endpoint_spec_fingerprint(endpoint), "wire_shape": str(endpoint.wire_shape),
            "operation": operation, "stream": stream, "timeout_seconds": float(timeout),
            "request": request_to_payload(request), **options,
        }
        resource = _SemanticStream()
        owner = FdLease(resource_kind="llm.semantic_broker", _resource=resource,
                        closer_sync=lambda value: value.close(), hard_closer_sync=lambda value: value.close())
        capability = owner.acquire(operation_id=request_id, interrupt=lambda value, reason: value.interrupt(reason))
        bound = False
        try:
            with self._lock:
                if self._closed:
                    raise LLMTransportError("semantic invoker is closed")
                self._controls[request_id] = control
            control.bind(capability)
            bound = True
            control.raise_if_cancelled()
            capability.call_sync(lambda value: value.open(self._client(timeout), parameters))
            while True:
                try:
                    event = capability.call_sync(lambda value: value.next())
                except StopIteration:
                    break
                control.raise_if_cancelled()
                if not isinstance(event, Mapping):
                    raise LLMTransportError("malformed semantic broker event")
                if event.get("event") == "provider_started":
                    if control.provider_started:
                        raise LLMTransportError("duplicate semantic provider acceptance")
                    control.mark_provider_started()
                elif control.provider_started:
                    control.touch_network()
                elif event.get("event") == "semantic_update":
                    raise LLMTransportError("semantic generation update omitted provider admission")
                yield event
            control.raise_if_cancelled()
        except SidecarRpcError as exc:
            control.raise_if_cancelled()
            evidence = dict(exc.payload or {})
            started = control.provider_started or bool(evidence.get("provider_started"))
            if started:
                control.mark_provider_started()
            failure = evidence.get("chatgpt_failure")
            if isinstance(failure, Mapping):
                from pal.llm.chatgpt import ChatGPTError
                raise ChatGPTError.from_dict(failure) from None
            if exc.kind == "endpoint_spec_stale" and not started:
                raise LLMEndpointSpecStaleError(str(exc)) from exc
            if exc.kind == "credential" and not started:
                from pal.llm.credentials import LLMCredentialUnavailableError
                raise LLMCredentialUnavailableError("semantic model credential unavailable") from exc
            native = evidence.get("native_failure")
            native_error = None
            if isinstance(native, Mapping):
                from pal.llm.native_model_service import FailureKind, NativeFailure, NativeModelError, SubmissionExtent
                native_error = NativeModelError(NativeFailure(FailureKind(native["kind"]), SubmissionExtent(native["extent"]),
                    "semantic native broker failure", http_status=native.get("http_status"), ir_error=native.get("ir_error")))
            http = evidence.get("http_failure")
            if isinstance(http, Mapping) and type(http.get("status")) is int:
                failure = LLMHTTPTransportError({"error": dict(http.get("error") or {})},
                    status=http["status"], request_id=str(http.get("request_id") or ""))
                failure.args = (f"semantic native provider HTTP {http['status']}",)
                failure.__cause__ = native_error or exc
                if started:
                    raise LLMProviderStartedError(str(failure)) from failure
                raise failure
            if started:
                raise LLMProviderStartedError(str(exc)) from (native_error or exc)
            if native_error is not None:
                raise native_error from exc
            if exc.kind == "native_route":
                from pal.llm.native_model_service import FailureKind, NativeFailure, NativeModelError, SubmissionExtent
                raise NativeModelError(NativeFailure(FailureKind.UNSUPPORTED, SubmissionExtent.NOT_SUBMITTED,
                    "semantic native route refused")) from exc
            raise LLMTransportError(str(exc)) from exc
        finally:
            try:
                capability.release_sync(reuse=False)
            finally:
                if bound:
                    control.unbind(capability)
                with self._lock:
                    self._controls.pop(request_id, None)

    def _updates(self, endpoint, request, *, stream, timeout, control, projection, submission_sink):
        if projection is not None:
            raise LLMTransportError("semantic RPC does not accept provider projections")
        request_id = "llm_" + uuid4().hex
        sequence = 0
        terminal = None
        retry_origin = ""
        retry_index = 0
        accepted_id = ""
        observed_attempts: set[str] = set()
        events = self._events(endpoint, request, operation="generate", stream=stream, timeout=timeout,
                              control=control, request_id=request_id)
        try:
            for event in events:
                if event.get("event") == "semantic_retry":
                    identity, index, delay, reason = (event.get("attempt_id"), event.get("index"), event.get("delay_ms"), event.get("reason_code"))
                    if (set(event) != {"event", "attempt_id", "index", "delay_ms", "reason_code", "usage"}
                            or control.provider_started or terminal is not None or sequence
                            or type(identity) is not str or not 1 <= len(identity) <= 128
                            or any(not (char.isascii() and (char.isalnum() or char in "_-")) for char in identity)
                            or type(index) is not int or index != retry_index
                            or type(delay) is not int or not 500 <= delay <= 40000
                            or type(reason) is not int or not 0 <= reason <= 16):
                        raise LLMTransportError("invalid semantic retry attempt receipt")
                    if not retry_origin:
                        retry_origin = identity
                    elif identity != f"{retry_origin}-retry-{index}":
                        raise LLMTransportError("semantic retry attempt identity changed")
                    usage = (LLMUsageIR() if event["usage"] is None else
                             NativeProviderEvidence.read({"usage": event["usage"]}).usage)
                    if usage is None:
                        raise LLMTransportError("invalid semantic retry usage")
                    if self._attempt_sink is not None:
                        self._attempt_sink(LLMAttemptResult(identity, str(endpoint.endpoint_id), str(endpoint.model_id),
                                                           str(endpoint.provider), "failed", usage, error_type=retry_reason(reason)))
                    retry_index += 1
                    continue
                if event.get("event") == "provider_started":
                    identity = event.get("attempt_id", request_id)
                    if (not isinstance(identity, str) or not identity
                            or retry_origin and identity != f"{retry_origin}-retry-{retry_index}"):
                        raise LLMTransportError("semantic provider acceptance has wrong attempt identity")
                    accepted_id = identity
                    if submission_sink is not None:
                        submission_sink(RequestSubmission(identity, str(endpoint.endpoint_id), str(endpoint.model_id), request.message_ids()))
                    continue
                if event.get("event") == "semantic_preflight":
                    if (set(event) != {"event", "target_input_budget", "reserved_output_tokens", "response"}
                            or terminal is not None or control.provider_started or sequence or retry_index
                            or not isinstance(event["response"], Mapping)
                            or type(event["target_input_budget"]) is not int or event["target_input_budget"] <= 0
                            or type(event["reserved_output_tokens"]) is not int or event["reserved_output_tokens"] <= 0):
                        raise LLMTransportError("invalid semantic compact advice")
                    response = response_from_payload(event["response"])
                    if response.finish_reason is not LLMFinishReason.COMPACT_REQUIRED or response.attempt_ids:
                        raise LLMTransportError("semantic compact advice contains provider settlement")
                    terminal = LLMResponseUpdate(response, LLMResponseDeltaKind.STATE, completion=LLMGenerationResult(
                        response=response, target_input_budget=event["target_input_budget"], reserved_output_tokens=event["reserved_output_tokens"],
                        preferred_endpoint_id=str(endpoint.endpoint_id), preferred_model_id=str(endpoint.model_id)))
                    continue
                if event.get("event") == "semantic_attempt":
                    keys = {"event", "attempt_id", "status", "usage", "provider_generation_id", "returned_model",
                            "actual_provider", "service_tier", "error_type"}
                    identity = event.get("attempt_id")
                    if (set(event) != keys or terminal is not None or not accepted_id or type(identity) is not str
                            or not 1 <= len(identity) <= 128 or identity in observed_attempts
                            or any(not (char.isascii() and (char.isalnum() or char in "_-")) for char in identity)
                            or (not observed_attempts and identity != accepted_id)
                            or event["status"] not in {"success", "failed"}
                            or any(type(event[key]) is not str for key in keys - {"event", "usage"})):
                        raise LLMTransportError("invalid semantic physical attempt receipt")
                    usage = NativeProviderEvidence.read({"usage": event["usage"]}).usage
                    if usage is None:
                        raise LLMTransportError("semantic physical attempt omitted usage facts")
                    observed_attempts.add(identity)
                    if self._attempt_sink is not None:
                        self._attempt_sink(LLMAttemptResult(identity, str(endpoint.endpoint_id), str(endpoint.model_id),
                            str(endpoint.provider), event["status"], usage, provider_generation_id=event["provider_generation_id"],
                            returned_model=event["returned_model"], actual_provider=event["actual_provider"],
                            service_tier=event["service_tier"], error_type=event["error_type"]))
                    continue
                if (terminal is not None or event.get("event") != "semantic_update"
                        or type(event.get("sequence")) is not int or event["sequence"] != sequence):
                    raise LLMTransportError("invalid semantic broker update sequence")
                payload = event.get("response")
                if not isinstance(payload, Mapping):
                    raise LLMTransportError("invalid semantic broker response")
                response = response_from_payload(payload)
                call = part_from_payload(event["tool_call"]) if event.get("tool_call") is not None else None
                if call is not None and not isinstance(call, ToolCallIR):
                    raise LLMTransportError("semantic broker tool receipt is not a call")
                update = LLMResponseUpdate(response, LLMResponseDeltaKind(event["delta_kind"]),
                    text_delta=str(event.get("text_delta") or ""), tool_call=call,
                    item_id=str(event.get("item_id") or ""), item_kind=event.get("item_kind"))
                sequence += 1
                if update.delta_kind is LLMResponseDeltaKind.STATE:
                    terminal = update
                else:
                    yield update
            if terminal is None:
                raise LLMTransportError("semantic broker omitted terminal response")
            response = terminal.response
            if observed_attempts and not set(response.attempt_ids).issubset(observed_attempts):
                raise LLMTransportError("semantic terminal attempt identities do not match receipts")
            if self._attempt_sink is not None and response.attempt_ids and not observed_attempts:
                self._attempt_sink(LLMAttemptResult(
                    attempt_id=response.attempt_ids[-1], endpoint_id=str(endpoint.endpoint_id), model_id=str(endpoint.model_id),
                    provider=str(endpoint.provider), status="failed" if response.finish_reason is LLMFinishReason.ERROR else "success",
                    usage=response.usage, provider_generation_id=response.provider_generation_id, returned_model=response.returned_model,
                    actual_provider=response.actual_provider, service_tier=response.service_tier))
            yield terminal
        finally:
            events.close()

    def invoke(self, endpoint: LLMEndpointModel, request: LLMRequestIR, *, stream: bool = False,
               timeout_seconds: float = 600.0, projection: EncodedRequest | None = None,
               submission_sink: Callable[[RequestSubmission], None] | None = None) -> tuple[LLMResponseIR, tuple[LLMResponseUpdate, ...]]:
        updates = tuple(self._updates(endpoint, request, stream=stream, timeout=timeout_seconds,
                                      control=LLMStreamControl(), projection=projection, submission_sink=submission_sink))
        return updates[-1].response, updates

    def invoke_updates(self, endpoint: LLMEndpointModel, request: LLMRequestIR, *, timeout_seconds: float = 600.0,
                       stream_control: LLMStreamControl | None = None, projection: EncodedRequest | None = None,
                       submission_sink: Callable[[RequestSubmission], None] | None = None) -> Iterator[LLMResponseUpdate]:
        yield from self._updates(endpoint, request, stream=bool(endpoint.supports_streaming), timeout=timeout_seconds,
            control=stream_control or LLMStreamControl(), projection=projection, submission_sink=submission_sink)

    def _auxiliary(self, endpoint, request, operation, *, stream_control, timeout_seconds, **options):
        events = self._events(endpoint, request, operation=operation, stream=False, timeout=timeout_seconds,
            control=stream_control or LLMStreamControl(), request_id="llm_" + uuid4().hex, **options)
        try:
            receipt = None
            for event in events:
                if event.get("event") == "provider_started":
                    continue
                if receipt is not None:
                    raise LLMTransportError("duplicate semantic auxiliary receipt")
                receipt = event
            if receipt is None:
                raise LLMTransportError("semantic auxiliary omitted receipt")
            return receipt
        finally:
            events.close()

    def preflight_request(self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
                          timeout_seconds: float = 180.0, stream_control: LLMStreamControl | None = None) -> LLMPreflightAdvice:
        receipt = self._auxiliary(endpoint, request, "preflight", timeout_seconds=timeout_seconds, stream_control=stream_control)
        advice = receipt.get("advice")
        if (set(receipt) != {"event", "advice"} or receipt["event"] != "semantic_preflight_advice"
                or not isinstance(advice, Mapping)
                or set(advice) != {"status", "active_model", "fallback_chain", "target_input_budget", "reserved_output_tokens", "breakdown"}
                or advice["status"] not in {"ready", "compact_required"} or advice["active_model"] != endpoint.model_id
                or advice["fallback_chain"] != [] or type(advice["target_input_budget"]) is not int or advice["target_input_budget"] < 0
                or type(advice["reserved_output_tokens"]) is not int or advice["reserved_output_tokens"] <= 0
                or not isinstance(advice["breakdown"], Mapping)
                or any(type(value) not in {str, int, bool, type(None)} for value in advice["breakdown"].values())):
            raise LLMTransportError("invalid semantic preflight receipt")
        return LLMPreflightAdvice(status=advice["status"], active_model=advice["active_model"],
            target_input_budget=advice["target_input_budget"], reserved_output_tokens=advice["reserved_output_tokens"],
            breakdown=dict(advice["breakdown"]))

    def count_request(self, endpoint: LLMEndpointModel, request: LLMRequestIR, *, compact_source: bool = False,
                      timeout_seconds: float = 180.0, stream_control: LLMStreamControl | None = None) -> int:
        receipt = self._auxiliary(endpoint, request, "input_tokens", compact_source=compact_source,
                                  timeout_seconds=timeout_seconds, stream_control=stream_control)
        count = receipt.get("input_tokens")
        if receipt.get("event") != "semantic_count" or type(count) is not int or count < 0:
            raise LLMTransportError("invalid semantic count receipt")
        return count

    def compact_request(self, endpoint: LLMEndpointModel, request: LLMRequestIR, *, target: int,
                        timeout_seconds: float = 180.0, stream_control: LLMStreamControl | None = None) -> SemanticCompactResult:
        receipt = self._auxiliary(endpoint, request, "compact", compact_target=target,
                                  timeout_seconds=timeout_seconds, stream_control=stream_control)
        output, usage, diagnostics = receipt.get("output"), receipt.get("usage"), receipt.get("diagnostics")
        if (receipt.get("event") != "semantic_compact" or not isinstance(output, list)
                or not all(isinstance(item, Mapping) for item in output)
                or not isinstance(usage, Mapping) or not isinstance(diagnostics, Mapping)):
            raise LLMTransportError("invalid semantic compact receipt")
        return SemanticCompactResult(tuple(output), usage, diagnostics)


    def compact_transaction(self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
                            next_request: LLMRequestIR | None = None, timeout_seconds: float = 180.0,
                            stream_control: LLMStreamControl | None = None) -> tuple[ReplayEnvelope, int, dict[str, Any]]:
        receipt = self._auxiliary(endpoint, request, "compact_transaction",
            successor=request_to_payload(next_request) if next_request is not None else None,
            timeout_seconds=timeout_seconds, stream_control=stream_control)
        replay, count, usage = receipt.get("replay"), receipt.get("input_tokens"), receipt.get("usage")
        if (receipt.get("event") != "semantic_compact_transaction" or not isinstance(replay, Mapping)
                or type(count) is not int or count < 0 or not isinstance(usage, Mapping)):
            raise LLMTransportError("invalid semantic compact transaction receipt")
        value = ReplayEnvelope(WireShape(replay["wire_shape"]), replay["endpoint_id"], replay["model_id"],
                               replay["payload"], source_payload=replay.get("source_payload"))
        from pal.llm.compaction import validate_native_window
        if not value.matches(wire_shape=WireShape(endpoint.wire_shape), endpoint_id=endpoint.endpoint_id, model_id=endpoint.model_id):
            raise LLMTransportError("semantic compact transaction changed endpoint")
        validate_native_window(value)
        return value, count, dict(usage)
