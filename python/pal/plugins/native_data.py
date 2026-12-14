"""Fixed plugin persistence facade; never imports or invokes plugin code."""
from __future__ import annotations

from dataclasses import dataclass
import json
from pathlib import Path
from typing import Any, Callable, Protocol, cast

from pal.core.registration_state import RegistrationEvent, RegistrationPhase
from pal.plugins.native_membership import MembershipOwner, NativePluginMembership
from pal.plugins.native_cleanup import CleanupOwner
from pal.plugins.native_attach import AttachOwner, NativeAttachCoordinator
from pal.plugins.native_batch import BatchOwner, NativeBatchCoordinator, GraphNode
from pal.plugins.native_management import ManagementOwner, NativeManagementCoordinator
from pal.plugins.native_retirement import RetirementOwner, NativeRetirementCoordinator
from pal.plugins.native_scope_cleanup import ScopeCleanupOwner, NativeScopeCleanup
from pal.plugins.native_publication import PublicationOwner, NativePublicationCoordinator
from pal.plugins.native_scope_rollback import ScopeRollbackOwner, NativeScopeRollbackCoordinator

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory

Status = tuple[int, int, int, int]
Row = tuple[str, str, str, str, bool, bool, str, str, str | None, str, str]
Receipt = tuple[Status, tuple[Row, ...], str | None]
Command = (tuple[int, str] | tuple[int, bool] | tuple[int, str, str, str, str, str, bool]
           | tuple[int, str, str, bool] | tuple[int, str, str, str, str | None]
           | tuple[int, str, str, str])
GraphQuery = tuple[int, str, bool, bool, tuple[GraphNode, ...], tuple[str, ...]]
GraphReceipt = tuple[int, str, tuple[str, ...], tuple[tuple[str, str], ...]]



class _Owner(Protocol):
    def status(self) -> Status: ...
    def apply(self, command: Command) -> Receipt: ...
    def graph(self, query: GraphQuery) -> GraphReceipt: ...


RegistrationReceipt = tuple[int, int, bool, int]


class _RegistrationOwner(Protocol):
    def observe(self) -> RegistrationReceipt: ...
    def advance(self, command: tuple[int, bool]) -> RegistrationReceipt: ...
    def retire(self, owns: bool) -> RegistrationReceipt: ...


class NativeRegistrationState:
    """DTO-only adapter: the native scope owns every phase transition."""
    _phases = tuple(RegistrationPhase)
    _events = tuple(RegistrationEvent)

    def __init__(self, owner: _RegistrationOwner) -> None:
        self._owner = owner
        if self._checked(owner.observe()) != (RegistrationPhase.PREPARING, False):
            raise RuntimeError("native plugin registration initial receipt mismatch")

    @classmethod
    def _checked(cls, receipt: RegistrationReceipt, owns: bool = False) -> tuple[RegistrationPhase, bool]:
        code, phase, publishing, attempted = receipt
        if not 0 <= phase < len(cls._phases) or not -1 <= attempted < len(cls._events):
            raise RuntimeError("native plugin registration receipt mismatch")
        value = cls._phases[phase]
        if code == 1 and attempted >= 0:
            raise ValueError(f"Illegal registration transition: {value}, {cls._events[attempted]}, owns={owns}")
        if code:
            raise RuntimeError("native plugin registration refused")
        return value, publishing

    @property
    def phase(self) -> RegistrationPhase:
        return self._checked(self._owner.observe())[0]

    @property
    def publishing(self) -> bool:
        return self._checked(self._owner.observe())[1]

    def advance(self, event: RegistrationEvent, *, owns_registration: bool) -> None:
        self._checked(self._owner.advance((self._events.index(event), owns_registration)), owns_registration)

    def begin_retirement(self, *, owns_registration: bool) -> None:
        self._checked(self._owner.retire(owns_registration), owns_registration)


class _Module(Protocol):
    PLUGIN_DATA_ENABLED: int
    PLUGIN_GRAPH_ENABLED: int
    PLUGIN_REGISTRATION_ENABLED: int
    PLUGIN_MEMBERSHIP_ENABLED: int
    PLUGIN_CLEANUP_ENABLED: int
    PLUGIN_ATTACH_ENABLED: int
    PLUGIN_BATCH_ENABLED: int
    PLUGIN_MANAGEMENT_ENABLED: int
    PLUGIN_RETIREMENT_ENABLED: int
    PLUGIN_SCOPE_CLEANUP_ENABLED: int
    PLUGIN_PUBLICATION_ENABLED: int
    def PluginPublication(self, version: int) -> PublicationOwner: ...
    PLUGIN_SCOPE_ROLLBACK_ENABLED: int
    def PluginScopeRollback(self, version: int) -> ScopeRollbackOwner: ...
    def PluginScopeCleanup(self, version: int) -> ScopeCleanupOwner: ...
    def PluginRetirement(self, version: int) -> RetirementOwner: ...
    def PluginManagement(self, version: int) -> ManagementOwner: ...
    def PluginBatch(self, version: int) -> BatchOwner: ...
    def PluginAttach(self, version: int) -> AttachOwner: ...
    def PluginCleanup(self, version: int) -> CleanupOwner: ...
    def PluginMembership(self, version: int) -> MembershipOwner: ...
    def PluginRegistration(self, version: int) -> _RegistrationOwner: ...
    def PluginData(self, path: str) -> _Owner: ...


@dataclass(frozen=True, slots=True)
class BundleRecord:
    plugin_id: str
    entrypoint: str
    version: str
    filesystem_path: str
    enabled: bool
    attached: bool
    config_blob: dict[str, Any]
    last_load_status: str
    last_error: str | None
    created_at: str
    updated_at: str

    @classmethod
    def decode(cls, row: Row) -> BundleRecord:
        plugin_id, entrypoint, version, path, enabled, attached, config, status, error, created, updated = row
        value = json.loads(config)
        if not isinstance(value, dict):
            raise RuntimeError("native plugin configuration receipt mismatch")
        return cls(plugin_id, entrypoint, version, path, enabled, attached, value, status, error, created, updated)


def _check(status: Status, *, write: bool = False) -> None:
    code, system, cleanup, extent = status
    if code or extent != int(write):
        raise RuntimeError(f"native plugin data refused (code={code}, sqlite={system}, cleanup={cleanup}, extent={extent})")


class NativePluginData:
    def __init__(self, owner: _Owner, registration_factory: Callable[[int], _RegistrationOwner],
                 membership_factory: Callable[[int], MembershipOwner],
                 cleanup_factory: Callable[[int], CleanupOwner], attach_factory: Callable[[int], AttachOwner],
                 batch_factory: Callable[[int], BatchOwner], management_factory: Callable[[int], ManagementOwner], retirement_factory: Callable[[int], RetirementOwner],
                 scope_cleanup_factory: Callable[[int], ScopeCleanupOwner], scope_rollback_factory: Callable[[int], ScopeRollbackOwner],
                 publication_factory: Callable[[int], PublicationOwner]) -> None:
        _check(owner.status())
        self._owner: _Owner | None = owner
        self._registration_factory = registration_factory
        self._membership_factory = membership_factory
        self._cleanup_factory = cleanup_factory
        self._attach_factory = attach_factory
        self._batch_factory = batch_factory
        self._management_factory = management_factory
        self._retirement_factory = retirement_factory
        self._scope_cleanup_factory = scope_cleanup_factory
        self._scope_rollback_factory = scope_rollback_factory
        self._publication_factory = publication_factory

    def publication_coordinator(self) -> NativePublicationCoordinator:
        if self.closed:
            raise RuntimeError("native plugin data owner closed")
        return NativePublicationCoordinator(self._publication_factory(1))

    def scope_rollback(self) -> NativeScopeRollbackCoordinator:
        if self.closed:
            raise RuntimeError("native plugin data owner closed")
        return NativeScopeRollbackCoordinator(self._scope_rollback_factory(1))

    def scope_cleanup(self) -> NativeScopeCleanup:
        if self.closed:
            raise RuntimeError("native plugin data owner closed")
        return NativeScopeCleanup(self._scope_cleanup_factory(1))

    def retirement_coordinator(self) -> NativeRetirementCoordinator:
        if self.closed:
            raise RuntimeError("native plugin data owner closed")
        return NativeRetirementCoordinator(self._retirement_factory(1))

    def management_coordinator(self) -> NativeManagementCoordinator:
        if self.closed:
            raise RuntimeError("native plugin data owner closed")
        return NativeManagementCoordinator(self._management_factory(1))

    def batch_coordinator(self) -> NativeBatchCoordinator:
        if self.closed:
            raise RuntimeError("native plugin data owner closed")
        return NativeBatchCoordinator(self._batch_factory(1))

    def attach_coordinator(self) -> NativeAttachCoordinator:
        if self.closed:
            raise RuntimeError("native plugin data owner closed")
        return NativeAttachCoordinator(self._attach_factory(1))

    def membership(self) -> NativePluginMembership:
        if self.closed:
            raise RuntimeError("native plugin data owner closed")
        return NativePluginMembership(self._membership_factory(1), self._cleanup_factory)

    def registration(self) -> NativeRegistrationState:
        if self.closed:
            raise RuntimeError("native plugin data owner closed")
        return NativeRegistrationState(self._registration_factory(1))

    @property
    def repository(self) -> NativePluginBundleRepository:
        return NativePluginBundleRepository(self)

    @property
    def preferences(self) -> NativePluginSettings:
        return NativePluginSettings(self)

    def call(self, command: Command, *, write: bool = False) -> tuple[tuple[Row, ...], str | None]:
        owner = self._owner
        if owner is None:
            raise RuntimeError("native plugin data owner closed")
        status, rows, preference = owner.apply(command)
        _check(status, write=write)
        return rows, preference

    def graph(self, query: GraphQuery) -> tuple[str, ...]:
        owner = self._owner
        if owner is None:
            raise RuntimeError("native plugin data owner closed")
        code, diagnostic, values, _missing = owner.graph(query)
        if code == 2:
            raise ValueError(f"plugin dependency cycle at {diagnostic}")
        if code or diagnostic:
            raise RuntimeError("native plugin dependency graph refused")
        return values

    @property
    def closed(self) -> bool:
        return self._owner is None

    def close(self) -> None:
        self._owner = None


class NativePluginBundleRepository:
    def __init__(self, data: NativePluginData) -> None:
        self._data = data

    def _rows(self, command: Command, *, write: bool = False) -> list[BundleRecord]:
        rows, preference = self._data.call(command, write=write)
        if preference is not None:
            raise RuntimeError("native plugin row receipt mismatch")
        return [BundleRecord.decode(row) for row in rows]

    def _one(self, command: Command, *, write: bool = False) -> BundleRecord | None:
        rows = self._rows(command, write=write)
        if len(rows) > 1:
            raise RuntimeError("native plugin identity receipt mismatch")
        return rows[0] if rows else None

    def upsert_discovered(self, *, plugin_id: str, entrypoint: str, version: str,
                          filesystem_path: str, enabled_by_default: bool) -> BundleRecord:
        record = self._one((2, plugin_id, utc_now(), entrypoint, version, filesystem_path, enabled_by_default), write=True)
        if record is None or record.plugin_id != plugin_id:
            raise RuntimeError("native plugin discovery receipt mismatch")
        return record

    def get(self, plugin_id: str) -> BundleRecord | None:
        return self._one((0, plugin_id))

    def list_all(self) -> list[BundleRecord]:
        return self._rows((1, False))

    def list_enabled(self) -> list[BundleRecord]:
        return self._rows((1, True))

    def delete(self, plugin_id: str) -> None:
        if self._rows((3, plugin_id), write=True):
            raise RuntimeError("native plugin deletion receipt mismatch")

    def set_enabled(self, plugin_id: str, enabled: bool) -> BundleRecord | None:
        return self._one((4, plugin_id, utc_now(), enabled), write=True)

    def set_attached(self, plugin_id: str, attached: bool) -> BundleRecord | None:
        return self._one((5, plugin_id, utc_now(), attached), write=True)

    def set_load_status(self, plugin_id: str, *, status: str, error_text: str | None = None) -> BundleRecord | None:
        return self._one((6, plugin_id, utc_now(), status, error_text), write=True)

    def set_config(self, plugin_id: str, config: dict[str, Any]) -> BundleRecord | None:
        return self._one((7, plugin_id, utc_now(), json.dumps(config)), write=True)


class NativePluginSettings:
    def __init__(self, data: NativePluginData) -> None:
        self._data = data

    def get(self, key: str) -> Any:
        rows, raw = self._data.call((8, key))
        if rows:
            raise RuntimeError("native plugin preference receipt mismatch")
        return None if raw is None else json.loads(raw)

    def set(self, key: str, value: Any) -> None:
        rows, raw = self._data.call((9, key, utc_now(), json.dumps(value)), write=True)
        if rows or raw is not None:
            raise RuntimeError("native plugin preference write receipt mismatch")

    def delete(self, key: str) -> None:
        rows, raw = self._data.call((10, key), write=True)
        if rows or raw is not None:
            raise RuntimeError("native plugin preference deletion receipt mismatch")


class NativePluginDataFactory:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        self._factory = bind_native_factory(lambda: ((native.PLUGIN_DATA_ENABLED, native.PLUGIN_GRAPH_ENABLED), native.PluginData),
                                            (1, 1), "native plugin data contract unavailable")

        self._registration_factory = bind_native_factory(
            lambda: ((native.PLUGIN_REGISTRATION_ENABLED,), native.PluginRegistration),
            (1,), "native plugin registration contract unavailable")

        self._membership_factory = bind_native_factory(
            lambda: ((native.PLUGIN_MEMBERSHIP_ENABLED,), native.PluginMembership),
            (1,), "native plugin membership contract unavailable")

        self._cleanup_factory = bind_native_factory(
            lambda: ((native.PLUGIN_CLEANUP_ENABLED,), native.PluginCleanup),
            (1,), "native plugin cleanup contract unavailable")

        self._attach_factory = bind_native_factory(
            lambda: ((native.PLUGIN_ATTACH_ENABLED,), native.PluginAttach),
            (1,), "native plugin attach contract unavailable")

        self._batch_factory = bind_native_factory(
            lambda: ((native.PLUGIN_BATCH_ENABLED,), native.PluginBatch),
            (1,), "native plugin lifecycle batch contract unavailable")

        self._management_factory = bind_native_factory(
            lambda: ((native.PLUGIN_MANAGEMENT_ENABLED,), native.PluginManagement),
            (1,), "native plugin management contract unavailable")

        self._retirement_factory = bind_native_factory(
            lambda: ((native.PLUGIN_RETIREMENT_ENABLED,), native.PluginRetirement),
            (1,), "native plugin retirement contract unavailable")

        self._scope_cleanup_factory = bind_native_factory(
            lambda: ((native.PLUGIN_SCOPE_CLEANUP_ENABLED,), native.PluginScopeCleanup),
            (1,), "native plugin scope cleanup contract unavailable")

        self._scope_rollback_factory = bind_native_factory(
            lambda: ((native.PLUGIN_SCOPE_ROLLBACK_ENABLED,), native.PluginScopeRollback),
            (1,), "native plugin scope rollback contract unavailable")

        self._publication_factory = bind_native_factory(
            lambda: ((native.PLUGIN_PUBLICATION_ENABLED,), native.PluginPublication),
            (1,), "native plugin publication contract unavailable")

    def __call__(self, database: Path) -> NativePluginData:
        return NativePluginData(self._factory(str(database.resolve())), self._registration_factory,
                                self._membership_factory, self._cleanup_factory, self._attach_factory, self._batch_factory, self._management_factory, self._retirement_factory, self._scope_cleanup_factory, self._scope_rollback_factory, self._publication_factory)
