"""Module-owned asynchronous configuration RPC operations."""
from collections.abc import Awaitable, Callable, Mapping
from dataclasses import dataclass
from typing import Any

ConfigurationHandler = Callable[[dict[str, Any]], Awaitable[dict[str, Any]]]
ConfigurationOperation = tuple[str, ConfigurationHandler]
ConfigurationOperations = Mapping[str, ConfigurationOperation]


@dataclass(frozen=True, slots=True)
class ConfigurationPublication:
    """Exact callback payloads for one module publication, not a name grant."""
    bindings: tuple[tuple[str, ConfigurationOperation], ...]

    @classmethod
    def prepare(cls, module: str, handlers: Mapping[str, ConfigurationHandler]) -> "ConfigurationPublication":
        return cls(tuple((name, (module, handler)) for name, handler in handlers.items()))
