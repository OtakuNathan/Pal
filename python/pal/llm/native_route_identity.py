"""The native model route digest; this value codec has no provider authority."""
from __future__ import annotations

from collections.abc import Mapping
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.llm.endpoint_spec import LLMEndpointSpec


OriginFields = tuple[str | None, ...]


def route_origin_fields(spec: LLMEndpointSpec) -> OriginFields:
    fields: OriginFields = (spec.model_id, spec.wire_shape, spec.base_url, spec.auth_kind, spec.credential_ref,
                            spec.capabilities_blob.get("access_profile", ""))
    image = spec.capabilities_blob.get("native_model")
    if isinstance(image, Mapping):
        fields += (image.get("replay_contract", ""),)
    return fields


class _Module(Protocol):
    MODEL_ROUTE_ORIGIN_ENABLED: int
    def compile_model_route_origin(self, fields: OriginFields) -> tuple[int, str]: ...


class NativeRouteIdentity:
    """Cold-bound exact identity receipt for an already detached spec."""

    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        self._compile = bind_native_factory(
            lambda: ((native.MODEL_ROUTE_ORIGIN_ENABLED,), native.compile_model_route_origin),
            (1,), "native model route origin unavailable",
        )

    def __call__(self, endpoint: object) -> str:
        code, digest = self._compile(route_origin_fields(LLMEndpointSpec.from_value(endpoint)))
        if code != 0:
            raise ValueError(f"native model route origin refused: {code}")
        if len(digest) != 64 or any(ch not in "0123456789abcdef" for ch in digest):
            raise ValueError("native model route origin receipt mismatch")
        return digest
