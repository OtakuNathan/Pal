"""Human-only native route authority with owner-local callback payloads.

The C++ registry selects (mount, slot). Python only owns the opaque callbacks;
the model execution namespace has no access to this registry.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
from enum import IntEnum
from typing import Callable, Protocol, cast
from pal.control.native_lexer import NativeCommandLexer
from pal.foundation.native_contracts import bind_native_factory

from pal.control.contracts import CommandRegistryStatus, ControlCommandSpec, ControlInteractionSpec


class ControlRouteKind(IntEnum):
    COMMAND = 0
    INTERACTION = 1
    ACTION = 2


class _RoutesPort(Protocol):
    def install(self, contribution: tuple[str, tuple[tuple[int, str, int], ...]]) -> tuple[int, int, int]: ...
    def withdraw(self, mount: int) -> tuple[int, int, int]: ...
    def resolve(self, query: tuple[int, str]) -> tuple[int, int, int]: ...
    def matches(self, exact: tuple[int, str, int, int]) -> bool: ...
    def status(self) -> tuple[int, int, int, tuple[str, ...]]: ...
    def command_catalogue(self) -> tuple[int, int, tuple[tuple[str, tuple[str, ...], int, int], ...]]: ...
    def project_panel(self, rows: tuple[tuple[str, str, str], ...]) -> tuple[str, tuple[tuple[str, str], ...]]: ...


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
        factory = bind_native_factory(lambda: ((port.CONTROL_ROUTES_ENABLED,), port.HumanControlRoutes),
                                      (2,), "native human-control routes unavailable")
        self._owner = factory(2)
        try:
            methods = (self._owner.install, self._owner.withdraw, self._owner.resolve, self._owner.matches,
                       self._owner.command_catalogue, self._owner.project_panel, self._owner.status)
        except AttributeError as error:
            raise RuntimeError("native human-control command catalogue unavailable") from error
        if not all(callable(method) for method in methods):
            raise RuntimeError("native human-control command catalogue unavailable")
        self._payloads: dict[int, tuple[tuple[ControlRouteKind, object], ...]] = {}
        self.generation = 0
        self.catalog_changed: Callable[[], None] | None = None

    def notify_catalog(self) -> None:
        if self.catalog_changed is not None:
            self.catalog_changed()

    def commands(self) -> tuple[ControlCommandSpec, ...]:
        # The native committed catalogue is the only membership/order authority.
        # The facade attaches the original plugin-owned presentation values.
        code, revision, rows = self._owner.command_catalogue()
        if code != 0 or revision != self.generation:
            raise RuntimeError(f"native control catalogue unavailable (code={code}, revision={revision})")
        result: list[ControlCommandSpec] = []
        for name, aliases, mount, slot in rows:
            payloads = self._payloads.get(mount)
            if payloads is None or not 1 <= slot <= len(payloads):
                raise RuntimeError("native control catalogue has no exact callback payload")
            kind, payload = payloads[slot - 1]
            if (kind is not ControlRouteKind.COMMAND or not isinstance(payload, ControlCommandSpec)
                    or payload.name != name or payload.aliases != aliases):
                raise RuntimeError("native control catalogue declaration mismatch")
            result.append(payload)
        return tuple(result)

    def configuration_status(self) -> CommandRegistryStatus:
        code, revision, aliases, commands = self._owner.status()
        if code != 0 or revision != self.generation:
            raise RuntimeError(f"native control catalogue unavailable (code={code}, revision={revision})")
        return CommandRegistryStatus(commands, aliases)

    def panel_projection(self) -> tuple[str, tuple[tuple[str, str], ...]]:
        # The original specs are opaque presentation payloads. The committed
        # native snapshot selects them; projection accepts no callbacks.
        rows = tuple((spec.name, spec.usage, spec.description)
                     for spec in self.commands() if spec.show_in_panel)
        return self._owner.project_panel(rows)

    def install(self, owner: str, commands: tuple[ControlCommandSpec, ...],
                interactions: tuple[ControlInteractionSpec, ...],
                actions: dict[str, object]) -> int | None:
        if not owner or not isinstance(commands, tuple):
            raise ValueError("slash commands require an owner and an immutable declaration")
        payloads: list[tuple[ControlRouteKind, object]] = []
        declarations: list[tuple[int, str, int]] = []
        for spec in commands:
            if not isinstance(spec, ControlCommandSpec) or not callable(spec.handler):
                raise TypeError("plugin slash commands require ControlCommandSpec with a callable handler")
            if spec.show_in_panel and not 1 <= len(spec.description.strip()) <= 256:
                raise ValueError("menu commands require a description of 1–256 characters")
            normalized = replace(spec, usage=spec.usage or f"/{spec.name}",
                                 panel_label=spec.panel_label or spec.name)
            payloads.append((ControlRouteKind.COMMAND, normalized))
            declarations.extend((int(ControlRouteKind.COMMAND), key, len(payloads))
                                for key in (spec.name, *spec.aliases))
        for interaction in interactions:
            if not isinstance(interaction, ControlInteractionSpec) or not callable(interaction.handler):
                raise TypeError("control interactions require ControlInteractionSpec with a callable parser")
            payloads.append((ControlRouteKind.INTERACTION, interaction))
            declarations.append((int(ControlRouteKind.INTERACTION), interaction.action_key, len(payloads)))
        for key, action in actions.items():
            payloads.append((ControlRouteKind.ACTION, action))
            declarations.append((int(ControlRouteKind.ACTION), key.strip(), len(payloads)))
        if not declarations:
            return None
        values = tuple(payloads)
        code, revision, mount = self._owner.install((owner, tuple(declarations)))
        if code in (1, 10):
            raise ValueError(f"invalid or conflicting native control contribution for {owner}")
        if code != 0 or mount <= 0 or revision != self.generation + 1:
            raise RuntimeError(f"native control publication failed (code={code}, revision={revision})")
        try:
            self._payloads[mount] = values
        except BaseException as error:
            rollback_code, rollback_revision, removed = self._owner.withdraw(mount)
            if rollback_code != 0 or removed != mount:
                error.add_note(f"native control publication rollback refused (code={rollback_code})")
            else:
                self.generation = rollback_revision
            raise
        self.generation = revision
        return mount

    def withdraw(self, mount: int) -> None:
        if mount not in self._payloads:
            raise RuntimeError("native control withdrawal has no exact callback payload")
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
        payload_kind, payload = payloads[slot - 1]
        if payload_kind is not kind:
            raise RuntimeError("native control route callback kind mismatch")
        return BoundControlRoute(kind, key, mount, slot, payload)

    def matches(self, route: BoundControlRoute) -> bool:
        return self._owner.matches((int(route.kind), route.key, route.mount, route.slot))



@dataclass(frozen=True)
class NativeCommandRegistry:
    """No Python name-index or lock; catalog is a detached metadata view."""
    native_routes: NativeControlRoutes
    lexer: NativeCommandLexer

    @property
    def commands(self) -> dict[str, ControlCommandSpec]:
        return {spec.name: spec for spec in self.native_routes.commands()}

    @property
    def aliases(self) -> dict[str, str]:
        return {alias: spec.name for spec in self.native_routes.commands() for alias in spec.aliases}

    def configuration_status(self) -> CommandRegistryStatus:
        return self.native_routes.configuration_status()

    def resolve(self, name: str) -> ControlCommandSpec | None:
        normalized = self.lexer.explicit(name, (), "")[0]
        pin = self.native_routes.resolve(ControlRouteKind.COMMAND, normalized)
        return None if pin is None else cast(ControlCommandSpec, pin.payload)

    def list_panel_commands(self) -> list[ControlCommandSpec]:
        return [spec for spec in self.native_routes.commands() if spec.show_in_panel]
