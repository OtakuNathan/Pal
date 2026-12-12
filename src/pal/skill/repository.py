from __future__ import annotations

from dataclasses import dataclass, field, replace
from typing import Any, Iterable

from peewee import DoesNotExist

from pal.skill.models import SkillModel
from pal.foundation.persistence import utc_now
from pal.skill.contracts import (
    SKILL_SOURCE_DECLARED,
    SKILL_STATUS_ACTIVE,
    SKILL_STATUS_DEPRECATED,
    SKILL_STATUS_DISABLED,
    SkillApplicabilitySTAR,
    SkillDescriptor,
)


def _tuple(value: object) -> tuple[str, ...]:
    if value is None:
        return ()
    if isinstance(value, str):
        return (value,) if value.strip() else ()
    if isinstance(value, Iterable):
        return tuple(str(item) for item in value if str(item).strip())
    return ()


@dataclass
class SkillRepository:
    model: type[SkillModel] = field(default=SkillModel, kw_only=True, repr=False)

    def _project_row(self, descriptor: SkillDescriptor, existing: SkillModel | SkillDescriptor | None) -> dict[str, Any]:
        now = utc_now()
        created_at = descriptor.created_at or (existing.created_at if existing is not None else now)
        updated_at = descriptor.updated_at or now
        metadata = dict(descriptor.metadata or {})
        metadata.update(
            {
                "status": descriptor.status,
                "applicability_star": descriptor.applicability_star.to_dict(),
                "use_when": descriptor.use_when,
                "avoid_when": descriptor.avoid_when,
                "sanitization_notes": list(descriptor.sanitization_notes),
                "source_format": descriptor.source_format,
                "source_refs": list(descriptor.source_refs),
                "version": int(descriptor.version),
            }
        )
        enabled = bool(descriptor.enabled) and descriptor.status not in {SKILL_STATUS_DISABLED, SKILL_STATUS_DEPRECATED}
        return dict(
            skill_id=descriptor.skill_id,
            module_id=descriptor.module_id,
            title=descriptor.title,
            summary=descriptor.summary,
            manual_text=descriptor.manual_text,
            source_kind=descriptor.source_kind,
            activation_terms_blob=list(descriptor.activation_terms),
            capability_refs_blob=list(descriptor.capability_refs),
            metadata_blob=metadata,
            enabled=enabled,
            created_at=created_at,
            updated_at=updated_at,
        )

    def preview_skill(self, descriptor: SkillDescriptor, existing: SkillDescriptor | None) -> SkillDescriptor:
        return _skill_from_model(self.model(**self._project_row(descriptor, existing)))

    def upsert_skill(self, descriptor: SkillDescriptor) -> SkillDescriptor:
        existing = self.model.get_or_none(self.model.skill_id == descriptor.skill_id)
        row = self._project_row(descriptor, existing)
        self.model.insert(**row).on_conflict_replace().execute()
        return self.get_skill(descriptor.skill_id) or descriptor

    def get_skill(self, skill_id: str) -> SkillDescriptor | None:
        try:
            return _skill_from_model(self.model.get_by_id(skill_id))
        except DoesNotExist:
            return None

    def list_skills(self, *, enabled_only: bool = False, active_only: bool = False) -> tuple[SkillDescriptor, ...]:
        query = self.model.select()
        if enabled_only or active_only:
            query = query.where(self.model.enabled == True)  # noqa: E712
        query = query.order_by(self.model.skill_id)
        skills = tuple(_skill_from_model(row) for row in query)
        if active_only:
            skills = tuple(skill for skill in skills if skill.active)
        return skills

    def clear_declared_skills(self) -> None:
        self.model.delete().where(self.model.source_kind == SKILL_SOURCE_DECLARED).execute()

    def delete_declared_skills_for_module(self, module_id: str) -> int:
        return (
            self.model.delete()
            .where((self.model.module_id == module_id) & (self.model.source_kind == SKILL_SOURCE_DECLARED))
            .execute()
        )

    def mark_deprecated(self, skill_id: str) -> SkillDescriptor | None:
        skill = self.get_skill(skill_id)
        if skill is None:
            return None
        return self.upsert_skill(
            SkillDescriptor(
                **{
                    **skill.to_dict(),
                    "applicability_star": skill.applicability_star,
                    "status": SKILL_STATUS_DEPRECATED,
                    "enabled": False,
                    "updated_at": utc_now(),
                }
            )
        )

    def disable_skill(self, skill_id: str) -> SkillDescriptor | None:
        skill = self.get_skill(skill_id)
        if skill is None:
            return None
        return self.upsert_skill(
            SkillDescriptor(
                **{
                    **skill.to_dict(),
                    "applicability_star": skill.applicability_star,
                    "status": SKILL_STATUS_DISABLED,
                    "enabled": False,
                    "updated_at": utc_now(),
                }
            )
        )


@dataclass
class ReadOnlySkillRepository(SkillRepository):
    """Durable user skills plus declarations from this worker's mounted modules.

    Persisted declarations describe the host's module graph, not the worker's.
    Rebuild them locally so publishing and withdrawing capabilities never mutate
    the shared database or resurrect stale host declarations.
    """

    _declared: dict[str, SkillDescriptor] = field(default_factory=dict, init=False)

    def upsert_skill(self, descriptor: SkillDescriptor) -> SkillDescriptor:
        if descriptor.source_kind != SKILL_SOURCE_DECLARED:
            raise PermissionError("worker skill repository is read-only")
        if descriptor.status in {SKILL_STATUS_DISABLED, SKILL_STATUS_DEPRECATED}:
            descriptor = replace(descriptor, enabled=False)
        self._declared[descriptor.skill_id] = descriptor
        return descriptor

    def get_skill(self, skill_id: str) -> SkillDescriptor | None:
        if skill_id in self._declared:
            return self._declared[skill_id]
        skill = super().get_skill(skill_id)
        return skill if skill is not None and skill.source_kind != SKILL_SOURCE_DECLARED else None

    def list_skills(self, *, enabled_only: bool = False, active_only: bool = False) -> tuple[SkillDescriptor, ...]:
        skills = {
            skill.skill_id: skill for skill in super().list_skills()
            if skill.source_kind != SKILL_SOURCE_DECLARED
        }
        skills.update(self._declared)
        return tuple(
            skill for _, skill in sorted(skills.items())
            if (not (enabled_only or active_only) or skill.enabled)
            and (not active_only or skill.active)
        )

    def clear_declared_skills(self) -> None:
        self._declared.clear()

    def delete_declared_skills_for_module(self, module_id: str) -> int:
        removed = [key for key, skill in self._declared.items() if skill.module_id == module_id]
        for key in removed:
            del self._declared[key]
        return len(removed)

    def mark_deprecated(self, skill_id: str) -> SkillDescriptor | None:
        raise PermissionError("worker skill repository is read-only")

    def disable_skill(self, skill_id: str) -> SkillDescriptor | None:
        raise PermissionError("worker skill repository is read-only")


def _skill_from_model(row: SkillModel) -> SkillDescriptor:
    metadata = dict(row.metadata_blob or {})
    status = str(metadata.get("status") or (SKILL_STATUS_ACTIVE if row.enabled else SKILL_STATUS_DISABLED))
    return SkillDescriptor(
        skill_id=row.skill_id,
        module_id=row.module_id,
        title=row.title,
        summary=row.summary,
        manual_text=row.manual_text,
        source_kind=row.source_kind,
        activation_terms=_tuple(row.activation_terms_blob),
        capability_refs=_tuple(row.capability_refs_blob),
        enabled=bool(row.enabled),
        status=status,
        applicability_star=SkillApplicabilitySTAR.from_value(metadata.get("applicability_star")),
        use_when=str(metadata.get("use_when") or ""),
        avoid_when=str(metadata.get("avoid_when") or ""),
        sanitization_notes=_tuple(metadata.get("sanitization_notes")),
        source_format=str(metadata.get("source_format") or ""),
        source_refs=_tuple(metadata.get("source_refs")),
        version=int(metadata.get("version") or 1),
        metadata={key: value for key, value in metadata.items() if key not in _RESERVED_METADATA_KEYS},
        created_at=row.created_at,
        updated_at=row.updated_at,
    )


_RESERVED_METADATA_KEYS = {
    "status",
    "applicability_star",
    "use_when",
    "avoid_when",
    "sanitization_notes",
    "source_format",
    "source_refs",
    "version",
}
