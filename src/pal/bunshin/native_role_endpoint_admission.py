"""Selected Manager endpoint assignment, backed by detached read-only model facts."""
from __future__ import annotations

from collections.abc import Mapping
from enum import IntEnum
from typing import Any, Protocol, cast

from pal.bunshin.llm_proxy import LLMProxyError
from pal.bunshin.native_role_endpoint_view import NativeRoleOutputProjection
from pal.bunshin.semantic_identity import NativeSemanticIdentityPolicy
from pal.foundation.native_contracts import bind_native_factory
from pal.llm.endpoint_spec import LLMEndpointSpec


class RoleEndpointObserver(Protocol):
    def __call__(self, identity: str, *, include_aliases: bool, read_active: bool
                 ) -> tuple[LLMEndpointSpec | None, str | None, tuple[LLMEndpointSpec, ...]]: ...


_Origin = tuple[str | None, ...]
_AliasRow = tuple[str, str, _Origin]
_Selection = tuple[str, str, str, bool, tuple[_AliasRow, ...]]
_Proof = tuple[str, str, str, str]


class _Code(IntEnum):
    OK = 0
    INVALID_CONTRACT = 1
    MISSING_ENDPOINT = 2
    AMBIGUOUS_ALIAS = 3
    NOT_ALLOWED = 4
    ACTIVE_STALE = 5
    UNAVAILABLE = 6
    SHAPE_STALE = 7
    FINGERPRINT_STALE = 8
    ORIGIN_FAILED = 9


class _Module(Protocol):
    ROLE_ENDPOINT_ADMISSION_ENABLED: int
    def select_role_endpoint_assignment(self, value: _Selection) -> int: ...
    def verify_role_endpoint_assignment(self, value: _Proof) -> int: ...


def _alias_row(spec: LLMEndpointSpec, former: str) -> _AliasRow:
    """Marshal only the trusted facts needed to verify a declared alias."""
    capabilities = spec.capabilities_blob
    binding = capabilities.get("replay_endpoint_aliases", {}).get(former)
    if binding is None:
        return spec.endpoint_id, "", ()
    origin: _Origin = (spec.model_id, spec.wire_shape, spec.base_url, spec.auth_kind, spec.credential_ref,
                       capabilities.get("access_profile", ""))
    image = capabilities.get("native_model")
    if isinstance(image, Mapping):
        origin += (image.get("replay_contract", ""),)
    return spec.endpoint_id, binding, origin


def _accept(raw: int, *, requested: str, preferred: str) -> None:
    code = _Code(raw)
    if code is _Code.OK:
        return
    if code is _Code.MISSING_ENDPOINT:
        raise LLMProxyError("LLM transport endpoint_id is required")
    if code is _Code.AMBIGUOUS_ALIAS:
        raise ValueError(f"ambiguous historical endpoint reference: {preferred}")
    if code is _Code.NOT_ALLOWED:
        raise PermissionError(f"role assignment does not allow LLM endpoint {requested}")
    if code is _Code.ACTIVE_STALE:
        raise LLMProxyError("active LLM endpoint changed before provider start", kind="endpoint_spec_stale")
    if code is _Code.UNAVAILABLE:
        raise LLMProxyError(f"LLM endpoint is unavailable: {requested}", kind="endpoint_spec_stale")
    if code is _Code.SHAPE_STALE:
        raise LLMProxyError("LLM endpoint wire shape changed before provider start", kind="endpoint_spec_stale")
    if code is _Code.FINGERPRINT_STALE:
        raise LLMProxyError("LLM endpoint specification changed before provider start", kind="endpoint_spec_stale")
    raise LLMProxyError(f"native role endpoint admission refused: {code.name.lower()}", kind="local_state")


class NativeRoleEndpointAdmission:
    def __init__(self, module: object, *, observe: RoleEndpointObserver,
                 project_output: NativeRoleOutputProjection, identity: NativeSemanticIdentityPolicy) -> None:
        native = cast(_Module, module)
        self._select = bind_native_factory(
            lambda: ((native.ROLE_ENDPOINT_ADMISSION_ENABLED,), native.select_role_endpoint_assignment),
            (1,), "native role endpoint assignment unavailable",
        )
        self._verify = bind_native_factory(
            lambda: ((native.ROLE_ENDPOINT_ADMISSION_ENABLED,), native.verify_role_endpoint_assignment),
            (1,), "native role endpoint proof unavailable",
        )
        self._observe = observe
        self._project_output = project_output
        self._identity = identity

    def __call__(self, pack: Mapping[str, Any], params: Mapping[str, Any]) -> tuple[LLMEndpointSpec, LLMEndpointSpec]:
        requested = str(params.get("endpoint_id") or "").strip()
        preferred = str(pack.get("preferred_endpoint_id") or "").strip()
        if not requested:
            _accept(self._select(("", preferred, "", False, ())), requested=requested, preferred=preferred)
            raise LLMProxyError("native endpoint selection omitted missing identity", kind="local_state")
        # The existing reader observes the selected row and optional active
        # value/alias roster together in a read-only transaction. These flags
        # select observations, not admission outcomes.
        configured, active, catalogue = self._observe(requested,
            include_aliases=bool(preferred and requested != preferred), read_active=not preferred)
        if configured is not None and configured.endpoint_id != requested:
            raise LLMProxyError("native endpoint observation changed identity", kind="local_state")
        rows = tuple(_alias_row(spec, preferred) for spec in catalogue)
        _accept(self._select((requested, preferred, str(active or "").strip(),
                             configured is not None and configured.enabled, rows)),
                requested=requested, preferred=preferred)
        if configured is None:
            raise LLMProxyError("native endpoint selection omitted observed row", kind="local_state")
        endpoint = self._project_output(configured, pack.get("max_output_tokens"))
        proof = (str(params.get("wire_shape") or "").strip(), str(endpoint.wire_shape),
                 str(params.get("endpoint_spec_fingerprint") or "").strip(), self._identity.fingerprint(endpoint))
        _accept(self._verify(proof), requested=requested, preferred=preferred)
        return configured, endpoint
