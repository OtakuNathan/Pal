"""The LLM module's persisted runtime settings port."""
from __future__ import annotations

from contextlib import AbstractContextManager
from dataclasses import dataclass
from typing import Any, Protocol

from pal.shared.ports import PortKey


SettingsKeys = tuple[str, ...]
SettingsSnapshot = tuple[tuple[str, str | None], ...]
SettingsWrites = tuple[tuple[str, str], ...]


@dataclass(frozen=True, slots=True)
class SettingsChange:
    previous: SettingsSnapshot
    current: SettingsSnapshot


class RuntimeSettingsAccess(Protocol):
    def get(self, setting_key: str, /) -> str | None: ...
    def set(self, setting_key: str, setting_value: str, /) -> Any: ...
    def selection_transaction(self) -> AbstractContextManager[Any]: ...


class RuntimeSettingsPort(RuntimeSettingsAccess, Protocol):
    def snapshot(self, keys: SettingsKeys, /) -> SettingsSnapshot: ...
    def patch_snapshot(self, keys: SettingsKeys, writes: SettingsWrites, /) -> SettingsChange: ...


class ModelSelectionSettingsPort(RuntimeSettingsPort, Protocol):
    """Settings owned by one model runtime, persisted or deliberately local."""

    def get_active_llm_endpoint_id(self) -> str | None: ...
    def set_active_llm_endpoint_id(self, endpoint_id: str) -> object: ...
    def get_think_level(self, endpoint_id: str) -> str | None: ...
    def set_think_level(self, endpoint_id: str, think_level: str) -> object: ...


LLM_SETTINGS = PortKey[RuntimeSettingsPort]("llm:settings", RuntimeSettingsPort)
