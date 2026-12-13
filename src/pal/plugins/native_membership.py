"""Native plugin name/ticket authority; retain only opaque Python payload bindings."""
from __future__ import annotations

from collections.abc import Iterator, Mapping
from enum import IntEnum
import logging
from threading import RLock
from typing import Callable, Generic, Protocol, TypeVar, cast
from weakref import ref

from pal.core.module_registry import ModuleHandle
from pal.core.registration_state import RegistrationPhase
from pal.plugins.contracts import PluginRecord
from pal.plugins.lifecycle import PluginGeneration, PluginScope
from pal.plugins.native_cleanup import CleanupOwner, NativeGenerationCleanup

Rollback = tuple[PluginScope | None, PluginRecord]
Payload = PluginGeneration | Rollback
T = TypeVar("T", PluginGeneration, Rollback)
Receipt = tuple[int, int, int, int, int]
View = tuple[int, tuple[tuple[str, int, int, int, int], ...]]


class MembershipKind(IntEnum):
    VACANT = 0
    GENERATION = 1
    ROLLBACK = 2


class MembershipOwner(Protocol):
    def lookup(self, plugin_id: str) -> Receipt: ...
    def read(self) -> View: ...
    def claim(self, command: tuple[str, int, int]) -> Receipt: ...
    def release(self, command: tuple[str, int, int, bool]) -> Receipt: ...


class _MembershipView(Mapping[str, T], Generic[T]):
    def __init__(self, owner: NativePluginMembership, kind: MembershipKind) -> None:
        self._owner = ref(owner)
        self._kind = kind

    def _require_owner(self) -> NativePluginMembership:
        owner = self._owner()
        if owner is None:
            raise RuntimeError("native plugin membership owner retired")
        return owner

    def __getitem__(self, plugin_id: str) -> T:
        return cast(T, self._require_owner().lookup(plugin_id, self._kind))

    def __iter__(self) -> Iterator[str]:
        return iter(self._require_owner().ids(self._kind))

    def __len__(self) -> int:
        return len(self._require_owner().ids(self._kind))


class NativePluginMembership:
    """One Native slot roster, two read-only payload projections.

    The lock joins a short Portal receipt with the opaque interpreter payload
    binding; native membership and serial allocation have one authority.
    No plugin callback or cleanup is executed while this lock is held.
    """

    def __init__(self, owner: MembershipOwner, cleanup_factory: Callable[[int], CleanupOwner]) -> None:
        self._owner = owner
        self._cleanup_factory = cleanup_factory
        if owner.read() != (0, ()):
            raise RuntimeError("native plugin membership initial receipt mismatch")
        self._payloads: dict[int, Payload] = {}
        self._next_payload = 1
        self._binding_lock = RLock()
        self._poisoned = False
        self.generations: Mapping[str, PluginGeneration] = _MembershipView(self, MembershipKind.GENERATION)
        self.rollbacks: Mapping[str, Rollback] = _MembershipView(self, MembershipKind.ROLLBACK)

    def _ready(self) -> None:
        if self._poisoned:
            raise RuntimeError("native plugin membership receipt remains unconfirmed")

    @staticmethod
    def _wire_code(receipt: Receipt) -> int:
        if (type(receipt) is not tuple or len(receipt) != 5
                or any(type(value) is not int or value < 0 for value in receipt)
                or receipt[0] > 6):
            raise RuntimeError("native plugin membership malformed receipt")
        return receipt[0]

    @staticmethod
    def _checked(receipt: Receipt) -> Receipt:
        code = NativePluginMembership._wire_code(receipt)
        _, kind, ticket, generation, payload = receipt
        if code:
            raise RuntimeError(f"native plugin membership refused (code={code})")
        if kind == MembershipKind.VACANT:
            if ticket or generation or payload:
                raise RuntimeError("native vacant plugin membership receipt mismatch")
        elif (kind not in (MembershipKind.GENERATION, MembershipKind.ROLLBACK)
              or ticket <= 0 or payload <= 0 or ((generation > 0) != (kind == MembershipKind.GENERATION))):
            raise RuntimeError("native plugin membership receipt mismatch")
        return receipt

    def _resolve(self, receipt: Receipt) -> Payload:
        _, kind, _, number, payload = self._checked(receipt)
        item = self._payloads.get(payload)
        if kind == MembershipKind.GENERATION and isinstance(item, PluginGeneration) and item.number == number:
            return item
        if kind == MembershipKind.ROLLBACK and isinstance(item, tuple):
            return item
        raise RuntimeError("native plugin membership omitted its exact payload binding")

    def binding(self, plugin_id: str) -> tuple[MembershipKind, int, Payload | None]:
        """One exact membership-and-opaque-payload observation."""
        with self._binding_lock:
            self._ready()
            receipt = self._checked(self._owner.lookup(plugin_id))
            kind = MembershipKind(receipt[1])
            return kind, receipt[2], None if kind is MembershipKind.VACANT else self._resolve(receipt)

    def lookup(self, plugin_id: str, kind: MembershipKind) -> Payload:
        with self._binding_lock:
            self._ready()
            result = self._checked(self._owner.lookup(plugin_id))
            if result[1] != kind:
                raise KeyError(plugin_id)
            return self._resolve(result)

    def ids(self, kind: MembershipKind) -> tuple[str, ...]:
        with self._binding_lock:
            self._ready()
            code, rows = self._owner.read()
            if code:
                raise RuntimeError(f"native plugin membership view refused (code={code})")
            result = []
            for plugin_id, member_kind, ticket, number, payload in rows:
                self._resolve((0, member_kind, ticket, number, payload))
                if member_kind == kind:
                    result.append(plugin_id)
            return tuple(result)

    def _claim(self, plugin_id: str, kind: MembershipKind, item: Payload) -> None:
        with self._binding_lock:
            self._ready()
            payload = self._next_payload
            self._next_payload += 1
            self._payloads[payload] = item
            try:
                receipt = self._owner.claim((plugin_id, int(kind), payload))
                self._wire_code(receipt)
            except BaseException as primary:
                # Only our exact newly issued opaque token can recover a
                # missing claim receipt. Do not guess or overwrite a slot.
                try:
                    receipt = self._checked(self._owner.lookup(plugin_id))
                except BaseException as recovery:
                    self._poisoned = True
                    primary.add_note(f"native membership claim observation failed: {recovery}")
                    raise primary
                if receipt[1] != kind or receipt[4] != payload:
                    self._payloads.pop(payload)
                    raise
                if not isinstance(primary, Exception):
                    # Do not swallow an interpreter cancellation after a
                    # committed native effect. Retain observable ownership.
                    if isinstance(item, PluginGeneration):
                        item.number = receipt[3]
                    self._poisoned = True
                    raise
                logging.getLogger(__name__).warning("Recovered exact native plugin membership claim receipt")
            if receipt[0]:
                self._payloads.pop(payload)
                self._checked(receipt)
            try:
                checked = self._checked(receipt)
                if checked[1] != kind or checked[4] != payload:
                    raise RuntimeError("native plugin membership claim receipt mismatch")
                if isinstance(item, PluginGeneration):
                    item.number = checked[3]
            except BaseException:
                # The authoritative effect is unconfirmed; retain the
                # candidate binding rather than invent a vacant slot.
                self._poisoned = True
                raise

    def bind_generation(self, plugin_id: str, instance: object, scope: PluginScope,
                        handle: ModuleHandle) -> PluginGeneration:
        generation = PluginGeneration(0, instance, scope, handle, NativeGenerationCleanup(self._cleanup_factory(1)))
        self._claim(plugin_id, MembershipKind.GENERATION, generation)
        return generation

    def retain_rollback(self, plugin_id: str, rollback: Rollback) -> None:
        self._claim(plugin_id, MembershipKind.ROLLBACK, rollback)

    def _release(self, plugin_id: str, kind: MembershipKind, expected: Payload, cleanup_joined: bool) -> None:
        with self._binding_lock:
            self._ready()
            current = self._checked(self._owner.lookup(plugin_id))
            if current[1] != kind or self._resolve(current) is not expected:
                raise RuntimeError("native plugin membership release does not own the exact payload")
            ticket, payload = current[2], current[4]
            try:
                released = self._owner.release((plugin_id, int(kind), ticket, cleanup_joined))
                self._wire_code(released)
            except BaseException as primary:
                try:
                    observed = self._checked(self._owner.lookup(plugin_id))
                except BaseException as recovery:
                    self._poisoned = True
                    primary.add_note(f"native membership release observation failed: {recovery}")
                    raise primary
                if observed[2] == ticket or observed[4] == payload:
                    raise
                # Exact old member is absent; never release a replacement.
                if not isinstance(primary, Exception):
                    self._payloads.pop(payload)
                    raise
                logging.getLogger(__name__).warning("Recovered exact native plugin membership release receipt")
                released = current
            if released[0]:
                self._checked(released)
            if released != current:
                self._poisoned = True
                raise RuntimeError("native plugin membership release receipt mismatch")
            self._payloads.pop(payload)

    def release_generation(self, plugin_id: str, expected: PluginGeneration) -> None:
        self._release(plugin_id, MembershipKind.GENERATION, expected,
                      expected.scope.registration.phase is RegistrationPhase.CLOSED)
        expected.release_membership()

    def release_rollback(self, plugin_id: str, expected: Rollback) -> None:
        scope = expected[0]
        self._release(plugin_id, MembershipKind.ROLLBACK, expected,
                      scope is None or scope.registration.phase is RegistrationPhase.CLOSED)
