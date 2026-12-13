"""Validate a role's encoded request against its Manager-bound endpoint and output budget."""
from __future__ import annotations

from dataclasses import dataclass, replace
from collections.abc import Mapping
from typing import Any, Protocol

from pal.bunshin.llm_output_budget import with_role_output_budget
from tests.legacy_host.role.llm_proxy import LLMProxyError
from tests.legacy_host.role.semantic_identity import PORTABLE_IDENTITY_POLICY, SemanticIdentityPolicy, semantic_role_scope as semantic_role_scope
from tests.legacy_host.role.semantic_request_policy import (PORTABLE_REQUEST_POLICY, SemanticRequestPolicy,
    SemanticOperation as SemanticOperation, bounded_transport_timeout as _bounded_transport_timeout)
from tests.legacy_host.role.semantic_metadata import PORTABLE_METADATA_POLICY, SemanticMetadataPolicy
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.context_budget import counting_shape, count_payload
from pal.llm.model_adapter import supports_native_compaction
from pal.llm.ir import LLMRequestIR, WireShape
from pal.llm.serde import request_from_payload
from pal.llm.models import LLMEndpointModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.transport_contracts import EncodedTransportRequest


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


class SemanticEndpointAuthorizer(Protocol):
    def __call__(self, pack_metadata: Mapping[str, Any], params: Mapping[str, Any], /
                 ) -> tuple[LLMEndpointModel | LLMEndpointSpec, LLMEndpointSpec]: ...


def _authorize_role_endpoint(
    pack_metadata: Mapping[str, Any],
    params: Mapping[str, Any],
) -> tuple[LLMEndpointModel, LLMEndpointSpec]:
    """Independent legacy endpoint admission; selected Native Manager binds its own policy."""
    endpoint_id = str(params.get("endpoint_id") or "").strip()
    if not endpoint_id:
        raise LLMProxyError("LLM transport endpoint_id is required")
    preferred = str(pack_metadata.get("preferred_endpoint_id") or "").strip()
    if preferred and endpoint_id != preferred:
        from pal.llm.replay_compatibility import historical_endpoint_id
        preferred = historical_endpoint_id(preferred, LLMEndpointRepository().list_all())
    if preferred and endpoint_id != preferred:
        raise PermissionError(
            f"role assignment does not allow LLM endpoint {endpoint_id}"
        )
    if not preferred:
        active = str(
            RuntimeSettingRepository().get_active_llm_endpoint_id() or ""
        ).strip()
        if active and endpoint_id != active:
            raise LLMProxyError(
                "active LLM endpoint changed before provider start",
                kind="endpoint_spec_stale",
            )
    configured_endpoint = LLMEndpointRepository().get(endpoint_id)
    if configured_endpoint is None or not configured_endpoint.enabled:
        raise LLMProxyError(
            f"LLM endpoint is unavailable: {endpoint_id}",
            kind="endpoint_spec_stale",
        )
    endpoint = LLMEndpointSpec.from_value(with_role_output_budget(configured_endpoint, pack_metadata.get("max_output_tokens")))
    requested_shape = str(params.get("wire_shape") or "").strip()
    if requested_shape != str(endpoint.wire_shape):
        raise LLMProxyError(
            "LLM endpoint wire shape changed before provider start",
            kind="endpoint_spec_stale",
        )
    requested_fingerprint = str(
        params.get("endpoint_spec_fingerprint") or ""
    ).strip()
    if requested_fingerprint != PORTABLE_IDENTITY_POLICY.fingerprint(endpoint):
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
    endpoint_authorizer: SemanticEndpointAuthorizer = _authorize_role_endpoint,
    metadata_policy: SemanticMetadataPolicy = PORTABLE_METADATA_POLICY,
    identity_policy: SemanticIdentityPolicy = PORTABLE_IDENTITY_POLICY,
    request_policy: SemanticRequestPolicy = PORTABLE_REQUEST_POLICY,
) -> RoleSemanticRequest:
    """Bind to the already authenticated run/attempt and immutable endpoint.

    The worker may supply semantic history and tools, but cannot supply
    provider wire, credentials, arbitrary method paths or owner cache scope.
    Replay receipts and trusted provider policy are separate Manager checks.
    """
    request_policy.envelope(params, run_id=run_id, attempt_id=attempt_id)
    configured, endpoint = endpoint_authorizer(pack_metadata, params)
    options = request_policy.options(params)
    request_policy.auxiliary(options, endpoint)
    scope = identity_policy.scope(run_id, attempt_id)

    def bind_request(payload: Any) -> LLMRequestIR:
        try:
            request = request_from_payload(payload)
        except (KeyError, TypeError, ValueError):
            raise LLMProxyError("invalid semantic RPC request") from None
        request_policy.body(request, endpoint)
        # The exact authenticated assignment owns scope and replay/cache
        # policy. The worker cannot supply another native owner capability.
        metadata = metadata_policy.bind(request.metadata)
        return replace(request, model_hint=endpoint.model_id, logical_scope_id=scope, metadata=metadata)

    if "request" not in params:
        raise LLMProxyError("semantic RPC request is required")
    request = bind_request(params["request"])
    successor = None
    if params.get("successor") is not None:
        request_policy.successor(options.operation)
        successor = bind_request(params["successor"])

    return RoleSemanticRequest(options.request_id, endpoint, LLMEndpointSpec.from_value(configured), request,
                               options.operation, options.stream, request_policy.timeout(params.get("timeout_seconds")),
                               options.compact_source, options.target, successor)
