"""Immutable Native view of the role/Manager's captured model catalogue."""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass, field
from enum import IntEnum
from typing import Protocol, cast

from pal.bunshin.llm_output_budget import BunshinEndpointResolver
from pal.foundation.native_contracts import bind_native_factory
from pal.llm.context_budget import OUTPUT_LIMIT
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.models import LLMEndpointModel


_CEILING = (1 << 64) - 1
_Rows = tuple[tuple[str, bool, int | None, int | None], ...]


class _Limit(IntEnum):
    NONE = 0
    OUTPUT = 1
    CONTEXT = 2


class _View(Protocol):
    def status(self) -> int: ...
    def lookup(self, identity: str, vision: bool) -> tuple[int, int | None, int]: ...
    def output(self, value: tuple[str, int | None, int]) -> tuple[int, int]: ...


class _Module(Protocol):
    ROLE_ENDPOINT_VIEW_ENABLED: int
    def RoleEndpointView(self, version: int, rows: _Rows) -> _View: ...


def bind_role_endpoint_view(module: object) -> Callable[[int, _Rows], _View]:
    native = cast(_Module, module)
    return bind_native_factory(lambda: ((native.ROLE_ENDPOINT_VIEW_ENABLED,), native.RoleEndpointView),
                               (1,), "native local model catalogue view unavailable")


def _cap(value: int | None) -> int | None:
    return None if value is None else min(int(value), _CEILING)


@dataclass
class NativeRoleEndpointResolver(BunshinEndpointResolver):
    view_factory: Callable[[int, _Rows], _View] = field(kw_only=True, repr=False)
    _view: _View = field(init=False, repr=False)
    _bound: tuple[LLMEndpointSpec, ...] = field(init=False, repr=False)

    def __post_init__(self) -> None:
        if self.initial_capture is None:
            raise RuntimeError("native local model view requires an exact captured catalogue")
        super().__post_init__()

    def publish(self, candidate: tuple[LLMEndpointModel | LLMEndpointSpec, ...]) -> None:
        # Install a complete view only after all detached specs and the
        # native row/index contract have been admitted.
        specs = tuple(LLMEndpointSpec.from_value(item) for item in candidate)
        if any(not item.enabled for item in specs):
            raise RuntimeError("native local model catalogue requires enabled endpoints")
        view = self.view_factory(1, tuple(
            (item.endpoint_id, item.supports_vision, _cap(item.max_output_tokens), _cap(item.context_window))
            for item in specs
        ))
        if view.status() != 0:
            raise RuntimeError("native local model catalogue view refused")
        self._view, self._bound, self.endpoints = view, specs, specs

    def _owner(self) -> _View:
        if self.endpoints is not self._bound:
            raise RuntimeError("native local model catalogue snapshot changed outside publication")
        return self._view

    def _lookup(self, identity: str, vision: bool) -> tuple[LLMEndpointSpec | None, _Limit]:
        code, index, source = self._owner().lookup(identity, vision)
        if code != 0:
            raise RuntimeError("native local model catalogue lookup refused")
        limit = _Limit(source)
        if index is None:
            if limit is not _Limit.NONE:
                raise RuntimeError("native local model catalogue lookup omitted its endpoint")
            return None, limit
        if not 0 <= index < len(self._bound) or self._bound[index].endpoint_id != identity:
            raise RuntimeError("native local model catalogue endpoint receipt mismatch")
        return self._bound[index], limit

    def lookup(self, identity: str, *, requires_vision: bool = False) -> LLMEndpointSpec | None:
        return self._lookup(identity, requires_vision)[0]

    def output_limit(self, identity: str) -> int | None:
        endpoint, source = self._lookup(identity, False)
        if endpoint is None or source is _Limit.NONE:
            return None
        # The native view selects the source. The detached DTO preserves
        # its exact integer, including a local override beyond uint64.
        value = endpoint.max_output_tokens if source is _Limit.OUTPUT else endpoint.context_window
        if value is None:
            raise RuntimeError("native local model catalogue output source mismatch")
        return value

    def output_budget(self, identity: str, requested: int | None, fallback: int | None) -> int:
        if requested is not None and requested < 1:
            raise ValueError("Requested output budget must be positive")
        if fallback is None:
            if requested is None and self.output_limit(identity) is None:
                raise AttributeError("runtime configuration has no fallback_max_output_tokens")
            fallback = OUTPUT_LIMIT
        if fallback < 1:
            raise ValueError("Fallback output budget must be positive")
        code, budget = self._owner().output((identity, _cap(requested), min(int(fallback), _CEILING)))
        if code != 0 or budget < 1:
            raise RuntimeError("native local model catalogue output budget refused")
        return budget
