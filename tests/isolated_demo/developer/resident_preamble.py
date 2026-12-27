"""Expected sections from the reviewed HTTP fixture, independent of production resources."""
import json
from pathlib import Path

TEXT = Path(__file__).with_suffix(".txt").read_text().removesuffix("\n")


def section(name):
    return TEXT.split(f"<{name}>\n", 1)[1].split(f"\n</{name}>", 1)[0]


# The dialogue tests compare serialized requests.
REPOSITORY_WORK_GUIDANCE = json.dumps(section("repository_guidance"))[1:-1]
CORE_SYSTEM_INSTRUCTIONS = tuple(section(name) for name in (
    "source_of_truth", "prompt_context_policy", "priority", "core_policies",
))
