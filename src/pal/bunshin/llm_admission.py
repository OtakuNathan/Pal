"""Validate a role's encoded request against its Manager-bound endpoint and output budget."""
from __future__ import annotations

import math
from dataclasses import dataclass, replace
from enum import StrEnum
from collections.abc import Callable, Mapping
from typing import Any, Protocol, overload

from pal.bunshin.llm_output_budget import with_role_output_budget
from pal.bunshin.llm_proxy import LLMProxyError
from pal.bunshin.semantic_identity import PORTABLE_IDENTITY_POLICY, SemanticIdentityPolicy, semantic_role_scope as semantic_role_scope
from pal.bunshin.semantic_metadata import PORTABLE_METADATA_POLICY, SemanticMetadataPolicy
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.context_budget import counting_shape, count_payload
from pal.llm.model_adapter import supports_native_compaction
from pal.llm.ir import LLMRequestIR, WireShape
from pal.llm.serde import request_from_payload
from pal.llm.models import LLMEndpointModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.transport_contracts import EncodedTransportRequest


_LLM_TRANSPORT_MAX_TIMEOUT_SECONDS = 3900.0


def _bounded_transport_timeout(value: Any) -> float:
    try:
        parsed = float(value)
    except (TypeError, ValueError) as exc:
        raise LLMProxyError("LLM transport timeout must be numeric") from exc
    if not math.isfinite(parsed) or parsed <= 0 or parsed > _LLM_TRANSPORT_MAX_TIMEOUT_SECONDS:
        raise LLMProxyError(
            "LLM transport timeout must be within "
            f"(0, {_LLM_TRANSPORT_MAX_TIMEOUT_SECONDS:g}]"
        )
    return parsed


def _validate_transport_payload_authority(
    endpoint: LLMEndpointSpec,
    payload: Mapping[str, Any],
    extra_body: Mapping[str, Any],
) -> None:
    if str(payload.get("model") or "").strip() != str(endpoint.model_id):
        raise LLMProxyError(
            "encoded LLM payload changed endpoint model identity"
        )
    continuation_ids = {"previous_response_id", "previous_interaction_id"}
    if continuation_ids.intersection(payload) or continuation_ids.intersection(extra_body):
        raise LLMProxyError("encoded LLM payload supplied an unbound continuation ID")
    if "extra_body" in payload:
        raise LLMProxyError(
            "encoded LLM payload must use the separate extra_body field"
        )
    protected = {
        "model",
        "max_output_tokens",
        "max_completion_tokens",
        "max_tokens",
        "generation_config",
        "stream",
    }
    overridden = sorted(protected.intersection(extra_body))
    if overridden:
        raise LLMProxyError(
            f"encoded LLM extra_body overrides transport authority: {overridden}"
        )
    maximum = endpoint.max_output_tokens
    if maximum is None:
        return
    if endpoint.wire_shape == "gemini_interactions":
        payload = payload.get("generation_config", {})
        if not isinstance(payload, Mapping):
            raise LLMProxyError("Gemini generation_config must be an object")
    for key in ("max_output_tokens", "max_completion_tokens", "max_tokens"):
        if key not in payload:
            continue
        try:
            requested = int(payload[key])
        except (TypeError, ValueError) as exc:
            raise LLMProxyError(
                f"encoded LLM {key} must be an integer"
            ) from exc
        if requested <= 0 or requested > maximum:
            raise LLMProxyError(
                f"encoded LLM {key} exceeds endpoint output authority"
            )


def _validate_auxiliary_operation(endpoint: LLMEndpointSpec, operation: str,
                                  payload: Mapping[str, Any], extra_body: Mapping[str, Any]) -> None:
    """Auxiliary requests have an independent schema and no generation fallback."""
    if operation == "input_tokens":
        shape = counting_shape(endpoint)
        if shape is None or extra_body:
            raise LLMProxyError("endpoint does not support this token-count request")
        if shape == WireShape.GEMINI_INTERACTIONS:
            nested = payload.get("generateContentRequest")
            if (set(payload) != {"generateContentRequest"} or not isinstance(nested, Mapping)
                    or nested.get("model") != "models/" + endpoint.model_id
                    or not isinstance(nested.get("contents"), (list, tuple))
                    or set(nested) - {"model", "contents", "systemInstruction", "tools", "toolConfig"}):
                raise LLMProxyError("invalid Gemini token-count payload")
            return
        _validate_transport_payload_authority(endpoint, payload, extra_body)
        if count_payload(shape, payload) != dict(payload):
            raise LLMProxyError("invalid token-count payload")
        return
    if operation == "compact":
        if (not supports_native_compaction(endpoint)
                or endpoint.capabilities_blob.get("compaction_strategy") == "semantic_checkpoint"):
            raise LLMProxyError("endpoint does not support native compaction")
        _validate_transport_payload_authority(endpoint, payload, extra_body)
        if (set(payload) != {"model", "input"} or not isinstance(payload["input"], (list, tuple))
                or set(extra_body) - {"prompt_cache_key", "prompt_cache_options"}):
            raise LLMProxyError("invalid native compact payload")
        return
    raise LLMProxyError("unsupported LLM transport operation")


class RoleEndpointObserver(Protocol):
    def __call__(self, identity: str, *, include_aliases: bool, read_active: bool
                 ) -> tuple[LLMEndpointSpec | None, str | None, tuple[LLMEndpointSpec, ...]]: ...


@overload
def _authorize_role_endpoint(
    pack_metadata: Mapping[str, Any], params: Mapping[str, Any], *, observe_endpoint: None = None,
    project_output: Callable[[LLMEndpointModel | LLMEndpointSpec, Any], LLMEndpointModel | LLMEndpointSpec] = with_role_output_budget,
    identity_policy: SemanticIdentityPolicy = PORTABLE_IDENTITY_POLICY,
) -> tuple[LLMEndpointModel, LLMEndpointSpec]: ...


@overload
def _authorize_role_endpoint(
    pack_metadata: Mapping[str, Any], params: Mapping[str, Any], *, observe_endpoint: RoleEndpointObserver | None,
    project_output: Callable[[LLMEndpointModel | LLMEndpointSpec, Any], LLMEndpointModel | LLMEndpointSpec] = with_role_output_budget,
    identity_policy: SemanticIdentityPolicy = PORTABLE_IDENTITY_POLICY,
) -> tuple[LLMEndpointModel | LLMEndpointSpec, LLMEndpointSpec]: ...


def _authorize_role_endpoint(
    pack_metadata: Mapping[str, Any],
    params: Mapping[str, Any],
    *, observe_endpoint: RoleEndpointObserver | None = None,
    project_output: Callable[[LLMEndpointModel | LLMEndpointSpec, Any], LLMEndpointModel | LLMEndpointSpec] = with_role_output_budget,
    identity_policy: SemanticIdentityPolicy = PORTABLE_IDENTITY_POLICY,
) -> tuple[LLMEndpointModel | LLMEndpointSpec, LLMEndpointSpec]:
    endpoint_id = str(params.get("endpoint_id") or "").strip()
    if not endpoint_id:
        raise LLMProxyError("LLM transport endpoint_id is required")
    preferred = str(pack_metadata.get("preferred_endpoint_id") or "").strip()
    observation = (observe_endpoint(endpoint_id, include_aliases=bool(preferred and endpoint_id != preferred),
                                    read_active=not preferred) if observe_endpoint is not None else None)
    if preferred and endpoint_id != preferred:
        from pal.llm.replay_compatibility import historical_endpoint_id
        preferred = historical_endpoint_id(preferred, observation[2] if observation is not None else LLMEndpointRepository().list_all())
    if preferred and endpoint_id != preferred:
        raise PermissionError(
            f"role assignment does not allow LLM endpoint {endpoint_id}"
        )
    if not preferred:
        active = str(
            (observation[1] if observation is not None else RuntimeSettingRepository().get_active_llm_endpoint_id()) or ""
        ).strip()
        if active and endpoint_id != active:
            raise LLMProxyError(
                "active LLM endpoint changed before provider start",
                kind="endpoint_spec_stale",
            )
    configured_endpoint = observation[0] if observation is not None else LLMEndpointRepository().get(endpoint_id)
    if configured_endpoint is None or not configured_endpoint.enabled:
        raise LLMProxyError(
            f"LLM endpoint is unavailable: {endpoint_id}",
            kind="endpoint_spec_stale",
        )
    endpoint = LLMEndpointSpec.from_value(project_output(configured_endpoint, pack_metadata.get("max_output_tokens")))
    requested_shape = str(params.get("wire_shape") or "").strip()
    if requested_shape != str(endpoint.wire_shape):
        raise LLMProxyError(
            "LLM endpoint wire shape changed before provider start",
            kind="endpoint_spec_stale",
        )
    requested_fingerprint = str(
        params.get("endpoint_spec_fingerprint") or ""
    ).strip()
    if requested_fingerprint != identity_policy.fingerprint(endpoint):
        raise LLMProxyError(
            "LLM endpoint specification changed before provider start",
            kind="endpoint_spec_stale",
        )
    return configured_endpoint, endpoint


def authorize_role_request(
    pack_metadata: Mapping[str, Any],
    params: Mapping[str, Any],
) -> tuple[LLMEndpointModel, EncodedTransportRequest]:
    configured_endpoint, endpoint = _authorize_role_endpoint(pack_metadata, params)
    request_id = str(params.get("request_id") or "").strip()
    if not request_id:
        raise LLMProxyError("LLM transport request_id is required")
    timeout_seconds = _bounded_transport_timeout(params.get("timeout_seconds"))
    payload = params.get("payload")
    extra_body = params.get("extra_body")
    if not isinstance(payload, Mapping) or not isinstance(extra_body, Mapping):
        raise LLMProxyError("encoded LLM transport payload must be an object")
    operation = str(params.get("operation") or "")
    if operation not in {"generate", "input_tokens", "compact"}:
        raise LLMProxyError("missing or unsupported LLM transport operation")
    stream = bool(params.get("stream", True))
    if operation == "generate":
        _validate_transport_payload_authority(endpoint, payload, extra_body)
        if counting_shape(endpoint) == WireShape.OPENAI_RESPONSE and "max_output_tokens" not in payload:
            raise LLMProxyError("Responses generation requires its authorized output budget")
    else:
        if stream:
            raise LLMProxyError("auxiliary LLM operations must not stream")
        _validate_auxiliary_operation(endpoint, operation, payload, extra_body)
    if operation == "generate" and (
        endpoint.wire_shape == WireShape.GEMINI_INTERACTIONS.value
        or counting_shape(endpoint) == WireShape.OPENAI_RESPONSE
    ):
        # The broker receives full assignment-local history and owns no accepted parent ID.
        payload = {**payload, "store": False}
        extra_body = {k: v for k, v in extra_body.items() if k != "store"}
    return configured_endpoint, EncodedTransportRequest(
        request_id=request_id, wire_shape=WireShape(str(endpoint.wire_shape)), timeout_seconds=timeout_seconds,
        payload=dict(payload), extra_body=dict(extra_body), stream=stream, operation=operation,
    )

class SemanticOperation(StrEnum):
    GENERATE = "generate"
    PREFLIGHT = "preflight"
    COUNT = "input_tokens"
    COMPACT = "compact"
    COMPACT_TRANSACTION = "compact_transaction"


@dataclass(frozen=True, slots=True)
class RoleSemanticRequest:
    """Manager-admitted semantic operation, never provider wire or send authority."""
    request_id: str
    endpoint: LLMEndpointSpec
    configured_endpoint: LLMEndpointSpec
    request: LLMRequestIR
    operation: SemanticOperation
    stream: bool
    timeout_seconds: float
    compact_source: bool = False
    compact_target: int = 0
    successor: LLMRequestIR | None = None


def authorize_role_semantic_request(
    pack_metadata: Mapping[str, Any],
    params: Mapping[str, Any],
    *,
    run_id: str,
    attempt_id: str,
    observe_endpoint: RoleEndpointObserver | None = None,
    metadata_policy: SemanticMetadataPolicy = PORTABLE_METADATA_POLICY,
    project_output: Callable[[LLMEndpointModel | LLMEndpointSpec, Any], LLMEndpointModel | LLMEndpointSpec] = with_role_output_budget,
    identity_policy: SemanticIdentityPolicy = PORTABLE_IDENTITY_POLICY,
) -> RoleSemanticRequest:
    """Bind to the already authenticated run/attempt and immutable endpoint.

    The worker may supply semantic history and tools, but cannot supply
    provider wire, credentials, arbitrary method paths or owner cache scope.
    Replay receipts and trusted provider policy are separate Manager checks.
    """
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
    configured, endpoint = _authorize_role_endpoint(pack_metadata, params, observe_endpoint=observe_endpoint, project_output=project_output, identity_policy=identity_policy)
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
    if operation is SemanticOperation.COUNT and counting_shape(endpoint) is None:
        raise LLMProxyError("endpoint does not support semantic token counting")
    if (operation in {SemanticOperation.COMPACT, SemanticOperation.COMPACT_TRANSACTION} or compact_source) and (not supports_native_compaction(endpoint)
            or endpoint.capabilities_blob.get("compaction_strategy") == "semantic_checkpoint"):
        raise LLMProxyError("endpoint does not support standalone compact")
    if target and endpoint.context_window is not None and target > endpoint.context_window:
        raise LLMProxyError("semantic compact target exceeds endpoint capacity")
    scope = identity_policy.scope(run_id, attempt_id)

    def bind_request(payload: Any) -> LLMRequestIR:
        try:
            request = request_from_payload(payload)
        except (KeyError, TypeError, ValueError):
            raise LLMProxyError("invalid semantic RPC request") from None
        if request.model_hint not in {None, endpoint.model_id}:
            raise LLMProxyError("semantic request changed endpoint model identity")
        if endpoint.max_output_tokens is not None and request.policy.max_output_tokens > endpoint.max_output_tokens:
            raise LLMProxyError("semantic output budget exceeds assignment authority")
        # The exact authenticated assignment owns scope and replay/cache
        # policy. The worker cannot supply another native owner capability.
        metadata = metadata_policy.bind(request.metadata)
        return replace(request, model_hint=endpoint.model_id, logical_scope_id=scope, metadata=metadata)

    if "request" not in params:
        raise LLMProxyError("semantic RPC request is required")
    request = bind_request(params["request"])
    successor = None
    if params.get("successor") is not None:
        if operation is not SemanticOperation.COMPACT_TRANSACTION:
            raise LLMProxyError("only a compact transaction may bind a successor")
        successor = bind_request(params["successor"])

    return RoleSemanticRequest(request_id, endpoint, LLMEndpointSpec.from_value(configured), request, operation, stream,
                               _bounded_transport_timeout(params.get("timeout_seconds")), compact_source, target, successor)
