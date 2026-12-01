"""Portal adapter for an immutable native generation and opaque Python slots."""
from __future__ import annotations

from typing import TYPE_CHECKING, Callable, Protocol, TypeAlias, cast

from pal.execution.dispatch import (
    AliasRecords, BindingRecords, DispatchCode, DispatchError, DispatchFactory, ProviderSpecs,
)
from pal.execution.tool_facade import InvocationMode
from pal.shared.capability_forest import SINGLETON_TARGET

if TYPE_CHECKING:
    from pal.execution.tool_registry import CompiledToolRecord
    from pal.shared.capability_forest import BoundCapabilityAction

AliasEntry: TypeAlias = tuple[str, str, int, bool, int]
BindingEntry: TypeAlias = tuple[str, str, int]
Manifest: TypeAlias = tuple[int, tuple[AliasEntry, ...], tuple[BindingEntry, ...]]


class NativeRoutesBinding(Protocol):
    def build_receipt(self) -> tuple[int, str, int]: ...
    def resolve(self, alias: str, intent: int) -> tuple[int, str, int, int]: ...
    def select_model(self, exact_alias: str, alias: str) -> tuple[int, str, int, int, int]: ...
    def binding(self, canonical: str, target: str) -> tuple[int, str, int]: ...
    def canonical(self, alias: str) -> tuple[int, str, str]: ...
    def targets(self, canonical: str) -> tuple[int, str, tuple[str, ...]]: ...


class NativeDispatchModule(Protocol):
    EXECUTION_ROUTES_ENABLED: int
    ExecutionRoutes: Callable[[Manifest], NativeRoutesBinding]


def _code(operation: str, code: int, diagnostic: str, *accepted: DispatchCode) -> DispatchCode:
    try:
        status = DispatchCode(code)
    except ValueError as exc:
        raise RuntimeError("unknown native execution dispatch status") from exc
    if status is not DispatchCode.OK and status not in accepted:
        raise DispatchError(operation, status, diagnostic)
    return status


def _mode(value: int) -> InvocationMode:
    if value == 1:
        return InvocationMode.DIRECT
    if value == 2:
        return InvocationMode.INDIRECT
    raise RuntimeError("invalid native execution route mode")


def _mode_number(mode: InvocationMode) -> int:
    if mode is InvocationMode.DIRECT:
        return 1
    if mode is InvocationMode.INDIRECT:
        return 2
    raise RuntimeError("invalid execution route intent")


class NativeDispatch:
    """Native decides which immutable slot to use. Python retains only the
    corresponding callable/author-authored contract, not another lookup table.
    """

    def __init__(self, constructor: Callable[[Manifest], NativeRoutesBinding],
                 generation: int, direct: AliasRecords, indirect: AliasRecords,
                 bindings: BindingRecords, provider_specs: ProviderSpecs) -> None:
        records = tuple(direct.values()) + tuple(indirect.values())
        bound = tuple(bindings.items())
        manifest: Manifest = (
            generation,
            tuple((record.alias, record.canonical_path, _mode_number(record.execution.invocation_mode),
                   record.alias in provider_specs, i)
                  for i, record in enumerate(records, 1)),
            tuple((canonical, target, i) for i, ((canonical, target), _) in enumerate(bound, 1)),
        )
        self._native = constructor(manifest)
        code, diagnostic, receipt_generation = self._native.build_receipt()
        _code("compile", code, diagnostic)
        if receipt_generation != generation:
            raise RuntimeError("native execution generation receipt mismatch")
        self._records = records
        self._bindings = tuple(action for _, action in bound)

    def select(self, alias: str, mode: InvocationMode | None) -> tuple[DispatchCode, CompiledToolRecord | None]:
        receipt = self._native.resolve(alias, 0 if mode is None else _mode_number(mode))
        return self._selection(alias, mode, receipt)

    def _selection(self, alias: str, mode: InvocationMode | None,
                   receipt: tuple[int, str, int, int]) -> tuple[DispatchCode, CompiledToolRecord | None]:
        code, diagnostic, token, route_mode = receipt
        status = _code("resolve", code, diagnostic, DispatchCode.UNKNOWN_ALIAS, DispatchCode.WRONG_MODE)
        if status is DispatchCode.UNKNOWN_ALIAS:
            if token or route_mode:
                raise RuntimeError("native unknown-alias receipt carries a route")
            return status, None
        if not 0 < token <= len(self._records):
            raise RuntimeError("native execution route slot out of bounds")
        record = self._records[token - 1]
        if record.alias != alias or record.execution.invocation_mode is not _mode(route_mode):
            raise RuntimeError("native execution route identity mismatch")
        if (mode is None or record.execution.invocation_mode is mode) != (status is DispatchCode.OK):
            raise RuntimeError("native execution invocation-mode receipt mismatch")
        return status, record

    def select_model(self, exact_alias: str, alias: str) -> tuple[DispatchCode, CompiledToolRecord | None, InvocationMode]:
        code, diagnostic, token, route_mode, raw_intent = self._native.select_model(exact_alias, alias)
        intent = _mode(raw_intent)
        status, record = self._selection(alias, intent, (code, diagnostic, token, route_mode))
        return status, record, intent

    def binding(self, canonical: str, target: str) -> BoundCapabilityAction | None:
        code, diagnostic, token = self._native.binding(canonical, target)
        if _code("binding", code, diagnostic, DispatchCode.UNKNOWN_BINDING) is DispatchCode.UNKNOWN_BINDING:
            if token:
                raise RuntimeError("native missing binding receipt carries a slot")
            return None
        if not 0 < token <= len(self._bindings):
            raise RuntimeError("native execution binding slot out of bounds")
        binding = self._bindings[token - 1]
        if str(binding.canonical_path).strip() != canonical or str(binding.target_id or SINGLETON_TARGET) != target:
            raise RuntimeError("native execution binding identity mismatch")
        return binding

    def canonical(self, alias: str) -> str:
        code, diagnostic, canonical = self._native.canonical(alias)
        if _code("canonical", code, diagnostic, DispatchCode.UNKNOWN_ALIAS) is DispatchCode.UNKNOWN_ALIAS:
            return alias
        return canonical

    def targets(self, canonical: str) -> tuple[str, ...]:
        code, diagnostic, targets = self._native.targets(canonical)
        _code("targets", code, diagnostic, DispatchCode.UNKNOWN_BINDING)
        return targets


def native_dispatch_factory(module: object) -> DispatchFactory:
    binding = cast(NativeDispatchModule, module)
    try:
        enabled = binding.EXECUTION_ROUTES_ENABLED
        constructor = binding.ExecutionRoutes
    except AttributeError as exc:
        raise RuntimeError("native execution pilot requires a dispatch-enabled native extension") from exc
    if enabled != 1 or not callable(constructor):
        raise RuntimeError("native execution pilot requires a dispatch-enabled native extension")
    return lambda generation, direct, indirect, bindings, provider_specs: NativeDispatch(
        constructor, generation, direct, indirect, bindings, provider_specs,
    )
