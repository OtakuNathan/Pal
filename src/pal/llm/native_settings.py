"""Typed cold settings operations, owned by the native model storage lane."""
from __future__ import annotations

from enum import IntEnum
from pathlib import Path
from typing import Protocol

from pal.foundation import utc_now


class SettingsCode(IntEnum):
    OK = 0
    UNAVAILABLE = 1
    INVALID = 2
    STORAGE = 3
    STALE = 4
    BUSY = 5


class SettingsExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


class SettingsKind(IntEnum):
    ACTIVE = 0
    EFFORT = 1


SettingsCommand = (
    tuple[int, str] | tuple[int, int, str] | tuple[int, int, str, str, str]
    | tuple[int, str | None, str, str, str]
)
SettingsReceipt = tuple[int, int, int, int, str | None]


class ModelSettingsHost(Protocol):
    owns_settings_store: bool
    def apply_settings(self, value: SettingsCommand) -> SettingsReceipt: ...


class NativeSettingsError(RuntimeError):
    def __init__(self, status: SettingsCode, sqlite_code: int, cleanup_code: int, extent: SettingsExtent):
        self.status, self.sqlite_code, self.cleanup_code, self.extent = status, sqlite_code, cleanup_code, extent
        if status is SettingsCode.STALE:
            reason = "Active model configuration changed during selection."
        else:
            reason = f"native model settings {status.name.lower()}"
        super().__init__(f"{reason} (sqlite={sqlite_code}, cleanup={cleanup_code}, extent={extent.name.lower()})")


class NativeRuntimeSettingsRepository:
    """No duplicate Python settings authority; the database remains durable truth."""

    def __init__(self, host: ModelSettingsHost, database: Path) -> None:
        if not host.owns_settings_store:
            raise RuntimeError("native model settings store contract unavailable")
        self._host = host
        self._call((0, str(database.resolve())))

    def _call(self, value: SettingsCommand, *, commit: bool = False) -> str | None:
        code, sqlite_code, cleanup, applied, result = self._host.apply_settings(value)
        status, extent = SettingsCode(code), SettingsExtent(applied)
        if status is not SettingsCode.OK:
            raise NativeSettingsError(status, sqlite_code, cleanup, extent)
        if commit != (extent is SettingsExtent.COMMITTED) or extent is SettingsExtent.UNKNOWN:
            raise NativeSettingsError(SettingsCode.INVALID, sqlite_code, cleanup, extent)
        return result

    def get_active_llm_endpoint_id(self) -> str | None:
        value = (self._call((1, int(SettingsKind.ACTIVE), "")) or "").strip()
        return value or None

    def set_active_llm_endpoint_id(self, endpoint_id: str) -> None:
        self._call((2, int(SettingsKind.ACTIVE), "", str(endpoint_id).strip(), utc_now()), commit=True)

    @staticmethod
    def _endpoint(endpoint_id: str) -> str:
        endpoint = str(endpoint_id or "").strip()
        if not endpoint:
            raise ValueError("endpoint_id must be non-empty")
        return endpoint

    def get_think_level(self, endpoint_id: str) -> str | None:
        return self._call((1, int(SettingsKind.EFFORT), self._endpoint(endpoint_id)))

    def set_think_level(self, endpoint_id: str, think_level: str) -> None:
        level = str(think_level or "").strip()
        if not level:
            raise ValueError("think_level must be non-empty")
        self._call((2, int(SettingsKind.EFFORT), self._endpoint(endpoint_id), level, utc_now()), commit=True)

    def commit_selection(self, expected: str | None, target: str, effort: str) -> None:
        level = str(effort or "").strip()
        if not level:
            raise ValueError("think_level must be non-empty")
        self._call((3, expected, self._endpoint(target), level, utc_now()), commit=True)

    def ensure_defaults(self) -> None:
        # Provisioning has already prepared the schema, as in the legacy
        # repository; a missing active setting is not silently invented.
        return None
