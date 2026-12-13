"""Static policy sources for the pal.self.maintenance reference.

The native prompt owner composes requests. These values expose the shared
instruction text to readers without constructing a prompt or a turn.
"""
from pal.shared.core_instruction_policy import CORE_SYSTEM_INSTRUCTIONS
from pal.shared.repository_guidance import REPOSITORY_WORK_GUIDANCE
from pal.shared.tool_routing import (
    TOOL_EFFICIENCY_DEVELOPER_GUIDANCE,
    TOOL_EXECUTION_SYSTEM_POLICY,
    TOOL_ROUTING_DEVELOPER_GUIDANCE,
)

__all__ = (
    "CORE_SYSTEM_INSTRUCTIONS",
    "REPOSITORY_WORK_GUIDANCE",
    "TOOL_EFFICIENCY_DEVELOPER_GUIDANCE",
    "TOOL_EXECUTION_SYSTEM_POLICY",
    "TOOL_ROUTING_DEVELOPER_GUIDANCE",
)
