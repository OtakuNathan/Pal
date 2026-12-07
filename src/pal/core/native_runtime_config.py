"""Cold Portal converter for the native typed runtime configuration."""
from __future__ import annotations

import logging
from enum import IntEnum
from typing import Any, Protocol, cast

LOGGER = logging.getLogger(__name__)


class ConfigLoadCode(IntEnum):
    LOADED = 0
    MISSING = 1
    UNREADABLE = 2
    MALFORMED = 3


class ConfigFieldCode(IntEnum):
    INVALID_SECTION = 0
    INVALID_VALUE = 1
    DROPPED_ENTRY = 2


ConfigValue = int | float | str | tuple[float, ...] | tuple[str, ...]
ConfigReceipt = tuple[int, int, int, dict[str, ConfigValue], tuple[tuple[str, int], ...]]


class ConfigBinding(Protocol):
    def read(self) -> ConfigReceipt: ...


class ConfigModule(Protocol):
    RUNTIME_CONFIG_ENABLED: int
    RUNTIME_CONFIG_OWNER_ENABLED: int
    def RuntimeConfiguration(self, path: str) -> ConfigBinding: ...


class NativeRuntimeConfiguration:
    """Owns a single immutable native startup configuration for this resident."""

    def __init__(self, module: object, path: str) -> None:
        native = cast(ConfigModule, module)
        if (getattr(native, "RUNTIME_CONFIG_ENABLED", 0) != 1
                or getattr(native, "RUNTIME_CONFIG_OWNER_ENABLED", 0) != 1
                or not callable(getattr(native, "RuntimeConfiguration", None))):
            raise RuntimeError("native runtime configuration owner contract unavailable")
        self._owner = native.RuntimeConfiguration(path)

    def receipt(self) -> ConfigReceipt:
        return self._owner.read()

    def values(self) -> dict[str, Any]:
        return _config_values(self.receipt())


def native_config_values(module: object, path: str) -> dict[str, Any]:
    # Explicit one-shot detached value converter for callers that do not own
    # a resident lifetime. Production composition retains the native owner.
    return NativeRuntimeConfiguration(module, path).values()


def _config_values(receipt: ConfigReceipt) -> dict[str, Any]:
    code, line, column, values, diagnostics = receipt
    status = ConfigLoadCode(code)
    # The existing configuration policy permits missing/corrupt documents to
    # use defaults; the native receipt makes that decision visible instead
    # of presenting a failed parse as successful configuration loading.
    if status not in (ConfigLoadCode.LOADED, ConfigLoadCode.MISSING):
        LOGGER.warning("native runtime configuration %s at %d:%d; using declared defaults",
                       status.name.lower(), line, column)
    if diagnostics:
        LOGGER.warning("native runtime configuration normalized fields: %s",
                       ", ".join(f"{name}:{ConfigFieldCode(reason).name.lower()}" for name, reason in diagnostics))
    return dict(values)
