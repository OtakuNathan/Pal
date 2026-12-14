"""Detached Native replay catalogue projection from mounted SO descriptor facts."""
from __future__ import annotations

from collections.abc import Callable, Mapping
from dataclasses import dataclass
from types import MappingProxyType
from typing import Any, Protocol, cast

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
    MODEL_CONFIGURATION_IDENTITY_ENABLED: int
    def compile_model_configuration_identity(self, value: tuple[dict[str, Any], str, tuple[_Binding, ...]]) -> tuple[int, str]: ...
    def compile_model_replay_catalogue(self, rows: tuple[_Row, ...]) -> tuple[int, tuple[_Selection, ...]]: ...


def same_frozen_config_json(left: object, right: object) -> bool:
    """Compare exact JSON spelling facts, not Python's bool/int/float equality.

    Unsupported (potentially mutable or user-authored) values cannot select a
    cache hit. The digest's existing cold encoder remains authoritative.
    """
    kind = type(left)
    if kind is not type(right):
        return False
    if kind is MappingProxyType:
        left_map, right_map = cast(Mapping[object, object], left), cast(Mapping[object, object], right)
        return (len(left_map) == len(right_map) and all(type(k) is str for k in right_map)
                and all(type(k) is str and k in right_map and same_frozen_config_json(v, right_map[k])
                        for k, v in left_map.items()))
    if kind is tuple:
        left_items, right_items = cast(tuple[object, ...], left), cast(tuple[object, ...], right)
        return len(left_items) == len(right_items) and all(same_frozen_config_json(a, b) for a, b in zip(left_items, right_items))
    if kind is float:
        return cast(float, left).hex() == cast(float, right).hex()
    if kind in (str, int, bool, type(None)):
        return left == right
    return False


@dataclass(frozen=True, slots=True)
class NativeReplayCatalogueView:
    specs: Mapping[str, LLMEndpointSpec]
    selections: Mapping[str, _Selection]
    configurations: Mapping[str, tuple[str, str]]

    def selection(self, endpoint: object) -> _Selection:
        spec = LLMEndpointSpec.from_value(endpoint)
        expected = self.specs.get(spec.endpoint_id)
        if expected is None or (expected is not spec and (expected != spec or not same_frozen_config_json(expected.capabilities_blob, spec.capabilities_blob))):
            raise LLMEndpointSpecStaleError("native replay catalogue endpoint changed outside publication")
        return self.selections[spec.endpoint_id]

    def configuration(self, endpoint: object, adapter: str,
                      bindings: tuple[_Binding, ...] | None = None) -> str:
        identity, published, _ = self.selection(endpoint)
        if bindings is not None and bindings != published:
            raise LLMEndpointSpecStaleError("native catalogue replay bindings changed outside publication")
        expected, digest = self.configurations[identity]
        if expected != adapter:
            raise LLMEndpointSpecStaleError("native catalogue adapter changed outside publication")
        return digest

    def bindings(self, endpoint: object) -> list[list[str]]:
        return [list(binding) for binding in self.selection(endpoint)[1]]


class NativeReplayCatalogueCompiler:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        self._compile = bind_native_factory(
            lambda: ((native.MODEL_REPLAY_COMPATIBILITY_VIEW_ENABLED,), native.compile_model_replay_catalogue),
            (1,), "native model replay catalogue unavailable",
        )

        self._identity = bind_native_factory(
            lambda: ((native.MODEL_CONFIGURATION_IDENTITY_ENABLED,), native.compile_model_configuration_identity),
            (1,), "native model configuration identity unavailable",
        )

    def compile(self, entries: tuple[tuple[LLMEndpointSpec, ReplayAssemblyFacts, str], ...],
                route_identity: Callable[[object], str]) -> NativeReplayCatalogueView:
        rows: list[_Row] = []
        for spec, assembly, _ in entries:
            image = spec.native_model
            rows.append((spec.endpoint_id, spec.model_id, str(spec.wire_shape), route_identity(spec),
                         assembly.assembly, assembly.base_url, spec.auth_kind, spec.credential_ref,
                         assembly.access_profile, assembly.family, image.replay_contract if image is not None else None,
                         tuple(spec.capabilities_blob.get("replay_endpoint_aliases", {}).items())))
        code, selected = self._compile(tuple(rows))
        identities = tuple(spec.endpoint_id for spec, _, _ in entries)
        if code != 0 or len(set(identities)) != len(identities) or tuple(row[0] for row in selected) != identities:
            raise LLMTransportError("native model replay catalogue refused")
        specs = {spec.endpoint_id: spec for spec, _, _ in entries}
        for endpoint, bindings, aliases in selected:
            spec = specs[endpoint]
            if ((str(spec.wire_shape), endpoint, spec.model_id) not in bindings
                    or len(set(bindings)) != len(bindings) or len(set(aliases)) != len(aliases)):
                raise LLMTransportError("native model replay catalogue receipt mismatch")
        selections = {row[0]: row for row in selected}
        configurations = {}
        for spec, _, adapter in entries:
            code, digest = self._identity((spec.to_payload(), adapter, selections[spec.endpoint_id][1]))
            if code != 0 or len(digest) != 64 or any(ch not in "0123456789abcdef" for ch in digest):
                raise LLMTransportError("native model configuration identity refused")
            configurations[spec.endpoint_id] = (adapter, digest)
        return NativeReplayCatalogueView(MappingProxyType(specs), MappingProxyType(selections),
                                         MappingProxyType(configurations))
