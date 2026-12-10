"""Detached Native replay catalogue projection from mounted SO descriptor facts."""
from __future__ import annotations

from collections.abc import Callable, Mapping
from dataclasses import dataclass
from types import MappingProxyType
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.transport_contracts import LLMEndpointSpecStaleError, LLMTransportError


@dataclass(frozen=True, slots=True)
class ReplayAssemblyFacts:
    assembly: str
    base_url: str
    access_profile: str
    family: str


_Binding = tuple[str, str, str]
_Row = tuple[str, str, str, str, str, str, str, str, str, str, str | None, tuple[tuple[str, str], ...]]
_Selection = tuple[str, tuple[_Binding, ...], tuple[str, ...]]


class _Module(Protocol):
    MODEL_REPLAY_COMPATIBILITY_VIEW_ENABLED: int
    def compile_model_replay_catalogue(self, rows: tuple[_Row, ...]) -> tuple[int, tuple[_Selection, ...]]: ...


@dataclass(frozen=True, slots=True)
class NativeReplayCatalogueView:
    specs: Mapping[str, LLMEndpointSpec]
    selections: Mapping[str, _Selection]

    def selection(self, endpoint: object) -> _Selection:
        spec = LLMEndpointSpec.from_value(endpoint)
        expected = self.specs.get(spec.endpoint_id)
        if expected is None or (expected is not spec and expected != spec):
            raise LLMEndpointSpecStaleError("native replay catalogue endpoint changed outside publication")
        return self.selections[spec.endpoint_id]

    def bindings(self, endpoint: object) -> list[list[str]]:
        return [list(binding) for binding in self.selection(endpoint)[1]]


class NativeReplayCatalogueCompiler:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        self._compile = bind_native_factory(
            lambda: ((native.MODEL_REPLAY_COMPATIBILITY_VIEW_ENABLED,), native.compile_model_replay_catalogue),
            (1,), "native model replay catalogue unavailable",
        )

    def compile(self, entries: tuple[tuple[LLMEndpointSpec, ReplayAssemblyFacts], ...],
                route_identity: Callable[[object], str]) -> NativeReplayCatalogueView:
        rows: list[_Row] = []
        for spec, assembly in entries:
            image = spec.native_model
            rows.append((spec.endpoint_id, spec.model_id, str(spec.wire_shape), route_identity(spec),
                         assembly.assembly, assembly.base_url, spec.auth_kind, spec.credential_ref,
                         assembly.access_profile, assembly.family, image.replay_contract if image is not None else None,
                         tuple(spec.capabilities_blob.get("replay_endpoint_aliases", {}).items())))
        code, selected = self._compile(tuple(rows))
        identities = tuple(spec.endpoint_id for spec, _ in entries)
        if code != 0 or len(set(identities)) != len(identities) or tuple(row[0] for row in selected) != identities:
            raise LLMTransportError("native model replay catalogue refused")
        specs = {spec.endpoint_id: spec for spec, _ in entries}
        for endpoint, bindings, aliases in selected:
            spec = specs[endpoint]
            if ((str(spec.wire_shape), endpoint, spec.model_id) not in bindings
                    or len(set(bindings)) != len(bindings) or len(set(aliases)) != len(aliases)):
                raise LLMTransportError("native model replay catalogue receipt mismatch")
        return NativeReplayCatalogueView(MappingProxyType(specs),
                                         MappingProxyType({row[0]: row for row in selected}))
