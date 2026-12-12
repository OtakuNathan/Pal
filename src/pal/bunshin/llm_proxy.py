"""Typed failure evidence shared by role admission and legacy protocol tests."""
from __future__ import annotations

from collections.abc import Mapping
from typing import Any

from pal.llm.chatgpt import exception_error
from pal.llm.transport_contracts import LLMStreamControl


class LLMProxyError(RuntimeError):
    def __init__(
        self,
        message: str,
        *,
        kind: str = "manager_transport",
        provider_started: bool = False,
        chatgpt_failure: dict[str, Any] | None = None,
        native_failure: dict[str, Any] | None = None,
        http_failure: dict[str, Any] | None = None,
    ) -> None:
        super().__init__(message)
        self.chatgpt_failure = chatgpt_failure
        self.native_failure = native_failure
        self.http_failure = http_failure
        self.kind = kind
        self.provider_started = bool(provider_started)

    @classmethod
    def from_transport(cls, exc: Exception, control: LLMStreamControl) -> LLMProxyError:
        from pal.llm.credentials import LLMCredentialUnavailableError
        from pal.llm.native_model_service import NativeModelError, NativeModelMountError
        from pal.llm.transport_contracts import LLMEndpointSpecStaleError, LLMHTTPTransportError, LLMProviderStartedError
        failure = exception_error(exc)
        native, http = None, None
        kind = "manager_transport"
        if isinstance(exc, LLMEndpointSpecStaleError):
            kind = "endpoint_spec_stale"
        elif isinstance(exc, LLMCredentialUnavailableError):
            kind = "credential"
        elif isinstance(exc, NativeModelMountError):
            kind = "local_state"
        def safe(value: object) -> str:
            if not isinstance(value, str) or len(value) > 160:
                return ""
            return value if all(char.isascii() and (char.isalnum() or char in "_.:-[]") for char in value) else ""
        seen: set[int] = set()
        current: BaseException | None = exc
        while current is not None and id(current) not in seen:
            seen.add(id(current))
            if isinstance(current, NativeModelError) and native is None:
                evidence = current.failure
                native = {"kind": int(evidence.kind), "extent": int(evidence.extent),
                          "http_status": evidence.http_status, "ir_error": evidence.ir_error}
            if isinstance(current, LLMHTTPTransportError) and http is None:
                payload = current.payload.get("error") if isinstance(current.payload, Mapping) else None
                error = {field: text for field in ("code", "type", "param") if isinstance(payload, Mapping)
                         and (text := safe(payload.get(field)))}
                http = {"status": current.status, "request_id": safe(current.request_id), "error": error}
            current = current.__cause__ or current.__context__
        started = control.provider_started or isinstance(exc, LLMProviderStartedError)
        return cls(str(exc), kind=kind, provider_started=started, chatgpt_failure=failure.to_dict() if failure else None,
                   native_failure=native, http_failure=http)
