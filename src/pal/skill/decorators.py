from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Callable

from pal.foundation.persistence import utc_now
from pal.skill.contracts import SKILL_SOURCE_DECLARED, SKILL_STATUS_ACTIVE, SkillDescriptor


@dataclass(frozen=True)
class SkillBlueprint:
    skill_id: str
    title: str
    summary: str
    manual_text: str
    source_kind: str = SKILL_SOURCE_DECLARED
    activation_terms: tuple[str, ...] = ()
    capability_refs: tuple[str, ...] = ()
    enabled: bool = True
    metadata: dict[str, Any] = field(default_factory=dict)


def descriptor_from_skill_blueprint(blueprint: SkillBlueprint, *, module_id: str) -> SkillDescriptor:
    now = utc_now()
    return SkillDescriptor(
        skill_id=blueprint.skill_id,
        module_id=module_id,
        title=blueprint.title,
        summary=blueprint.summary,
        manual_text=blueprint.manual_text,
        source_kind=SKILL_SOURCE_DECLARED,
        activation_terms=blueprint.activation_terms,
        capability_refs=blueprint.capability_refs,
        enabled=blueprint.enabled,
        status=SKILL_STATUS_ACTIVE if blueprint.enabled else "disabled",
        use_when=blueprint.summary,
        source_format="decorator",
        metadata=blueprint.metadata,
        created_at=now,
        updated_at=now,
    )


def skill(
    *,
    skill_id: str,
    title: str,
    summary: str,
    manual_text: str,
    source_kind: str = SKILL_SOURCE_DECLARED,
    activation_terms: tuple[str, ...] = (),
    capability_refs: tuple[str, ...] = (),
    enabled: bool = True,
    metadata: dict[str, Any] | None = None,
) -> Callable[[Any], Any]:
    def decorator(obj: Any) -> Any:
        existing = list(getattr(obj, "__skill_blueprints__", ()))
        existing.append(
            SkillBlueprint(
                skill_id=skill_id,
                title=title,
                summary=summary,
                manual_text=manual_text,
                source_kind=source_kind,
                activation_terms=tuple(activation_terms),
                capability_refs=tuple(capability_refs),
                enabled=bool(enabled),
                metadata=dict(metadata or {}),
            )
        )
        obj.__skill_blueprints__ = existing
        return obj

    return decorator
