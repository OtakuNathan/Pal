"""Typed cold settings operations, owned by the native model storage lane."""
from __future__ import annotations

from contextlib import contextmanager
from contextvars import ContextVar
from dataclasses import dataclass, field
from enum import IntEnum
from pathlib import Path
from typing import Callable, Iterator, Protocol

from pal.foundation import utc_now
from pal.llm.settings_contracts import SettingsChange, SettingsKeys, SettingsSnapshot, SettingsWrites


class SettingsCode(IntEnum):
    OK = 0
    UNAVAILABLE = 1
    INVALID = 2
    STORAGE = 3
    STALE = 4
    BUSY = 5


class SettingsExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


class SettingsKind(IntEnum):
    ACTIVE = 0
    EFFORT = 1
    LITERAL = 2


SettingsCommand = (
    tuple[int, str] | tuple[int, int, str] | tuple[int, int, str, str, str]
    | tuple[int, str | None, str, str, str]
    | tuple[int, tuple[tuple[str, str | None], ...], tuple[tuple[str, str], ...], str]
)
SettingsReceipt = tuple[int, int, int, int, str | None]
SettingsSnapshotCommand = tuple[SettingsKeys, SettingsWrites, str]
SettingsSnapshotReceipt = tuple[SettingsReceipt, SettingsSnapshot, SettingsSnapshot]
CacheConfigurationCommand = tuple[str | None, bool | None, str | None, str | None, str]
CacheConfigurationView = tuple[str, bool, str, str]
CacheConfigurationReceipt = tuple[SettingsReceipt, CacheConfigurationView | None, CacheConfigurationView | None]
EffortQuery = tuple[str, tuple[str, ...], tuple[str, ...] | None, str, bool, str]
EffortReceipt = tuple[SettingsReceipt, bool, str | None, bool]
EffortDeclaration = tuple[str, tuple[str, ...], tuple[str, ...] | None, str]
EffortBatchReceipt = tuple[SettingsReceipt, tuple[EffortReceipt, ...]]
EffortSelectionInput = tuple[tuple[str, ...], tuple[str, ...] | None, str, str]
EffortSelection = tuple[int, str | None, bool]
class EffortBatchPort(Protocol):
    def resolve_model_effort_batch(self, entries: tuple[EffortDeclaration, ...], *,
                                   persist: bool) -> tuple[EffortSelection, ...]: ...


SelectionCommand = (tuple[int, tuple[EffortQuery, ...]] | tuple[int, str, str]
                    | tuple[int, str, str, str])
SelectionView = tuple[str | None, str | None, str]
SelectionReceipt = tuple[SettingsReceipt, SelectionView | None, str | None, tuple[tuple[str, str], ...]]
CatalogueSettingsQuery = tuple[int, bool, str]
CatalogueSettingsReceipt = tuple[int, SelectionReceipt, tuple[str, ...], str | None]
CatalogueEffortRead = tuple[int, str | None, bool, str]
CatalogueEffortEntry = tuple[str, str, tuple[str, ...], str | None, bool]
CatalogueEffortReadReceipt = tuple[int, SettingsReceipt, tuple[CatalogueEffortEntry, ...], str | None, tuple[str, ...]]
CatalogueEffortCommit = tuple[int, str | None, str, str]
CatalogueEffortReceipt = tuple[int, str | None, tuple[str, ...], SelectionReceipt]


class ModelSettingsHost(Protocol):
    owns_settings_store: bool
    owns_settings_snapshot: bool
    owns_effort_resolution: bool
    owns_effort_batch: bool
    owns_selection_settings: bool
    resolve_effort_setting: Callable[[EffortSelectionInput], EffortSelection] | None
    def resolve_configured_effort(self, value: EffortQuery) -> EffortReceipt: ...
    def resolve_configured_effort_batch(self, value: tuple[EffortQuery, ...]) -> EffortBatchReceipt: ...
    def apply_settings(self, value: SettingsCommand) -> SettingsReceipt: ...
    def snapshot_settings(self, value: SettingsSnapshotCommand) -> SettingsSnapshotReceipt: ...
    def cache_configuration(self, value: CacheConfigurationCommand) -> CacheConfigurationReceipt: ...
    def selection_settings(self, value: SelectionCommand) -> SelectionReceipt: ...
    def capture_catalogue_settings(self, value: CatalogueSettingsQuery) -> CatalogueSettingsReceipt: ...
    def read_catalogue_effort(self, value: CatalogueEffortRead) -> CatalogueEffortReadReceipt: ...
    def write_catalogue_effort(self, value: CatalogueEffortCommit) -> CatalogueEffortReceipt: ...


class NativeSettingsError(RuntimeError):
    def __init__(self, status: SettingsCode, sqlite_code: int, cleanup_code: int, extent: SettingsExtent, *, selection: bool = False):
        self.status, self.sqlite_code, self.cleanup_code, self.extent = status, sqlite_code, cleanup_code, extent
        if status is SettingsCode.STALE:
            reason = ("Active model configuration changed during selection." if selection
                      else "Runtime settings changed during transaction.")
        else:
            reason = f"native model settings {status.name.lower()}"
        super().__init__(f"{reason} (sqlite={sqlite_code}, cleanup={cleanup_code}, extent={extent.name.lower()})")


@dataclass
class _PendingBatch:
    reads: dict[str, str | None] = field(default_factory=dict)
    writes: dict[str, str] = field(default_factory=dict)


class NativeRuntimeSettingsRepository:
    """No duplicate Python settings authority; the database remains durable truth."""

    def __init__(self, host: ModelSettingsHost, database: Path) -> None:
        if not host.owns_settings_store:
            raise RuntimeError("native model settings store contract unavailable")
        if not host.owns_settings_snapshot:
            raise RuntimeError("native model settings snapshot contract unavailable")
        self._host = host
        try:
            self.owns_effort_resolution = host.owns_effort_resolution
        except AttributeError:
            self.owns_effort_resolution = False
        try:
            self.owns_effort_batch = host.owns_effort_batch
        except AttributeError:
            self.owns_effort_batch = False
        try:
            self.owns_selection_settings = host.owns_selection_settings
        except AttributeError:
            self.owns_selection_settings = False
        # The old plugin transaction context contributes detached values.
        # It has no ownership of the SQLite connection or any durable state.
        self._batches: ContextVar[tuple[_PendingBatch, ...]] = ContextVar("native_settings_batch", default=())
        self._call((0, str(database.resolve())))

    def _call(self, value: SettingsCommand, *, commit: bool = False) -> str | None:
        code, sqlite_code, cleanup, applied, result = self._host.apply_settings(value)
        status, extent = SettingsCode(code), SettingsExtent(applied)
        if status is not SettingsCode.OK:
            raise NativeSettingsError(status, sqlite_code, cleanup, extent, selection=value[0] == 3)
        if commit != (extent is SettingsExtent.COMMITTED) or extent is SettingsExtent.UNKNOWN:
            raise NativeSettingsError(SettingsCode.INVALID, sqlite_code, cleanup, extent)
        return result

    def _read(self, key: str, kind: SettingsKind, endpoint: str) -> str | None:
        batches = self._batches.get()
        for batch in reversed(batches):
            if key in batch.writes:
                return batch.writes[key]
            if key in batch.reads:
                return batch.reads[key]
        value = self._call((1, int(kind), endpoint))
        if batches:
            batches[-1].reads[key] = value
        return value

    def _write(self, key: str, kind: SettingsKind, endpoint: str, value: str) -> None:
        batches = self._batches.get()
        if batches:
            batches[-1].writes[key] = value
        else:
            self._call((2, int(kind), endpoint, value, utc_now()), commit=True)

    def get(self, setting_key: str, /) -> str | None:
        key = str(setting_key)
        return self._read(key, SettingsKind.LITERAL, key)

    def set(self, setting_key: str, setting_value: str, /) -> str:
        key, value = str(setting_key), str(setting_value)
        self._write(key, SettingsKind.LITERAL, key, value)
        return value

    def _snapshot(self, keys: SettingsKeys, writes: SettingsWrites) -> SettingsChange:
        if self._batches.get():
            raise RuntimeError("Cannot capture an independent settings snapshot inside a plugin settings batch.")
        receipt, previous, current = self._host.snapshot_settings((keys, writes, utc_now() if writes else ""))
        code, sqlite_code, cleanup, applied, value = receipt
        status, extent = SettingsCode(code), SettingsExtent(applied)
        if status is not SettingsCode.OK:
            raise NativeSettingsError(status, sqlite_code, cleanup, extent)
        if (extent is not (SettingsExtent.COMMITTED if writes else SettingsExtent.NOT_APPLIED)
                or value is not None or tuple(key for key, _ in current) != keys
                or tuple(key for key, _ in previous) != (keys if writes else ())):
            raise NativeSettingsError(SettingsCode.INVALID, sqlite_code, cleanup, extent)
        return SettingsChange(previous, current)

    def cache_configuration(self, *, mode: str | None = None, enabled: bool | None = None,
                            lead_seconds: int | None = None, min_prefix_tokens: int | None = None
                            ) -> tuple[CacheConfigurationView, CacheConfigurationView]:
        if self._batches.get():
            raise RuntimeError("Cannot configure cache policy inside a plugin settings batch.")
        writing = any(value is not None for value in (mode, enabled, lead_seconds, min_prefix_tokens))
        receipt, previous, current = self._host.cache_configuration((
            mode, enabled, str(int(lead_seconds)) if lead_seconds is not None else None,
            str(int(min_prefix_tokens)) if min_prefix_tokens is not None else None,
            utc_now() if writing else "",
        ))
        code, sqlite_code, cleanup, applied, value = receipt
        status, extent = SettingsCode(code), SettingsExtent(applied)
        if status is not SettingsCode.OK:
            raise NativeSettingsError(status, sqlite_code, cleanup, extent)
        if (extent is not (SettingsExtent.COMMITTED if writing else SettingsExtent.NOT_APPLIED)
                or value is not None or previous is None or current is None):
            raise NativeSettingsError(SettingsCode.INVALID, sqlite_code, cleanup, extent)
        return previous, current

    def snapshot(self, keys: SettingsKeys, /) -> SettingsSnapshot:
        return self._snapshot(keys, ()).current

    def patch_snapshot(self, keys: SettingsKeys, writes: SettingsWrites, /) -> SettingsChange:
        if not writes:
            raise ValueError("settings patch must contain at least one write")
        return self._snapshot(keys, writes)

    @contextmanager
    def selection_transaction(self) -> Iterator[None]:
        parent = self._batches.get()
        pending = _PendingBatch()
        token = self._batches.set((*parent, pending))
        try:
            yield
            if parent:
                parent[-1].reads.update(pending.reads)
                parent[-1].writes.update(pending.writes)
            elif pending.writes:
                self._call((4, tuple(pending.reads.items()), tuple(pending.writes.items()), utc_now()), commit=True)
        finally:
            self._batches.reset(token)

    @property
    def has_staged_settings(self) -> bool:
        return bool(self._batches.get())

    def get_active_llm_endpoint_id(self) -> str | None:
        value = (self._read("active_llm_endpoint_id", SettingsKind.ACTIVE, "") or "").strip()
        return value or None

    def set_active_llm_endpoint_id(self, endpoint_id: str) -> None:
        self._write("active_llm_endpoint_id", SettingsKind.ACTIVE, "", str(endpoint_id).strip())

    @staticmethod
    def _endpoint(endpoint_id: str) -> str:
        endpoint = str(endpoint_id or "").strip()
        if not endpoint:
            raise ValueError("endpoint_id must be non-empty")
        return endpoint

    def resolve_model_effort(self, endpoint_id: str, declared: tuple[str, ...],
                             allowed: tuple[str, ...] | None, default: str, *, persist: bool) -> EffortSelection:
        endpoint = self._endpoint(endpoint_id)
        if not self.owns_effort_resolution:
            raise RuntimeError("native effort settings owner unavailable")
        if self._batches.get():
            # The plugin's explicitly staged transaction owns its pending
            # values. Run the same native policy against that view, never
            # commit an independent default repair inside it.
            resolve = self._host.resolve_effort_setting
            if resolve is None:
                raise RuntimeError("native effort policy unavailable")
            persisted = str(self.get_think_level(endpoint) or "").strip().lower()
            decision = resolve((declared, allowed, persisted, default))
            code, effective, needs = decision
            if code == 0 and persist and needs and effective is not None:
                self.set_think_level(endpoint, effective)
            return decision
        receipt = self._host.resolve_configured_effort(
            (endpoint, declared, allowed, default, persist, utc_now() if persist else ""))
        return self._effort_receipt(receipt, persist=persist)

    @staticmethod
    def _effort_receipt(receipt: EffortReceipt, *, persist: bool) -> EffortSelection:
        storage, valid, effective, needs = receipt
        code, sqlite_code, cleanup, applied, _ = storage
        status, extent = SettingsCode(code), SettingsExtent(applied)
        if status is not SettingsCode.OK:
            raise NativeSettingsError(status, sqlite_code, cleanup, extent)
        committed = valid and persist and needs and effective is not None
        expected = SettingsExtent.COMMITTED if committed else SettingsExtent.NOT_APPLIED
        if extent is not expected:
            raise NativeSettingsError(SettingsCode.INVALID, sqlite_code, cleanup, extent)
        return (0 if valid else 1, effective, needs)

    def resolve_model_effort_batch(self, entries: tuple[EffortDeclaration, ...], *, persist: bool) -> tuple[EffortSelection, ...]:
        if not self.owns_effort_batch:
            raise RuntimeError("native effort batch owner unavailable")
        if not entries:
            return ()
        if self._batches.get():
            staged = []
            for endpoint, declared, allowed, default in entries:
                item = self.resolve_model_effort(endpoint, declared, allowed, default, persist=persist)
                staged.append(item)
                if item[0] != 0:
                    break
            return tuple(staged)
        stamp = utc_now() if persist else ""
        queries = tuple((self._endpoint(endpoint), declared, allowed, default, persist, stamp)
                        for endpoint, declared, allowed, default in entries)
        dispatch, results = self._host.resolve_configured_effort_batch(queries)
        code, sqlite_code, cleanup, applied, _ = dispatch
        status, extent = SettingsCode(code), SettingsExtent(applied)
        if status is not SettingsCode.OK:
            raise NativeSettingsError(status, sqlite_code, cleanup, extent)
        if extent is not SettingsExtent.NOT_APPLIED or len(results) > len(entries):
            raise NativeSettingsError(SettingsCode.INVALID, sqlite_code, cleanup, extent)
        decisions = tuple(self._effort_receipt(result, persist=persist) for result in results)
        # A short result is legitimate only if its final ordered entry
        # explicitly refused the model declaration.
        if (any(item[0] != 0 for item in decisions[:-1])
                or len(decisions) != len(entries) and (not decisions or decisions[-1][0] == 0)):
            raise NativeSettingsError(SettingsCode.INVALID, sqlite_code, cleanup, extent)
        return decisions

    def capture_catalogue_settings(self, generation: int, *, inventory: bool) -> CatalogueSettingsReceipt:
        if self._batches.get():
            raise RuntimeError("selection capture cannot run inside a plugin settings batch")
        return self._host.capture_catalogue_settings((generation, inventory, utc_now()))

    def capture_selection(self, entries: tuple[EffortDeclaration, ...], *, inventory: bool) -> SelectionReceipt:
        if self._batches.get():
            raise RuntimeError("selection capture cannot run inside a plugin settings batch")
        stamp = utc_now()
        return self._host.selection_settings((int(inventory), tuple(
            (self._endpoint(endpoint), declared, allowed, default, True, stamp)
            for endpoint, declared, allowed, default in entries)))

    def publish_selection(self, endpoint: str, effort: str, *, endpoint_changed: bool) -> SelectionReceipt:
        if self._batches.get():
            raise RuntimeError("selection publication cannot run inside a plugin settings batch")
        return self._host.selection_settings((2 if endpoint_changed else 3, endpoint, effort))

    def require_direct_selection(self) -> None:
        if self._batches.get():
            raise RuntimeError("model selection cannot commit inside a plugin settings batch")

    def read_catalogue_effort(self, generation: int, endpoint: str | None, *, inventory: bool) -> CatalogueEffortReadReceipt:
        if self._batches.get():
            raise RuntimeError("catalogue effort read cannot bypass a plugin settings batch")
        return self._host.read_catalogue_effort((generation, endpoint, inventory, utc_now() if inventory else ""))

    def write_catalogue_effort(self, generation: int, endpoint: str | None, effort: str) -> CatalogueEffortReceipt:
        if self._batches.get():
            raise RuntimeError("selection effort cannot commit inside a plugin settings batch")
        return self._host.write_catalogue_effort((generation, endpoint, effort, utc_now()))

    def write_admitted_effort(self, endpoint: str, effort: str) -> SelectionReceipt:
        if self._batches.get():
            raise RuntimeError("selection effort cannot commit inside a plugin settings batch")
        return self._host.selection_settings((5, self._endpoint(endpoint), effort, utc_now()))

    def get_think_level(self, endpoint_id: str) -> str | None:
        endpoint = self._endpoint(endpoint_id)
        return self._read("think_level:" + endpoint, SettingsKind.EFFORT, endpoint)

    def set_think_level(self, endpoint_id: str, think_level: str) -> None:
        level = str(think_level or "").strip()
        if not level:
            raise ValueError("think_level must be non-empty")
        endpoint = self._endpoint(endpoint_id)
        self._write("think_level:" + endpoint, SettingsKind.EFFORT, endpoint, level)

    def commit_selection(self, expected: str | None, target: str, effort: str) -> None:
        level = str(effort or "").strip()
        if not level:
            raise ValueError("think_level must be non-empty")
        if self._batches.get():
            raise RuntimeError("model selection cannot commit inside a plugin settings batch")
        self._call((3, expected, self._endpoint(target), level, utc_now()), commit=True)

    def ensure_defaults(self) -> None:
        # Provisioning has already prepared the schema, as in the legacy
        # repository; a missing active setting is not silently invented.
        return None
