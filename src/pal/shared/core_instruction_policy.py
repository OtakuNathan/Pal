"""Static system instruction texts shared with the compiled Native Prompt owner."""
from __future__ import annotations

from dataclasses import dataclass
from importlib.resources import files
import json

from pal.shared.prompting import PromptFragment


@dataclass(frozen=True)
class CoreInstruction:
    section: str
    title: str
    content: str
    priority: int


CORE_SYSTEM_INSTRUCTIONS = tuple(
    CoreInstruction(section, item["title"], item["content"], item["priority"])
    for section, item in json.loads(files("pal.shared").joinpath("core_instruction_policy.json").read_text(encoding="utf-8")).items()
)


def core_instruction_fragment(section: str) -> PromptFragment:
    value = next(item for item in CORE_SYSTEM_INSTRUCTIONS if item.section == section)
    return PromptFragment(section=value.section, title=value.title, content=value.content,
                          priority=value.priority, metadata={"prompt_target": "system"})
