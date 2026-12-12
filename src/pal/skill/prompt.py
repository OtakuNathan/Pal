from __future__ import annotations

from dataclasses import dataclass

from pal.skill.guidance import SKILL_GUIDE
from pal.shared import PromptAssemblyContext, PromptFragment


@dataclass
class SkillPromptFragmentProvider:
    provider_id: str = "skill.prompt.default"
    module_id: str = "skill"

    def build_prompt_fragments(self, context: PromptAssemblyContext) -> list[PromptFragment]:
        _ = context
        return [
            PromptFragment(
                section="skill_guide",
                title="Skill Guide",
                content=SKILL_GUIDE,
                priority=72,
                metadata={
                    "module_id": self.module_id,
                    "kind": "skill_guide",
                    "prompt_target": "developer",
                },
            ),
        ]
