"""Declared skills scoped to the resident's immutable callback table."""
from __future__ import annotations

from collections.abc import Iterator, Mapping
from contextlib import contextmanager
from contextvars import ContextVar
from dataclasses import dataclass
from weakref import WeakKeyDictionary

from pydantic import TypeAdapter

from pal.execution.native_tool_facet import FacetCallScope, FacetPublication
from pal.skill.contracts import SKILL_SOURCE_DECLARED, SkillDescriptor
from pal.skill.repository import SkillRepository


@dataclass
class Declaration:
    value: SkillDescriptor


class Declarations:
    """A surviving producer keeps its edits. Replacing it rebuilds only its rows."""

    def __init__(self, store: SkillRepository):
        self.store = store
        self._codec = TypeAdapter(tuple[SkillDescriptor, ...])
        self._sources: WeakKeyDictionary[FacetPublication, tuple[Declaration, ...]] = WeakKeyDictionary()
        self._view: ContextVar[Mapping[str, Declaration]] = ContextVar("published_skills")

    def bind(self, sources: Mapping[str, FacetPublication]) -> FacetCallScope:
        rows: dict[str, Declaration] = {}
        for module_id, source in sources.items():
            declarations = self._sources.get(source)
            if declarations is None:
                descriptors = self._codec.validate_json(source.payload, strict=True)
                declarations = tuple(Declaration(self.store.preview_skill(item, None)) for item in descriptors)
                self._sources[source] = declarations
            for row in declarations:
                skill = row.value
                if (skill.source_kind != SKILL_SOURCE_DECLARED or skill.module_id != module_id
                        or not skill.skill_id.strip() or skill.skill_id in rows):
                    raise ValueError("invalid or duplicate declared skill")
                rows[skill.skill_id] = row

        @contextmanager
        def enter() -> Iterator[None]:
            token = self._view.set(rows)
            try:
                yield
            finally:
                self._view.reset(token)

        return enter

    def get(self, skill_id: str) -> Declaration | None:
        return self._view.get().get(skill_id)

    def list_skills(self, *, enabled_only: bool, active_only: bool) -> tuple[SkillDescriptor, ...]:
        # A legacy database may contain declarations from a different graph.
        skills = {key: row.value for key, row in self._view.get().items()}
        skills.update((item.skill_id, item) for item in self.store.list_skills()
                      if item.source_kind != SKILL_SOURCE_DECLARED)
        return tuple(skill for _, skill in sorted(skills.items())
                     if (not (enabled_only or active_only) or skill.enabled)
                     and (not active_only or skill.active))
