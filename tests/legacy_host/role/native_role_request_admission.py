"""Selected native semantic request receipts; the DTO facade owns no policy."""
from __future__ import annotations

from collections.abc import Callable, Mapping
from enum import IntEnum
from typing import Any, Protocol, cast

from tests.legacy_host.role.llm_proxy import LLMProxyError
from tests.legacy_host.role.semantic_request_policy import SemanticOperation, SemanticOptions
from pal.foundation.native_contracts import bind_native_factory
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.ir import LLMRequestIR
from pal.llm.native_model_service import NativeRoutePolicy


_Envelope = tuple[tuple[str, ...], bool, str, str, str, str]
_Options = tuple[str, str, bool, bool, bool, int | None]
_Auxiliary = tuple[int, bool, bool, bool, int, int | None]
_Body = tuple[str | None, str, str, str]
_OPERATIONS = (SemanticOperation.GENERATE, SemanticOperation.PREFLIGHT, SemanticOperation.COUNT,
               SemanticOperation.COMPACT, SemanticOperation.COMPACT_TRANSACTION)


class _Code(IntEnum):
    OK = 0
    INVALID_CONTRACT = 1
    UNKNOWN_FIELD = 2
    IDENTITY_TYPE = 3
    RUN = 4
    ATTEMPT = 5
    REQUEST_ID = 6
    OPERATION = 7
    OPERATION_OPTIONS = 8
    COUNTER = 9
    COMPACT = 10
    COMPACT_CAPACITY = 11
    MODEL = 12
    OUTPUT_BUDGET = 13
    SUCCESSOR = 14
    TIMEOUT = 15


_ERRORS = {
    _Code.UNKNOWN_FIELD: "unexpected semantic RPC fields",
    _Code.IDENTITY_TYPE: "invalid semantic RPC identity or timeout",
    _Code.REQUEST_ID: "invalid semantic RPC request identity",
    _Code.OPERATION: "invalid semantic RPC operation",
    _Code.OPERATION_OPTIONS: "invalid semantic RPC operation options",
    _Code.COUNTER: "endpoint does not support semantic token counting",
    _Code.COMPACT: "endpoint does not support standalone compact",
    _Code.COMPACT_CAPACITY: "semantic compact target exceeds endpoint capacity",
    _Code.MODEL: "semantic request changed endpoint model identity",
    _Code.OUTPUT_BUDGET: "semantic output budget exceeds assignment authority",
    _Code.SUCCESSOR: "only a compact transaction may bind a successor",
    _Code.TIMEOUT: "LLM transport timeout must be within (0, 3900]",
}


class _Module(Protocol):
    ROLE_REQUEST_ADMISSION_ENABLED: int
    def verify_role_request_envelope(self, value: _Envelope) -> int: ...
    def compile_role_request_options(self, value: _Options) -> tuple[int, int, bool, bool, int]: ...
    def verify_role_request_auxiliary(self, value: _Auxiliary) -> int: ...
    def verify_role_request_body(self, value: _Body) -> int: ...
    def verify_role_request_successor(self, value: int) -> int: ...
    def verify_role_request_timeout(self, value: float) -> int: ...


def _accept(raw: int) -> None:
    code = _Code(raw)
    if code is _Code.OK:
        return
    if code is _Code.RUN:
        raise PermissionError("semantic RPC does not own the active run")
    if code is _Code.ATTEMPT:
        raise PermissionError("semantic RPC attempt changed before admission")
    if code in _ERRORS:
        raise LLMProxyError(_ERRORS[code])
    raise LLMProxyError("native semantic RPC contract refused", kind="local_state")


def _exact_string(value: Any) -> str:
    return value if type(value) is str else ""


def _magnitude(number: int | None) -> str:
    return "" if number is None else hex(number)[2:]


class NativeSemanticRequestPolicy:
    def __init__(self, module: object, *, observe_route: Callable[[LLMEndpointSpec], NativeRoutePolicy]) -> None:
        n = cast(_Module, module)
        self._envelope = bind_native_factory(lambda: ((n.ROLE_REQUEST_ADMISSION_ENABLED,), n.verify_role_request_envelope),
            (1,), "native semantic request envelope unavailable")
        self._options = bind_native_factory(lambda: ((n.ROLE_REQUEST_ADMISSION_ENABLED,), n.compile_role_request_options),
            (1,), "native semantic request options unavailable")
        self._auxiliary = bind_native_factory(lambda: ((n.ROLE_REQUEST_ADMISSION_ENABLED,), n.verify_role_request_auxiliary),
            (1,), "native semantic request auxiliary policy unavailable")
        self._body = bind_native_factory(lambda: ((n.ROLE_REQUEST_ADMISSION_ENABLED,), n.verify_role_request_body),
            (1,), "native semantic request body policy unavailable")
        self._successor = bind_native_factory(lambda: ((n.ROLE_REQUEST_ADMISSION_ENABLED,), n.verify_role_request_successor),
            (1,), "native semantic request successor policy unavailable")
        self._timeout = bind_native_factory(lambda: ((n.ROLE_REQUEST_ADMISSION_ENABLED,), n.verify_role_request_timeout),
            (1,), "native semantic request timeout policy unavailable")
        self._observe_route = observe_route

    def envelope(self, params: Mapping[str, Any], *, run_id: str, attempt_id: str) -> None:
        types = (type(params.get("endpoint_id")) is str and type(params.get("wire_shape")) is str
                 and type(params.get("endpoint_spec_fingerprint")) is str
                 and type(params.get("timeout_seconds")) in {int, float})
        _accept(self._envelope((tuple(_exact_string(key) for key in params), types, run_id, attempt_id,
                                _exact_string(params.get("run_id")),
                                _exact_string(params.get("_broker_attempt_id", attempt_id)))))

    def options(self, params: Mapping[str, Any]) -> SemanticOptions:
        request_id = _exact_string(params.get("request_id"))
        raw_op = params.get("operation")
        operation = str(raw_op) if isinstance(raw_op, str) else ""
        stream = params.get("stream")
        compact_source = params.get("compact_source", False)
        target = params.get("compact_target", 0)
        types = type(stream) is bool and type(compact_source) is bool and type(target) is int
        code, selected, stream_value, compact_value, target_value = self._options((
            request_id, operation, stream is True, compact_source is True, types,
            target if type(target) is int else None))
        _accept(code)
        if not 0 <= selected < len(_OPERATIONS):
            raise LLMProxyError("native semantic operation receipt mismatch", kind="local_state")
        return SemanticOptions(request_id, _OPERATIONS[selected], stream_value, compact_value, target_value)

    def auxiliary(self, options: SemanticOptions, endpoint: LLMEndpointSpec) -> None:
        operation = options.operation
        needs_route = operation in (SemanticOperation.COUNT, SemanticOperation.COMPACT, SemanticOperation.COMPACT_TRANSACTION)
        route = self._observe_route(endpoint) if needs_route else None
        context = endpoint.context_window
        _accept(self._auxiliary((_OPERATIONS.index(operation), options.compact_source,
                                route is not None and route.counter is not None,
                                route is not None and route.compact == "openai_responses",
                                options.target, None if context is None else min(context, 2**64 - 1))))

    def body(self, request: LLMRequestIR, endpoint: LLMEndpointSpec) -> None:
        _accept(self._body((request.model_hint, endpoint.model_id,
                           _magnitude(request.policy.max_output_tokens), _magnitude(endpoint.max_output_tokens))))

    def successor(self, operation: SemanticOperation) -> None:
        _accept(self._successor(_OPERATIONS.index(operation)))

    def timeout(self, value: Any) -> float:
        try:
            parsed = float(value)
        except (TypeError, ValueError) as exc:
            raise LLMProxyError("LLM transport timeout must be numeric") from exc
        _accept(self._timeout(parsed))
        return parsed
