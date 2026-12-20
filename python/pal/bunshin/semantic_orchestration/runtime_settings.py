"""Mutable policy shared by future attempts; each attempt snapshots it into its pack."""
from dataclasses import dataclass
from pal.bunshin.role_reads import SkillView


@dataclass
class RoleRuntimeSettings:
    _prompt_logging: bool = False
    skill_view: SkillView | None = None

    @property
    def prompt_logging(self) -> bool:
        return self._prompt_logging

    def set_prompt_logging(self, enabled: bool) -> None:
        self._prompt_logging = bool(enabled)
