"""Process-lifetime model tool contract, distinct from the live registry.

A mount may add an indirect route or replace a compatible existing direct
route. Withdrawal is never delayed by the model's immutable schema.
"""
from __future__ import annotations

import json
from dataclasses import dataclass
from enum import IntEnum
from typing import TYPE_CHECKING, Any, Callable, Protocol, cast

from pal.shared.json_values import freeze_json_mapping, thaw_json
from pal.shared.tool_protocol import NativeFrozenTools, ToolDefinitionIR

if TYPE_CHECKING:
    from pal.execution.tool_registry import ToolRegistryGeneration

SurfaceRows = tuple[tuple[str, str, str], ...]


class SurfaceCode(IntEnum):
    OK = 0
    INVALID_MANIFEST = 1
    NEW_DIRECT = 2
    INCOMPATIBLE = 3


class SurfaceContractError(ValueError):
    def __init__(self, code: SurfaceCode, alias: str) -> None:
        super().__init__(f"frozen tool surface: {code.name.lower()} {alias!r}; use indirect invocation or restart Pal")
        self.code = code
        self.alias = alias


class NativeSurfaceBinding(Protocol):
    def status(self) -> tuple[int, str]: ...
    def validate(self, rows: SurfaceRows) -> tuple[int, str]: ...
    def contracts(self) -> tuple[int, tuple[str, ...]]: ...


class _ModelSurfaceBinding(Protocol):
    def model_tools(self) -> tuple[int, str, object | None]: ...


SurfaceConstructor = Callable[[SurfaceRows], NativeSurfaceBinding]


@dataclass(frozen=True)
class _NativeSurfaceFactory:
    construct: SurfaceConstructor
    model_tools_enabled: bool

    def __call__(self, rows: SurfaceRows) -> NativeSurfaceBinding:
        return self.construct(rows)


class NativeSurfaceModule(Protocol):
    FROZEN_MODEL_TOOLS_ENABLED: int
    FROZEN_TOOL_SURFACE_ENABLED: int
    FrozenToolSurface: SurfaceConstructor


def native_surface_constructor(module: object) -> SurfaceConstructor:
    binding = cast(NativeSurfaceModule, module)
    if binding.FROZEN_TOOL_SURFACE_ENABLED != 1:
        raise RuntimeError("native tool surface capability is unavailable")
    try:
        enabled = binding.FROZEN_MODEL_TOOLS_ENABLED
    except AttributeError:
        enabled = 0  # Older manifest-only ABI.
    return _NativeSurfaceFactory(binding.FrozenToolSurface, enabled == 1)


def _canonical(value: Any) -> str:
    return json.dumps(thaw_json(value), sort_keys=True, ensure_ascii=False, separators=(",", ":"), allow_nan=False)


def _rows(generation: ToolRegistryGeneration) -> SurfaceRows:
    rows = []
    for alias in sorted((*generation.direct_aliases, *generation.indirect_aliases)):
        provider = generation.provider_specs.get(alias)
        if provider is None:
            rows.append((alias, "indirect", ""))
            continue
        record = generation.direct_aliases.get(alias) or generation.indirect_aliases[alias]
        # Authored execution mode, schema and canonical binding must agree.
        # Description contains optional discovery hints and is frozen as a
        # separate presentation value, not regenerated on a new mount.
        signature = _canonical([record.canonical_path, record.native_function,
            record.execution.model_dump(mode="json", exclude={"is_parallel_safe"}), record.input_schema, record.output_schema, provider["function"]["input_schema"]])
        rows.append((alias, signature, _canonical(provider)))
    return tuple(rows)


def _check(receipt: tuple[int, str]) -> None:
    code, alias = receipt
    status = SurfaceCode(code)
    if status is not SurfaceCode.OK:
        raise SurfaceContractError(status, alias)


class FrozenToolSurface:
    """An immutable snapshot, constructed once at the Bootstrap boundary.

    Native mode owns the authoritative manifest and candidate policy in C++.
    The Python-facing values are detached, immutable compatibility views.
    """
    def __init__(self, generation: ToolRegistryGeneration, constructor: SurfaceConstructor | None = None) -> None:
        rows = _rows(generation)
        self._native = constructor(rows) if constructor is not None else None
        self._signatures: dict[str, str] = {}
        expected = tuple(provider for _, _, provider in rows if provider)
        if self._native is not None:
            _check(self._native.status())
            code, encoded = self._native.contracts()
            if code != 0 or encoded != expected:
                raise RuntimeError("native frozen tool surface receipt changed its manifest")
        else:
            self._signatures = {alias: signature for alias, signature, provider in rows if provider}
            encoded = expected
        self._contracts = tuple(freeze_json_mapping(json.loads(payload)) for payload in encoded)
        self._definitions = tuple(ToolDefinitionIR(str(contract["function"]["name"]),
            str(contract["function"]["description"]), contract["function"]["input_schema"]) for contract in self._contracts)

        self.native_tools: NativeFrozenTools | None = None
        if isinstance(constructor, _NativeSurfaceFactory) and constructor.model_tools_enabled and self._definitions:
            status, diagnostic, pin = cast(_ModelSurfaceBinding, self._native).model_tools()
            if status != 0 or pin is None:
                raise RuntimeError(f"native frozen tool definitions rejected ({status}): {diagnostic}")
            self.native_tools = NativeFrozenTools(self._definitions, pin)

    def definitions(self) -> tuple[ToolDefinitionIR, ...]:
        return self._definitions

    def contracts(self) -> list[dict[str, Any]]:
        return [thaw_json(contract) for contract in self._contracts]

    def validate(self, generation: ToolRegistryGeneration) -> None:
        rows = _rows(generation)
        if self._native is not None:
            _check(self._native.validate(rows))
            return
        for alias, signature, provider in rows:
            old = self._signatures.get(alias)
            if old is None and provider:
                raise SurfaceContractError(SurfaceCode.NEW_DIRECT, alias)
            if old is not None and (not provider or signature != old):
                raise SurfaceContractError(SurfaceCode.INCOMPATIBLE, alias)
