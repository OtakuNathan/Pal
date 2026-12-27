"""Frozen policy for the Python oracle only."""
import json
from pathlib import Path

from pal.shared.core_instruction_policy import CoreInstruction
from pal.shared.prompting import PromptFragment

CORE_SYSTEM_INSTRUCTIONS = tuple(
    CoreInstruction(section, item["title"], item["content"], item["priority"])
    for section, item in json.loads(Path(__file__).with_suffix(".json").read_text(encoding="utf-8")).items()
)


def core_instruction_fragment(section: str) -> PromptFragment:
    value = next(item for item in CORE_SYSTEM_INSTRUCTIONS if item.section == section)
    return PromptFragment(section=value.section, title=value.title, content=value.content,
                          priority=value.priority, metadata={"prompt_target": "system"})
