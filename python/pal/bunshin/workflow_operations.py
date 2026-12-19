"""Public workflow writes shared by the legacy provider and the resident Manager."""
from __future__ import annotations

from typing import Any, TYPE_CHECKING

if TYPE_CHECKING:
    from pal.bunshin.service import BunshinWorkflowService


WORKFLOW_REQUEST_REJECTED = "workflow_request_rejected"
TASK_DELIVERY_REPLAY_FAILED = "task_delivery_replay_failed"


WORKFLOW_WRITES = frozenset({
    "control_workflow", "resume_workflow", "archive_workflow", "restart_execution",
    "resolve_triage", "submit_artifact", "submit_human_decision",
})


def apply_workflow_write(service: BunshinWorkflowService, method: str, data: dict[str, Any]) -> dict[str, Any]:
    if method == "submit_artifact":
        metadata = dict(data.get("metadata") or {})
        metadata.pop("trusted_internal_source", None)
        return service.submit_artifact({**data, "metadata": metadata, "trusted_internal_source": False})
    workflow = data["workflow_id"]
    actor = data["actor"]
    if method == "archive_workflow":
        return service.archive_workflow(workflow_id=workflow, actor=actor, reason=data["reason"])
    channel = data["source_channel"]
    if method == "control_workflow":
        return service.control_workflow(workflow_id=workflow, command=data["command"], actor=actor,
                                        source_channel=channel, reason=data["reason"])
    if method == "resume_workflow":
        return service.resume_workflow(workflow_id=workflow, actor=actor, source_channel=channel)
    if method == "restart_execution":
        return service.restart_execution_from_architecture(
            workflow_id=workflow, actor=actor, source_channel=channel, reason=data["reason"],
        )
    if method == "resolve_triage":
        return service.resolve_triage(workflow_id=workflow, actor=actor, source_channel=channel,
                                      subject=data["subject"], resolution=data["resolution"])
    if method == "submit_human_decision":
        return service.submit_human_decision({
            "workflow_id": workflow, "actor": actor, "source_channel": channel,
            "decision": data["decision"], "edit_instruction": data.get("edit_instruction"),
        })
    raise ValueError("unknown public workflow operation")
