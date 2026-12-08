"""Cold typed adapter for the native durable identity owner."""
from __future__ import annotations

import json
from enum import IntEnum
from pathlib import Path
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory

from pal.foundation import utc_now
from pal.identity.contracts import PalPersonaProfile, PalPreferencesProfile


class StorageCode(IntEnum):
    OK = 0
    UNAVAILABLE = 1
    INVALID = 2
    STORAGE = 3
    BUSY = 4


class StorageExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


PresetRow = tuple[str, str, str, str | None, str | None, str | None]
PreferenceRow = tuple[str, str | None, str | None, str | None]
StorageReceipt = tuple[int, int, int, int, PresetRow | None, PreferenceRow | None]
StorageCommand = tuple[int] | tuple[int, str] | tuple[int, str | None, str]


class RepositoryBinding(Protocol):
    def status(self) -> StorageReceipt: ...
    def apply(self, value: StorageCommand) -> StorageReceipt: ...


class IdentityRepositoryModule(Protocol):
    IDENTITY_REPOSITORY_ENABLED: int
    def IdentityRepository(self, path: str) -> RepositoryBinding: ...


class NativeIdentityStorageError(RuntimeError):
    def __init__(self, status: StorageCode, sqlite_code: int, cleanup: int, extent: StorageExtent):
        self.status, self.sqlite_code, self.cleanup_code, self.extent = status, sqlite_code, cleanup, extent
        super().__init__(f"native identity storage {status.name.lower()}; sqlite={sqlite_code}; "
                         f"cleanup={cleanup}; extent={extent.name.lower()}")


class NativeIdentityRepository:
    """The existing SQLite rows, not a second Python identity repository."""

    def __init__(self, module: object, database: Path) -> None:
        native = cast(IdentityRepositoryModule, module)
        factory = bind_native_factory(lambda: ((native.IDENTITY_REPOSITORY_ENABLED,), native.IdentityRepository),
                                      (1,), "native durable identity contract unavailable")
        owner = factory(str(database.resolve()))
        self._unpack(owner.status(), committed=False)
        self._owner: RepositoryBinding | None = owner

    @staticmethod
    def _unpack(receipt: StorageReceipt, *, committed: bool) -> tuple[PresetRow | None, PreferenceRow | None]:
        code, sqlite_code, cleanup, extent_code, person, preferences = receipt
        status, extent = StorageCode(code), StorageExtent(extent_code)
        if status is not StorageCode.OK:
            raise NativeIdentityStorageError(status, sqlite_code, cleanup, extent)
        if committed != (extent is StorageExtent.COMMITTED) or extent is StorageExtent.UNKNOWN:
            raise NativeIdentityStorageError(StorageCode.INVALID, sqlite_code, cleanup, extent)
        return person, preferences

    def _call(self, value: StorageCommand, *, committed: bool = False) -> tuple[PresetRow | None, PreferenceRow | None]:
        owner = self._owner
        if owner is None:
            raise NativeIdentityStorageError(StorageCode.UNAVAILABLE, 0, 0, StorageExtent.NOT_APPLIED)
        return self._unpack(owner.apply(value), committed=committed)

    def read_profiles(self) -> tuple[PalPersonaProfile | None, PalPreferencesProfile | None]:
        person, prefs = self._call((0,))
        # The database owner hands out raw JSON values. This cold converter
        # preserves the existing Python value spelling, including arbitrary
        # user preferences and precision of their integers, before the
        # native projection owner publishes its prepared prompt.
        persona = None if person is None else PalPersonaProfile(
            person[0], person[1], person[2], person[3], person[4],
            list((json.loads(person[5]) if person[5] is not None else None) or []))
        preferences = None if prefs is None else PalPreferencesProfile(
            prefs[0], prefs[1], prefs[2],
            dict((json.loads(prefs[3]) if prefs[3] is not None else None) or {}))
        return persona, preferences

    def ensure_defaults(self) -> None:
        self._call((1, utc_now()), committed=True)

    def update_user_preferences(self, *, timezone: str | None = None) -> None:
        self._call((2, timezone, utc_now()), committed=True)

    def close(self) -> None:
        # Releasing the last Portal receiver joins its FF lane. An already
        # entered method retains the receiver until its exact receipt.
        self._owner = None
