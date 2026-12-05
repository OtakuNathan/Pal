"""Semantic invocation and optional endpoint lifecycle contracts.

Every invoker returns accepted IR. Raw protocol adaptation belongs below this
boundary, before semantic decoding; Runtime never reinterprets its output.
"""
from __future__ import annotations

from collections.abc import Callable, Iterable, Iterator
from typing import Any, Protocol, runtime_checkable

from pal.llm.attempts import LLMAttemptResult
from pal.llm.contracts import LLMPreflightAdvice
from pal.llm.ir import LLMRequestIR, LLMResponseIR, LLMResponseUpdate, ReplayEnvelope
from pal.llm.models import LLMEndpointModel
from pal.llm.model_hooks import ModelHookRegistry
from pal.llm.request_contracts import RequestSubmission
from pal.llm.response_hooks import ProviderResponseHookRegistry
from pal.llm.shapes.base import EncodedRequest
from pal.llm.transport_contracts import LLMStreamControl


class LLMEndpointInvokerPort(Protocol):
    def invoke(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
        stream: bool = False, timeout_seconds: float = 600.0,
    ) -> tuple[LLMResponseIR, tuple[LLMResponseUpdate, ...]]: ...

    def invoke_updates(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
        timeout_seconds: float = 600.0, stream_control: LLMStreamControl | None = None,
    ) -> Iterator[LLMResponseUpdate]: ...


@runtime_checkable
class ManagedEndpointInvokerPort(LLMEndpointInvokerPort, Protocol):
    """Endpoint-bound invocation with lifecycle, receipts and attempt accounting."""

    @property
    def response_hooks(self) -> ProviderResponseHookRegistry: ...

    def configure_response_hooks(self, registry: ProviderResponseHookRegistry) -> None: ...

    def configure_attempt_sink(self, sink: Callable[[LLMAttemptResult], Any]) -> None: ...

    def prepare_endpoints(self, endpoints: Iterable[LLMEndpointModel]) -> None: ...

    def resume_subscription(self, endpoint: LLMEndpointModel) -> None: ...

    def invoke(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
        stream: bool = False, timeout_seconds: float = 600.0,
        projection: EncodedRequest | None = None,
        submission_sink: Callable[[RequestSubmission], None] | None = None,
    ) -> tuple[LLMResponseIR, tuple[LLMResponseUpdate, ...]]: ...

    def invoke_updates(
        self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
        timeout_seconds: float = 600.0, stream_control: LLMStreamControl | None = None,
        projection: EncodedRequest | None = None,
        submission_sink: Callable[[RequestSubmission], None] | None = None,
    ) -> Iterator[LLMResponseUpdate]: ...


@runtime_checkable
class ModelAdapterInvokerPort(Protocol):
    def configure_model_hooks(self, registry: "ModelHookRegistry") -> None: ...
    def encode_request(self, endpoint: LLMEndpointModel, request: LLMRequestIR) -> EncodedRequest: ...
    def encode_compact_request(self, endpoint: LLMEndpointModel, request: LLMRequestIR, encoded: EncodedRequest) -> EncodedRequest: ...
    def invoke_operation(
        self, endpoint: LLMEndpointModel, payload: dict[str, Any], *, operation: str,
        extra_body: dict[str, Any] | None = None,
        timeout_seconds: float = 180.0, stream_control: LLMStreamControl | None = None,
    ) -> dict[str, Any]: ...


@runtime_checkable
class CacheTurnInvokerPort(Protocol):
    """Cold retirement boundary for an invoker-owned cache turn."""
    def end_prompt_cache_turn(self, turn_id: str) -> None: ...


@runtime_checkable
class KeepaliveInvokerPort(Protocol):
    def keepalive_snapshot(self, endpoint: LLMEndpointModel) -> dict[str, Any]: ...
    def clear_keepalive(self) -> None: ...
    def claim_keepalive_compact(self, endpoint: LLMEndpointModel, epoch: str) -> bool: ...
    def keepalive_compact_valid(self, endpoint: LLMEndpointModel, epoch: str) -> bool: ...
    def invoke_keepalive(self, endpoint: LLMEndpointModel, epoch: str, control: LLMStreamControl) -> bool: ...


@runtime_checkable
class SemanticRequestInvokerPort(Protocol):
    """Process-bound invoker accepting semantic requests, never provider wire."""
    def count_request(self, endpoint: LLMEndpointModel, request: LLMRequestIR, *, compact_source: bool = False,
                      timeout_seconds: float = 180.0, stream_control: LLMStreamControl | None = None) -> int: ...

@runtime_checkable
class SemanticRetryInvokerPort(Protocol):
    """The remote native owner has sole logical retry authority."""
    @property
    def owns_logical_retry(self) -> bool: ...


@runtime_checkable
class SemanticGenerationInvokerPort(Protocol):
    """The remote native owner compiles, admits and recovers the logical generation."""
    @property
    def owns_logical_generation(self) -> bool: ...
    def preflight_request(self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
                          timeout_seconds: float = 180.0, stream_control: LLMStreamControl | None = None) -> LLMPreflightAdvice: ...


@runtime_checkable
class SemanticCompactInvokerPort(Protocol):
    def compact_transaction(self, endpoint: LLMEndpointModel, request: LLMRequestIR, *,
                            next_request: LLMRequestIR | None = None, timeout_seconds: float = 180.0,
                            stream_control: LLMStreamControl | None = None) -> tuple[ReplayEnvelope, int, dict[str, Any]]: ...
