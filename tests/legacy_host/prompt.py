from __future__ import annotations

from dataclasses import dataclass

from pal.shared import PromptAssemblyContext, PromptFragment, PromptFragmentProvider
from pal.shared.repository_guidance import REPOSITORY_WORK_GUIDANCE
from tests.legacy_host.core_instruction_policy import core_instruction_fragment
from pal.shared.tool_routing import (
    TOOL_EFFICIENCY_DEVELOPER_GUIDANCE,
    TOOL_EXECUTION_SYSTEM_POLICY,
    TOOL_ROUTING_DEVELOPER_GUIDANCE,
)


@dataclass
class MinimalOperatingRulesPromptFragmentProvider(PromptFragmentProvider):
    provider_id: str = "core.prompt.minimal_rules"
    module_id: str = "core"

    def build_prompt_fragments(self, context: PromptAssemblyContext) -> list[PromptFragment]:
        _ = context
        return [
            PromptFragment(
                section="system_map",
                title="System Map",
                content=(
                    "Pal interacts with users through channels and acts through dynamically mounted runtime capabilities. "
                    "Direct tools are not the complete capability inventory; use search_tools when an unfamiliar ability "
                    "is needed, and consult the live search domains catalog in tool_policy rather than assuming a fixed list.\n"
                    "Memory holds durable facts and experience; skills provide reusable procedures; proactive schedules "
                    "future work. Current availability and execution outcomes come from live tools, not this map.\n"
                    "For diagnosis, inspect the owning hub or one named object; respect diagnostics.partial and "
                    "unavailable sections rather than inferring health from missing data."
                ),
                priority=80,
                metadata={"prompt_target": "system"},
            ),
            core_instruction_fragment("source_of_truth"),
            core_instruction_fragment("prompt_context_policy"),
            core_instruction_fragment("operating_rules"),
            PromptFragment(
                section="operating_guidance",
                title="Operating Guidance",
                content=(
                    "- Answer directly when the available context is sufficient.\n- Use tools only when needed to act, "
                    "search, recall, inspect, verify, or mutate state.\n- Development follow-through: an implementation "
                    "request continues through modification, appropriate verification, and delivery, or to a concrete "
                    "blocker; an analysis or planning request does not write code uninvited.\n- For plugin maintenance use "
                    "pal.plugin.development. For host configuration and cross-module changes use pal.self.maintenance. "
                    "Reuse an applicable loaded manual, or inject the known skill directly when needed.\n"
                    "- Verification scope: unless the user specifies otherwise, run the checks the "
                    "change's risk requires; do not repeat already-passed checks when nothing relevant changed, and "
                    "report checks omitted under the user's requested scope.\n- Do not claim shell, file, browser, or tool"
                    " access is unavailable merely because built-in model tools are unavailable; Pal capabilities are the"
                    " execution path. Check the current tool surface and use `run_shell` when it is available for shell "
                    "commands.\n\n"
                    + REPOSITORY_WORK_GUIDANCE
                ),
                priority=90,
                metadata={"prompt_target": "developer"},
            ),
            core_instruction_fragment("priority"),
            PromptFragment(
                section="tool_policy",
                title="Tool Policy",
                content=TOOL_EXECUTION_SYSTEM_POLICY,
                priority=92,
                metadata={"prompt_target": "system"},
            ),
            PromptFragment(
                section="tool_routing",
                title="Tool Routing",
                content=TOOL_ROUTING_DEVELOPER_GUIDANCE,
                priority=92,
                metadata={"prompt_target": "developer"},
            ),
            PromptFragment(
                section="tool_efficiency",
                title="Tool Efficiency",
                content=TOOL_EFFICIENCY_DEVELOPER_GUIDANCE,
                priority=93,
                metadata={"prompt_target": "developer"},
            ),
            core_instruction_fragment("mutation_policy"),
            PromptFragment(
                section="knowledge_storage_boundary",
                title="Knowledge Storage Boundary",
                content=(
                    "Store durable facts, user preferences, and repair experience in memory, and reusable procedures "
                    "in skills. Current runtime state is an observation, not durable truth."
                ),
                priority=97,
                metadata={"prompt_target": "developer"},
            ),
        ]
