"""Detached typed endpoint configuration from the native model storage owner."""
from __future__ import annotations

import json
from typing import Protocol

from pal.llm.endpoint_spec import LLMEndpointSpec, LLMEndpointSpecError
from pal.llm.native_settings import SettingsCode

EndpointRow = dict[str, str | int | bool | None]
EndpointCatalogReceipt = tuple[int, int, str, tuple[EndpointRow, ...]]
_JSON_COLUMNS = ("thinking_levels_blob", "input_modalities_blob", "output_modalities_blob", "capabilities_blob")


class EndpointCatalogHost(Protocol):
    owns_endpoint_catalog: bool
    def read_endpoint_catalog(self, enabled_only: bool) -> EndpointCatalogReceipt: ...


class NativeEndpointCatalogError(RuntimeError):
    def __init__(self, status: SettingsCode, sqlite_code: int, diagnostic: str):
        self.status, self.sqlite_code = status, sqlite_code
        super().__init__(f"{diagnostic}; code={status.name.lower()}; sqlite={sqlite_code}")


class NativeLLMEndpointRepository:
    """A resident reader; administrative edits retain the offline DB contract."""

    def __init__(self, host: EndpointCatalogHost) -> None:
        if not host.owns_endpoint_catalog:
            raise RuntimeError("native endpoint catalogue contract unavailable")
        self._host = host

    def _read(self, *, enabled_only: bool) -> list[LLMEndpointSpec]:
        raw_status, sqlite_code, diagnostic, rows = self._host.read_endpoint_catalog(enabled_only)
        status = SettingsCode(raw_status)
        if status is not SettingsCode.OK:
            raise NativeEndpointCatalogError(status, sqlite_code, diagnostic)
        result = []
        for row in rows:
            # JSON extension fields are deliberately open-ended. Decode
            # them at this cold edge without changing integer precision or
            # provider metadata; retain all existing endpoint validation.
            payload: dict[str, object] = dict(row)
            for key in _JSON_COLUMNS:
                encoded = row.get(key)
                if not isinstance(encoded, str):
                    raise LLMEndpointSpecError(f"native endpoint {key} is not a JSON value")
                try:
                    payload[key] = json.loads(encoded)
                except ValueError as exc:
                    raise LLMEndpointSpecError(f"native endpoint {key} contains invalid JSON") from exc
            result.append(LLMEndpointSpec.from_value(payload))
        return result

    def list_enabled(self) -> list[LLMEndpointSpec]:
        return self._read(enabled_only=True)

    def list_all(self) -> list[LLMEndpointSpec]:
        return self._read(enabled_only=False)
