"""Value-only declaration contract shared by installed plugin facades."""
from collections.abc import Iterable
import json

from pal.execution.native_tool_facet import FacetPublication
from pal.skill.contracts import SkillDescriptor


TOPIC = "pal.declared-skills.v1"


def publish_declarations(skills: Iterable[SkillDescriptor]) -> FacetPublication:
    return FacetPublication(TOPIC, json.dumps([skill.to_dict() for skill in skills], ensure_ascii=False, allow_nan=False))
