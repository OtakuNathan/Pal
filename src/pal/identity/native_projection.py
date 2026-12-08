"""Typed Portal adapter for the resident identity projection owner."""
from __future__ import annotations

import json
from enum import IntEnum
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory

from pal.identity.contracts import PalPersonaProfile, PalPreferencesProfile

PersonaValue = tuple[str, str, str, str | None, str | None, tuple[str, ...]]
PreferenceEntry = tuple[str, str, str]
PreferencesValue = tuple[str, str | None, str | None, tuple[PreferenceEntry, ...]]
SnapshotValue = tuple[PersonaValue | None, PreferencesValue | None]


class PublishCode(IntEnum):
    OK = 0
    DUPLICATE_PREFERENCE = 1
    UNSUPPORTED_VERSION = 2


class IdentityBinding(Protocol):
    def publish(self, value: SnapshotValue) -> int: ...
    def ready(self) -> bool: ...
    def read(self) -> SnapshotValue: ...
    def prompt(self, value: tuple[str, bool]) -> tuple[str, str]: ...


class IdentityModule(Protocol):
    IDENTITY_PROJECTION_ENABLED: int
    def IdentityProjection(self, version: int) -> IdentityBinding: ...


class NativeIdentityProjection:
    def __init__(self, module: object) -> None:
        native = cast(IdentityModule, module)
        factory = bind_native_factory(lambda: ((native.IDENTITY_PROJECTION_ENABLED,), native.IdentityProjection),
                                      (1,), "native identity projection contract unavailable")
        self._owner = factory(1)

    def publish(self, persona: PalPersonaProfile | None, preferences: PalPreferencesProfile | None) -> None:
        # Arbitrary user preference values are not a native schema. Preserve
        # their persisted encoding and old Python display spelling once at
        # the cold repository edge, not during prompt assembly.
        person: PersonaValue | None = None if persona is None else (
            persona.persona_id, persona.display_name, persona.language,
            persona.vibe, persona.tone, tuple(persona.core_policy),
        )
        prefs: PreferencesValue | None = None if preferences is None else (
            preferences.preference_id, preferences.style_preference, preferences.timezone,
            tuple((key, json.dumps(value, ensure_ascii=True), str(value).strip())
                  for key, value in preferences.preferences_blob.items()),
        )
        status = PublishCode(self._owner.publish((person, prefs)))
        if status is not PublishCode.OK:
            raise ValueError(f"native identity publication failed: {status.name.lower()}")

    def ready(self) -> bool:
        return self._owner.ready()

    def read(self) -> tuple[PalPersonaProfile | None, PalPreferencesProfile | None]:
        return decode_snapshot(self._owner.read())

    def prompt(self, pinned: str, *, refresh: bool) -> tuple[str, str]:
        return self._owner.prompt((pinned, refresh))


def decode_snapshot(value: SnapshotValue) -> tuple[PalPersonaProfile | None, PalPreferencesProfile | None]:
    person, prefs = value
    persona = None if person is None else PalPersonaProfile(
        person[0], person[1], person[2], person[3], person[4], list(person[5]))
    preferences = None if prefs is None else PalPreferencesProfile(
        prefs[0], prefs[1], prefs[2], {key: json.loads(value) for key, value, _ in prefs[3]})
    return persona, preferences
