"""Durable triage-entry projection and compact Resident notification."""
from __future__ import annotations

from html import escape
from typing import Any, Mapping

from pal.bunshin.contracts import AggregateType
from pal.bunshin.workflow_status import _triage_subject
from pal.foundation.diagnostics import diagnostic_summary, diagnostic_text

TRIAGE_PACKET = "workflow_triage_required"


def triage_payload(*, task_name, workflow_id, subject, stage, blocker, report):
    reason = (blocker.get("question") or blocker.get("reason") or blocker.get("message")
              or report.get("unknown_reason") or report.get("reason")
              or diagnostic_summary(str(report.get("error") or "")) or blocker.get("kind")
              or "No detailed reason was recorded.")
    return {"task_name": task_name, "workflow_id": workflow_id, "subject": subject,
            "stage": stage, "reason": reason}


def triage_notice_text(payload: Mapping[str, Any]) -> str:
    def field(name, limit):
        text = " ".join(diagnostic_text(str(payload.get(name) or "").replace("\0", " "), limit=None).split())
        return escape(text if len(text) <= limit else text[:limit - 1] + "…", quote=False)

    return ("<bunshin_triage_event>\n"
            f"**{field('task_name', 140)}** (`{field('workflow_id', 90)}`) needs triage.\n"
            f"- {field('subject', 100)} · `{field('stage', 100)}`\n"
            f"- Reason: {field('reason', 600)}\n"
            "Runtime observation, not a user request.\n"
            "</bunshin_triage_event>")


def matches_triage_entry(repository, payload):
    snapshot = repository.snapshots.read_snapshot(AggregateType(payload["aggregate_type"]), payload["aggregate_id"])
    return (snapshot is not None and snapshot.workflow_id == payload["workflow_id"]
            and snapshot.state == "TRIAGE_REQUIRED"
            and snapshot.payload.get("triage_entry_id") == payload["triage_entry_id"])


def publish_triage_notice(effects, effect):
    node = effects._effect_snapshot(effect)
    entry = effect["payload"]
    entry_id = entry["triage_entry_id"]
    if (effects.publish_workflow_event is None or node.state != "TRIAGE_REQUIRED"
            or node.payload.get("triage_entry_id") != entry_id):
        return {}
    snapshots = effects.repository.snapshots
    workflow = snapshots.read_snapshot(AggregateType.WORKFLOW, node.workflow_id)
    from pal.bunshin.skill_workflows import is_skill_review
    if workflow is None or is_skill_review(node.workflow_id, workflow.payload):
        return {}
    task_id = str(workflow.payload.get("task_id") or "")
    task = snapshots.read_snapshot(AggregateType.TASK, task_id) if task_id else None
    task_name = str((task.payload.get("title") if task else None) or workflow.payload.get("workflow_name") or task_id)
    report = {}
    for key in ("verification_artifact_ref", "failure_artifact_ref"):
        ref = entry.get(key) or {}
        if ref.get("sha256"):
            try:
                value = effects.service.artifacts.read_json(ref)
            except (OSError, ValueError, KeyError):
                # A missing report must not also bury the fact that work stopped.
                continue
            if isinstance(value, Mapping):
                report.update(value)
    subject = _triage_subject(node)
    effects.publish_workflow_event({
        **triage_payload(task_name=task_name, workflow_id=node.workflow_id, subject=subject,
                         stage=entry.get("triage_resume_state") or node.state,
                         blocker=entry.get("blocker") or {}, report=report),
        "event_kind": TRIAGE_PACKET, "aggregate_type": node.aggregate_type.value,
        "aggregate_id": node.aggregate_id, "triage_entry_id": entry_id,
        "triaged_at": entry["triaged_at"],
    })
    return {}
