"""Static policy sources for the pal.self.maintenance reference.

The native prompt owner composes requests. These values expose the shared
instruction text to readers without constructing a prompt or a turn.
"""
from importlib.resources import files

from pal.shared.core_instruction_policy import CORE_SYSTEM_INSTRUCTIONS

# Read the same static resources as the native build. The Python tool
# routing helpers and Bunshin guidance serve different prompt consumers.
_resources = files("pal.shared")
REPOSITORY_WORK_GUIDANCE = _resources.joinpath("resident_repository_guidance.txt").read_text(encoding="utf-8").strip()
TOOL_ROUTING_DEVELOPER_GUIDANCE = _resources.joinpath("resident_tool_guidance.txt").read_text(encoding="utf-8").strip()

__all__ = (
    "CORE_SYSTEM_INSTRUCTIONS",
    "REPOSITORY_WORK_GUIDANCE",
    "TOOL_ROUTING_DEVELOPER_GUIDANCE",
)
