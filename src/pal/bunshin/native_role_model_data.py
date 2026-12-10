"""Bound read-only role model configuration; no model transport or credentials."""
from __future__ import annotations

from dataclasses import dataclass, field
from collections.abc import Mapping
from types import MappingProxyType
import json
from pathlib import Path
from typing import Any, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory, require_native_version
from pal.bunshin.native_role_settings import NativeRoleSettingsSnapshot, bind_role_settings
from pal.bunshin.native_role_endpoint_admission import NativeRoleEndpointAdmission
from pal.bunshin.native_role_endpoint_view import NativeRoleOutputProjection, bind_role_endpoint_view
from pal.bunshin.semantic_identity import NativeSemanticIdentityPolicy
from pal.bunshin.semantic_receipts import bind_native_semantic_receipt_factory, bind_native_semantic_auxiliary_factory
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.models import PalRuntimeSettingModel
from pal.llm.native_model_service import EffortSettingInput, EffortSettingDecision
from pal.llm.native_endpoint_catalog import EndpointCatalogReceipt, NativeEndpointCatalogError, NativeLLMEndpointRepository, _JSON_COLUMNS
from pal.llm.native_settings import NativeSettingsError, SettingsCode, SettingsExtent, SettingsReceipt
from pal.llm.repository import (
    ACTIVE_LLM_ENDPOINT_SETTING_KEY, RuntimeSettingRepository, _think_level_setting_key,
)


_Entries = tuple[tuple[str, str | None], ...]
_SettingsSnapshot = tuple[SettingsReceipt, _Entries, _Entries]


class _Reader(Protocol):
    def status(self) -> SettingsReceipt: ...
    def capture(self) -> tuple[EndpointCatalogReceipt, _SettingsSnapshot]: ...
    def observe_endpoint(self, identity: str, aliases: bool, active: bool) -> tuple[EndpointCatalogReceipt, _SettingsSnapshot]: ...
    def catalog(self, enabled_only: bool) -> EndpointCatalogReceipt: ...
    def setting(self, key: str) -> SettingsReceipt: ...


class _Module(Protocol):
    ROLE_MODEL_READ_ENABLED: int
    ROLE_MODEL_OBSERVE_ENABLED: int
    MODEL_EFFORT_SETTINGS_OWNER_ENABLED: int
    def resolve_effort_setting(self, value: EffortSettingInput) -> EffortSettingDecision: ...
    def RoleModelRead(self, version: int, path: str) -> _Reader: ...


def _setting(receipt: SettingsReceipt) -> str | None:
    code, sqlite, cleanup, extent, value = receipt
    status = SettingsCode(code)
    applied = SettingsExtent(extent)
    if status is not SettingsCode.OK or applied is not SettingsExtent.NOT_APPLIED:
        raise NativeSettingsError(status, sqlite, cleanup, applied)
    return value


def _catalogue(receipt: EndpointCatalogReceipt) -> list[LLMEndpointSpec]:
    code, sqlite, diagnostic, raw_rows = receipt
    status = SettingsCode(code)
    if status is not SettingsCode.OK:
        raise NativeEndpointCatalogError(status, sqlite, diagnostic)
    result = []
    identities: set[str] = set()
    for row in raw_rows:
        payload: dict[str, Any] = dict(row)
        for key in _JSON_COLUMNS:
            encoded = row.get(key)
            if not isinstance(encoded, str):
                raise ValueError(f"native role endpoint {key} is not JSON")
            payload[key] = json.loads(encoded)
        spec = LLMEndpointSpec.from_value(payload)
        if spec.endpoint_id in identities:
            raise ValueError("duplicate native role endpoint")
        identities.add(spec.endpoint_id)
        result.append(spec)
    return result


class NativeRoleEndpointRepository(NativeLLMEndpointRepository):
    def __init__(self, reader: _Reader) -> None:
        self._reader = reader

    def _read(self, *, enabled_only: bool) -> list[LLMEndpointSpec]:
        return _catalogue(self._reader.catalog(enabled_only))

    def get(self, endpoint_id: str) -> LLMEndpointSpec | None:
        identity = str(endpoint_id or "").strip()
        return next((item for item in self.list_all() if item.endpoint_id == identity), None) if identity else None

    def upsert(self, **payload: Any) -> LLMEndpointSpec:
        raise PermissionError("native role endpoint catalogue is read-only")

    def ensure_defaults(self, payloads: list[dict[str, Any]] | tuple[dict[str, Any], ...]) -> None:
        raise PermissionError("native role endpoint catalogue is read-only")

    def delete(self, endpoint_id: str) -> bool:
        raise PermissionError("native role endpoint catalogue is read-only")


class NativeRoleSettingsRepository(RuntimeSettingRepository):
    def __init__(self, reader: _Reader) -> None:
        self._reader = reader

    def get(self, setting_key: str) -> str | None:
        return _setting(self._reader.setting(setting_key))

    def set(self, setting_key: str, setting_value: str) -> PalRuntimeSettingModel:
        raise PermissionError("native role model settings are read-only")

    def delete(self, setting_key: str) -> bool:
        raise PermissionError("native role model settings are read-only")

    def ensure_defaults(self) -> None:
        raise PermissionError("native role model settings are read-only")


@dataclass(frozen=True)
class RoleModelCapture:
    endpoints: tuple[LLMEndpointSpec, ...]
    settings: Mapping[str, str | None]
    source: object = field(compare=False, repr=False)


class _NativeModelData:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        self._reader_factory = bind_native_factory(lambda: ((native.ROLE_MODEL_READ_ENABLED,), native.RoleModelRead),
                                      (1,), "native role model configuration contract unavailable")
        self.resolve_effort_setting = bind_native_factory(
            lambda: ((native.MODEL_EFFORT_SETTINGS_OWNER_ENABLED,), native.resolve_effort_setting),
            (1,), "native role model effort contract unavailable",
        )
        self._settings_factory = bind_role_settings(module)
        self.endpoint_view_factory = bind_role_endpoint_view(module)
        self.project_output = NativeRoleOutputProjection(module)
        self.identity_policy = NativeSemanticIdentityPolicy(module)

    def _admit_reader(self, database_path: Path) -> None:
        self._database_path = database_path
        self._reader = self._reader_factory(1, str(database_path))
        _setting(self._reader.status())
        self.endpoint_repository = NativeRoleEndpointRepository(self._reader)
        self.settings_repository = NativeRoleSettingsRepository(self._reader)

    def capture(self) -> RoleModelCapture:
        raw_catalogue, (status, previous, current) = self._reader.capture()
        endpoints = tuple(_catalogue(raw_catalogue))
        _setting(status)
        expected = (ACTIVE_LLM_ENDPOINT_SETTING_KEY, *(_think_level_setting_key(item.endpoint_id) for item in endpoints))
        if previous or tuple(key for key, _ in current) != expected:
            raise RuntimeError("native role model capture receipt mismatch")
        return RoleModelCapture(endpoints, MappingProxyType(dict(current)), self)

    def local_settings(self, capture: RoleModelCapture) -> NativeRoleSettingsSnapshot:
        if capture.source is not self:
            raise ValueError("role settings capture belongs to a different owner")
        return NativeRoleSettingsSnapshot(self._settings_factory, self._database_path, capture.settings)



class NativeRoleModelData(_NativeModelData):
    def __init__(self, module: object, database_path: Path) -> None:
        super().__init__(module)
        self.receipt_guard_factory = bind_native_semantic_receipt_factory(module)
        self.auxiliary_guard_factory = bind_native_semantic_auxiliary_factory(module)
        self._admit_reader(database_path)


class NativeManagerModelData(_NativeModelData):
    """Read-only current facts and private local settings, never an admission decision."""

    def __init__(self, module: object, database_path: Path) -> None:
        native = cast(_Module, module)
        require_native_version(lambda: native.ROLE_MODEL_OBSERVE_ENABLED, 1,
                               "native manager model observation contract unavailable")
        super().__init__(module)
        self._admit_reader(database_path)
        self._observe = bind_native_factory(
            lambda: ((native.ROLE_MODEL_OBSERVE_ENABLED,), self._reader.observe_endpoint),
            (1,), "native manager model observation contract unavailable",
        )
        self.endpoint_admission = NativeRoleEndpointAdmission(module, observe=self.observe_endpoint,
            project_output=self.project_output, identity=self.identity_policy)

    def observe_endpoint(self, identity: str, *, include_aliases: bool, read_active: bool
                        ) -> tuple[LLMEndpointSpec | None, str | None, tuple[LLMEndpointSpec, ...]]:
        raw_catalogue, (status, previous, current) = self._observe(identity, include_aliases, read_active)
        endpoints = tuple(_catalogue(raw_catalogue))
        _setting(status)
        expected = (ACTIVE_LLM_ENDPOINT_SETTING_KEY,) if read_active else ()
        if previous or tuple(key for key, _ in current) != expected:
            raise RuntimeError("native manager model observation receipt mismatch")
        if not include_aliases and (len(endpoints) > 1 or any(item.endpoint_id != identity for item in endpoints)):
            raise RuntimeError("native manager model observation endpoint mismatch")
        configured = next((item for item in endpoints if item.endpoint_id == identity), None)
        return configured, current[0][1] if read_active else None, endpoints if include_aliases else ()
