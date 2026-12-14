"""Immutable routing contract; handlers and admission remain Execution effects."""
from __future__ import annotations

from enum import IntEnum
from typing import TYPE_CHECKING, Any, Callable, Mapping, Protocol, TypeAlias

from pal.execution.tool_facade import InvocationMode
from pal.shared.capability_forest import SINGLETON_TARGET

if TYPE_CHECKING:
    from pal.execution.tool_registry import CompiledToolRecord
    from pal.shared.capability_forest import BoundCapabilityAction


class DispatchCode(IntEnum):
    OK = 0
    INVALID_MANIFEST = 1
    DUPLICATE = 2
    UNKNOWN_ALIAS = 3
    WRONG_MODE = 4
    UNKNOWN_BINDING = 5
    INVALID_MODE = 6


class DispatchError(RuntimeError):
    def __init__(self, operation: str, code: DispatchCode, diagnostic: str) -> None:
        super().__init__(f"execution dispatch {operation} refused: {code.name.lower()}: {diagnostic}")
        self.code = code
        self.operation = operation


class DispatchPort(Protocol):
    def select(self, alias: str, mode: InvocationMode | None) -> tuple[DispatchCode, CompiledToolRecord | None]: ...
    def select_model(self, exact_alias: str, alias: str) -> tuple[DispatchCode, CompiledToolRecord | None, InvocationMode]: ...
    def binding(self, canonical: str, target: str) -> BoundCapabilityAction | None: ...
    def canonical(self, alias: str) -> str: ...
    def targets(self, canonical: str) -> tuple[str, ...]: ...


AliasRecords: TypeAlias = Mapping[str, "CompiledToolRecord"]
BindingRecords: TypeAlias = Mapping[tuple[str, str], "BoundCapabilityAction"]
ProviderSpecs: TypeAlias = Mapping[str, Any]
DispatchFactory: TypeAlias = Callable[[int, AliasRecords, AliasRecords, BindingRecords, ProviderSpecs], DispatchPort]


class PythonDispatch:
    """Legacy immutable generation mappings, selected only on the rollback path."""

    def __init__(self, generation: int, direct: AliasRecords, indirect: AliasRecords,
                 bindings: BindingRecords, provider_specs: ProviderSpecs) -> None:
        self._direct = direct
        self._indirect = indirect
        self._bindings = bindings
        self._provider_specs = provider_specs

    def select(self, alias: str, mode: InvocationMode | None) -> tuple[DispatchCode, CompiledToolRecord | None]:
        record = self._direct.get(alias) or self._indirect.get(alias)
        if record is None:
            return DispatchCode.UNKNOWN_ALIAS, None
        if mode is not None and record.execution.invocation_mode is not mode:
            return DispatchCode.WRONG_MODE, record
        return DispatchCode.OK, record

    def select_model(self, exact_alias: str, alias: str) -> tuple[DispatchCode, CompiledToolRecord | None, InvocationMode]:
        intent = (InvocationMode.INDIRECT
                  if exact_alias in self._provider_specs and exact_alias in self._indirect
                  else InvocationMode.DIRECT)
        code, record = self.select(alias, intent)
        return code, record, intent

    def binding(self, canonical: str, target: str) -> BoundCapabilityAction | None:
        return self._bindings.get((canonical, target))

    def canonical(self, alias: str) -> str:
        _, record = self.select(alias, None)
        return record.canonical_path if record is not None else alias

    def targets(self, canonical: str) -> tuple[str, ...]:
        return tuple(sorted(target for path, target in self._bindings
                            if path == canonical and target != SINGLETON_TARGET))
