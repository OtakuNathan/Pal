from __future__ import annotations

from dataclasses import dataclass

from pal.checklist.service import ChecklistService
from pal.checklist.guidance import OPERATING_RULE, TASK_FLOW
from pal.shared import PromptAssemblyContext, PromptFragment


@dataclass
class ChecklistPromptFragmentProvider:
    service: ChecklistService
    provider_id: str = "checklist.prompt.default"
    module_id: str = "checklist"

    def build_prompt_fragments(self, context: PromptAssemblyContext) -> list[PromptFragment]:
        _ = context
        fragments = [
            PromptFragment(
                section="operating_guidance",
                title="Checklist Work Cursor",
                content=OPERATING_RULE,
                priority=90,
                metadata={
                    "module_id": self.module_id,
                    "kind": "checklist_operating_rule",
                    "prompt_target": "developer",
                },
            ),
            PromptFragment(
                section="task_flow",
                title="Task Flow",
                content=TASK_FLOW,
                priority=91,
                metadata={
                    "module_id": self.module_id,
                    "kind": "checklist_task_flow",
                    "prompt_target": "developer",
                },
            )
        ]
        snapshot = self.service.show()
        remaining = ([str(item["step"]) for item in snapshot.plan if item["status"] != "completed"]
                     if snapshot is not None else [])
        fragments.append(
            PromptFragment(
                section="task_flow",
                title="Checklist State",
                content=f"Checklist: {len(remaining)} unfinished steps.",
                priority=10,
                metadata={
                    "module_id": self.module_id,
                    "kind": "checklist_state",
                    "prompt_target": "runtime_reminder",
                    "block_id": "checklist_state",
                    "history_state": {"active": snapshot is not None, "remaining": remaining},
                },
            )
        )
        return fragments


__all__ = ["ChecklistPromptFragmentProvider"]
