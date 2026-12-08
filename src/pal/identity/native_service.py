"""Thin Portal facade for the complete native resident identity owner."""
from __future__ import annotations

from pathlib import Path
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory

from pal.foundation import utc_now
from pal.identity.contracts import PalPersonaProfile, PalPreferencesProfile
from pal.identity.native_projection import SnapshotValue, decode_snapshot
from pal.identity.native_repository import NativeIdentityRepository, NativeIdentityStorageError, StorageCode, StorageExtent, StorageCommand, StorageReceipt


ServiceCommand = StorageCommand | tuple[int, str, bool]
ServiceReceipt = tuple[StorageReceipt, SnapshotValue, tuple[str, str]]


class IdentityBinding(Protocol):
    def status(self) -> StorageReceipt: ...
    def apply(self, command: ServiceCommand) -> ServiceReceipt: ...


class IdentityModule(Protocol):
    RESIDENT_IDENTITY_ENABLED: int
    def ResidentIdentity(self, path: str) -> IdentityBinding: ...


class NativeIdentityService:
    native_prompt_supported = True

    def __init__(self, module: object, database: Path) -> None:
        native = cast(IdentityModule, module)
        factory = bind_native_factory(lambda: ((native.RESIDENT_IDENTITY_ENABLED,), native.ResidentIdentity),
                                      (1,), "native resident identity owner unavailable")
        owner = factory(str(database.resolve()))
        NativeIdentityRepository._unpack(owner.status(), committed=False)
        self._owner: IdentityBinding | None = owner

    def _call(self, command: ServiceCommand, *, committed: bool = False) -> tuple[SnapshotValue, tuple[str, str]]:
        owner = self._owner
        if owner is None:
            raise NativeIdentityStorageError(StorageCode.UNAVAILABLE, 0, 0, StorageExtent.NOT_APPLIED)
        status, snapshot, prompt = owner.apply(command)
        NativeIdentityRepository._unpack(status, committed=committed)
        return snapshot, prompt

    def ensure_defaults(self) -> None:
        self._call((1, utc_now()), committed=True)

    def refresh_projection(self) -> tuple[PalPersonaProfile | None, PalPreferencesProfile | None]:
        snapshot, _ = self._call((0,))
        return decode_snapshot(snapshot)

    def get_persona(self) -> PalPersonaProfile | None:
        snapshot, _ = self._call((3,))
        return decode_snapshot(snapshot)[0]

    def get_preferences(self) -> PalPreferencesProfile | None:
        snapshot, _ = self._call((3,))
        return decode_snapshot(snapshot)[1]

    def update_preferences(self, *, timezone: str | None = None) -> PalPreferencesProfile:
        snapshot, _ = self._call((2, timezone, utc_now()), committed=True)
        preferences = decode_snapshot(snapshot)[1]
        if preferences is None:
            raise RuntimeError("native resident identity omitted its committed preference receipt")
        return preferences

    def native_prompt_projection(self, pinned: str, *, refresh: bool) -> tuple[str, str]:
        _, prompt = self._call((4, pinned, refresh))
        return prompt

    def close(self) -> None:
        self._owner = None
