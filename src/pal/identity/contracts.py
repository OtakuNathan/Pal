from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Protocol


@dataclass(frozen=True)
class PalPersonaProfile:
    persona_id: str
    display_name: str
    language: str
    vibe: str | None = None
    tone: str | None = None
    core_policy: list[str] = field(default_factory=list)


@dataclass(frozen=True)
class PalPreferencesProfile:
    preference_id: str
    style_preference: str | None = None
    timezone: str | None = None
    preferences_blob: dict[str, Any] = field(default_factory=dict)


class IdentityServicePort(Protocol):
    @property
    def native_prompt_supported(self) -> bool: ...

    def native_prompt_projection(self, pinned: str, *, refresh: bool) -> tuple[str, str]: ...
    def close(self) -> None: ...

    def ensure_defaults(self) -> None:
        ...

    def get_persona(self) -> PalPersonaProfile | None:
        ...

    def get_preferences(self) -> PalPreferencesProfile | None:
        ...

    def refresh_projection(
        self,
    ) -> tuple[PalPersonaProfile | None, PalPreferencesProfile | None]:
        ...

    def update_preferences(self, *, timezone: str | None = None) -> PalPreferencesProfile:
        ...
