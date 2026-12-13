"""Exact Role/Manager model identity receipts; no transport or execution authority."""
from __future__ import annotations

import hashlib
import json
from typing import Any, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.llm.endpoint_spec import LLMEndpointSpec, endpoint_spec_fingerprint


class SemanticIdentityPolicy(Protocol):
    def fingerprint(self, endpoint: object) -> str: ...
    def scope(self, run_id: str, attempt_id: str) -> str: ...


def semantic_role_scope(run_id: str, attempt_id: str) -> str:
    """Legacy independent oracle for the persisted assignment scope."""
    return "bunshin:" + hashlib.sha256(json.dumps([run_id, attempt_id], separators=(",", ":")).encode()).hexdigest()


class PortableSemanticIdentityPolicy:
    def fingerprint(self, endpoint: object) -> str:
        return endpoint_spec_fingerprint(endpoint)

    def scope(self, run_id: str, attempt_id: str) -> str:
        return semantic_role_scope(run_id, attempt_id)


PORTABLE_IDENTITY_POLICY = PortableSemanticIdentityPolicy()


class _Module(Protocol):
    ROLE_MODEL_IDENTITY_ENABLED: int
    def compile_role_endpoint_fingerprint(self, value: dict[str, Any]) -> tuple[int, str]: ...
    def compile_role_session_scope(self, value: tuple[str, str]) -> tuple[int, str]: ...


def _digest(receipt: tuple[int, str], prefix: str) -> str:
    code, result = receipt
    if code != 0:
        raise ValueError(f"native semantic identity refused: {code}")
    suffix = result[len(prefix):]
    if not result.startswith(prefix) or len(suffix) != 64 or any(ch not in "0123456789abcdef" for ch in suffix):
        raise ValueError("native semantic identity receipt mismatch")
    return result


class NativeSemanticIdentityPolicy:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        self._fingerprint = bind_native_factory(
            lambda: ((native.ROLE_MODEL_IDENTITY_ENABLED,), native.compile_role_endpoint_fingerprint),
            (1,), "native semantic endpoint fingerprint unavailable",
        )
        self._scope = bind_native_factory(
            lambda: ((native.ROLE_MODEL_IDENTITY_ENABLED,), native.compile_role_session_scope),
            (1,), "native semantic assignment scope unavailable",
        )

    def fingerprint(self, endpoint: object) -> str:
        return _digest(self._fingerprint(LLMEndpointSpec.from_value(endpoint).to_payload()), "")

    def scope(self, run_id: str, attempt_id: str) -> str:
        return _digest(self._scope((run_id, attempt_id)), "bunshin:")
