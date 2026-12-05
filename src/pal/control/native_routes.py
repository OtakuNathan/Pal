"""Human-only native route authority with owner-local callback payloads.

The C++ registry selects (mount, slot). Python only owns the opaque callbacks;
the model execution namespace has no access to this registry.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
from enum import IntEnum
from typing import Protocol, cast

from pal.control.contracts import ControlCommandSpec, ControlInteractionSpec


class ControlRouteKind(IntEnum):
    COMMAND = 0
    INTERACTION = 1
    ACTION = 2


class _RoutesPort(Protocol):
    def install(self, contribution: tuple[str, tuple[tuple[int, str, int], ...]]) -> tuple[int, int, int]: ...
    def withdraw(self, mount: int) -> tuple[int, int, int]: ...
    def resolve(self, query: tuple[int, str]) -> tuple[int, int, int]: ...
    def matches(self, exact: tuple[int, str, int, int]) -> bool: ...


class _ModulePort(Protocol):
    CONTROL_ROUTES_ENABLED: int

    def HumanControlRoutes(self, version: int) -> _RoutesPort: ...


@dataclass(frozen=True, slots=True)
class BoundControlRoute:
    kind: ControlRouteKind
    key: str
    mount: int
    slot: int
    payload: object


class NativeControlRoutes:
    def __init__(self, module: object) -> None:
        port = cast(_ModulePort, module)
        if port.CONTROL_ROUTES_ENABLED != 1:
            raise RuntimeError("native human-control routes unavailable")
        self._owner = port.HumanControlRoutes(1)
        self._payloads: dict[int, tuple[object, ...]] = {}
        self.generation = 0

    def install(self, owner: str, commands: tuple[ControlCommandSpec, ...],
                interactions: tuple[ControlInteractionSpec, ...],
                actions: dict[str, object]) -> int | None:
        payloads: list[object] = []
        declarations: list[tuple[int, str, int]] = []
        for spec in commands:
            normalized = replace(spec, usage=spec.usage or f"/{spec.name}",
                                 panel_label=spec.panel_label or spec.name)
            payloads.append(normalized)
            declarations.extend((int(ControlRouteKind.COMMAND), key, len(payloads))
                                for key in (spec.name, *spec.aliases))
        for spec in interactions:
            payloads.append(spec)
            declarations.append((int(ControlRouteKind.INTERACTION), spec.action_key, len(payloads)))
        for key, spec in actions.items():
            payloads.append(spec)
            declarations.append((int(ControlRouteKind.ACTION), key.strip(), len(payloads)))
        if not declarations:
            return None
        values = tuple(payloads)
        code, revision, mount = self._owner.install((owner, tuple(declarations)))
        if code in (1, 10):
            raise ValueError(f"invalid or conflicting native control contribution for {owner}")
        if code != 0 or mount <= 0 or revision != self.generation + 1:
            raise RuntimeError(f"native control publication failed (code={code}, revision={revision})")
        self._payloads[mount] = values
        self.generation = revision
        return mount

    def withdraw(self, mount: int) -> None:
        code, revision, removed = self._owner.withdraw(mount)
        if code != 0 or removed != mount or revision != self.generation + 1:
            raise RuntimeError(f"native control withdrawal failed (code={code}, revision={revision})")
        del self._payloads[mount]
        self.generation = revision

    def resolve(self, kind: ControlRouteKind, key: str) -> BoundControlRoute | None:
        code, mount, slot = self._owner.resolve((int(kind), key))
        if code == 9:
            return None
        if code != 0:
            raise RuntimeError(f"native control lookup failed (code={code})")
        payloads = self._payloads.get(mount)
        if payloads is None or not 1 <= slot <= len(payloads):
            raise RuntimeError("native control route has no exact callback payload")
        return BoundControlRoute(kind, key, mount, slot, payloads[slot - 1])

    def matches(self, route: BoundControlRoute) -> bool:
        return self._owner.matches((int(route.kind), route.key, route.mount, route.slot))
