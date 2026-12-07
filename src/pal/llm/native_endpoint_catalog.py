"""Detached typed endpoint configuration from the native model storage owner."""
from __future__ import annotations

import json
from typing import Protocol

from pal.llm.endpoint_spec import LLMEndpointSpec, LLMEndpointSpecError
from pal.llm.native_settings import SettingsCode

EndpointRow = dict[str, str | int | bool | None]
EndpointCatalogReceipt = tuple[int, int, str, tuple[EndpointRow, ...]]
EndpointRevisionKey = tuple[str, int]
EndpointRevisionQuery = tuple[bool, tuple[EndpointRevisionKey, ...]]
EndpointRevisionReceipt = tuple[int, int, str, tuple[tuple[str, int, EndpointRow | None], ...]]
_JSON_COLUMNS = ("thinking_levels_blob", "input_modalities_blob", "output_modalities_blob", "capabilities_blob")


class EndpointCatalogHost(Protocol):
    owns_endpoint_catalog: bool
    owns_endpoint_catalog_revision: bool
    def read_endpoint_catalog(self, enabled_only: bool) -> EndpointCatalogReceipt: ...
    def read_endpoint_catalog_revision(self, query: EndpointRevisionQuery) -> EndpointRevisionReceipt: ...


class NativeEndpointCatalogError(RuntimeError):
    def __init__(self, status: SettingsCode, sqlite_code: int, diagnostic: str):
        self.status, self.sqlite_code = status, sqlite_code
        super().__init__(f"{diagnostic}; code={status.name.lower()}; sqlite={sqlite_code}")


class NativeLLMEndpointRepository:
    """A resident reader; administrative edits retain the offline DB contract."""

    def __init__(self, host: EndpointCatalogHost) -> None:
        if not host.owns_endpoint_catalog or not host.owns_endpoint_catalog_revision:
            raise RuntimeError("native endpoint catalogue revision contract unavailable")
        self._host = host
        self._cache: dict[str, tuple[int, LLMEndpointSpec]] = {}

    def _read(self, *, enabled_only: bool) -> list[LLMEndpointSpec]:
        raw_status, sqlite_code, diagnostic, rows = self._host.read_endpoint_catalog_revision(
            (enabled_only, tuple((identity, value[0]) for identity, value in self._cache.items())))
        status = SettingsCode(raw_status)
        if status is not SettingsCode.OK:
            raise NativeEndpointCatalogError(status, sqlite_code, diagnostic)
        result: list[LLMEndpointSpec] = []
        candidate: dict[str, tuple[int, LLMEndpointSpec]] = {}
        for identity, revision, row in rows:
            if type(identity) is not str or type(revision) is not int or revision <= 0 or identity in candidate:
                raise NativeEndpointCatalogError(SettingsCode.INVALID, 0, "invalid native endpoint revision receipt")
            if row is None:
                cached = self._cache.get(identity)
                if cached is None or cached[0] != revision:
                    raise NativeEndpointCatalogError(SettingsCode.INVALID, 0, "unknown native endpoint revision")
                candidate[identity] = cached
                result.append(cached[1])
                continue
            if not isinstance(row, dict) or row.get("endpoint_id") != identity:
                raise NativeEndpointCatalogError(SettingsCode.INVALID, 0, "invalid native endpoint row identity")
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
            spec = LLMEndpointSpec.from_value(payload)
            candidate[identity] = (revision, spec)
            result.append(spec)
        # Publish only after every changed row and receipt was admitted.
        self._cache = candidate
        return result

    def list_enabled(self) -> list[LLMEndpointSpec]:
        return self._read(enabled_only=True)

    def list_all(self) -> list[LLMEndpointSpec]:
        return self._read(enabled_only=False)
