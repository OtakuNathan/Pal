"""Independent portable oracle and value contract for semantic RPC admission."""
from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass
from enum import StrEnum
from typing import Any, Protocol

from tests.legacy_host.role.llm_proxy import LLMProxyError
from pal.llm.context_budget import counting_shape
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.ir import LLMRequestIR
from pal.llm.model_adapter import supports_native_compaction


_LLM_TRANSPORT_MAX_TIMEOUT_SECONDS = 3900.0


def bounded_transport_timeout(value: Any) -> float:
    try:
        parsed = float(value)
    except (TypeError, ValueError) as exc:
        raise LLMProxyError("LLM transport timeout must be numeric") from exc
    if not math.isfinite(parsed) or parsed <= 0 or parsed > _LLM_TRANSPORT_MAX_TIMEOUT_SECONDS:
        raise LLMProxyError("LLM transport timeout must be within " f"(0, {_LLM_TRANSPORT_MAX_TIMEOUT_SECONDS:g}]")
    return parsed


class SemanticOperation(StrEnum):
    GENERATE = "generate"
    PREFLIGHT = "preflight"
    COUNT = "input_tokens"
    COMPACT = "compact"
    COMPACT_TRANSACTION = "compact_transaction"


@dataclass(frozen=True, slots=True)
class SemanticOptions:
    request_id: str
    operation: SemanticOperation
    stream: bool
    compact_source: bool
    target: int


class SemanticRequestPolicy(Protocol):
    def envelope(self, params: Mapping[str, Any], *, run_id: str, attempt_id: str) -> None: ...
    def options(self, params: Mapping[str, Any]) -> SemanticOptions: ...
    def auxiliary(self, options: SemanticOptions, endpoint: LLMEndpointSpec) -> None: ...
    def body(self, request: LLMRequestIR, endpoint: LLMEndpointSpec) -> None: ...
    def successor(self, operation: SemanticOperation) -> None: ...
    def timeout(self, value: Any) -> float: ...


class PortableSemanticRequestPolicy:
    """Legacy rules, explicitly selected only for the portable profile."""

    def envelope(self, params: Mapping[str, Any], *, run_id: str, attempt_id: str) -> None:
        allowed = {"run_id", "_broker_attempt_id", "request_id", "endpoint_id", "endpoint_spec_fingerprint",
                   "wire_shape", "operation", "stream", "timeout_seconds", "request", "compact_source", "compact_target", "successor"}
        if set(params) - allowed:
            raise LLMProxyError("unexpected semantic RPC fields")
        if (type(params.get("endpoint_id")) is not str or type(params.get("wire_shape")) is not str
                or type(params.get("endpoint_spec_fingerprint")) is not str
                or type(params.get("timeout_seconds")) not in {int, float}):
            raise LLMProxyError("invalid semantic RPC identity or timeout")
        if not run_id or not attempt_id or params.get("run_id") != run_id:
            raise PermissionError("semantic RPC does not own the active run")
        if params.get("_broker_attempt_id", attempt_id) != attempt_id:
            raise PermissionError("semantic RPC attempt changed before admission")

    def options(self, params: Mapping[str, Any]) -> SemanticOptions:
        request_id = params.get("request_id")
        if (type(request_id) is not str or not 1 <= len(request_id) <= 128
                or any(not (char.isascii() and (char.isalnum() or char in "_-")) for char in request_id)):
            raise LLMProxyError("invalid semantic RPC request identity")
        operation_value = params.get("operation")
        if not isinstance(operation_value, str):
            raise LLMProxyError("invalid semantic RPC operation")
        try:
            operation = SemanticOperation(operation_value)
        except (TypeError, ValueError):
            raise LLMProxyError("invalid semantic RPC operation") from None
        stream = params.get("stream")
        compact_source = params.get("compact_source", False)
        target = params.get("compact_target", 0)
        if type(stream) is not bool or type(compact_source) is not bool or type(target) is not int:
            raise LLMProxyError("invalid semantic RPC operation options")
        if (operation is not SemanticOperation.GENERATE and stream
                or operation is not SemanticOperation.COUNT and compact_source
                or operation is not SemanticOperation.COMPACT and target != 0
                or operation is SemanticOperation.COMPACT and not 1 <= target <= 2**32 - 1):
            raise LLMProxyError("invalid semantic RPC operation options")
        return SemanticOptions(request_id, operation, stream, compact_source, target)

    def auxiliary(self, options: SemanticOptions, endpoint: LLMEndpointSpec) -> None:
        operation = options.operation
        if operation is SemanticOperation.COUNT and counting_shape(endpoint) is None:
            raise LLMProxyError("endpoint does not support semantic token counting")
        if (operation in {SemanticOperation.COMPACT, SemanticOperation.COMPACT_TRANSACTION} or options.compact_source) and (
                not supports_native_compaction(endpoint) or endpoint.capabilities_blob.get("compaction_strategy") == "semantic_checkpoint"):
            raise LLMProxyError("endpoint does not support standalone compact")
        if options.target and endpoint.context_window is not None and options.target > endpoint.context_window:
            raise LLMProxyError("semantic compact target exceeds endpoint capacity")

    def body(self, request: LLMRequestIR, endpoint: LLMEndpointSpec) -> None:
        if request.model_hint not in {None, endpoint.model_id}:
            raise LLMProxyError("semantic request changed endpoint model identity")
        if endpoint.max_output_tokens is not None and request.policy.max_output_tokens > endpoint.max_output_tokens:
            raise LLMProxyError("semantic output budget exceeds assignment authority")

    def successor(self, operation: SemanticOperation) -> None:
        if operation is not SemanticOperation.COMPACT_TRANSACTION:
            raise LLMProxyError("only a compact transaction may bind a successor")

    def timeout(self, value: Any) -> float:
        return bounded_transport_timeout(value)


PORTABLE_REQUEST_POLICY = PortableSemanticRequestPolicy()
