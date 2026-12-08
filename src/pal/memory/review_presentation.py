"""Channel-neutral review rendering, portable oracle and public diagnostic boundary."""
from __future__ import annotations

from typing import Any

from pal.control.contracts import (ControlDelivery, ControlRoute, InteractionButtonSpec, InteractionInputSpec,
    InteractionItemSpec, InteractionMessageSpec)
from pal.control.interactions import delivery_for_interaction, delivery_for_reply
from pal.foundation.diagnostics import diagnostic_reason
from pal.memory.proposals import STAR_FIELDS


FIELD_LABELS = {"title": "Title", "summary": "Body", "search_text": "Search text", "topics": "Topics",
    "situation": "Situation", "task": "Task", "action": "Action", "result": "Result"}


def _batch_failure_notice(result: dict[str, Any]) -> str:
    reasons = []
    for receipt in (result, *result.get("results", ())):
        metadata = receipt.get("metadata") or {}
        reason = metadata.get("error") or metadata.get("backend_error") or metadata.get("reason")
        if reason:
            reasons.append(diagnostic_reason(reason))
    cause = diagnostic_reason("; ".join(dict.fromkeys(reasons)))
    return (f"Batch returned {result.get('status', 'error')}. " + (cause + "\n" if cause else "")
            + "Review decisions are saved. Inspect the provider result before retrying.")


def editable_fields(draft: dict[str, Any]) -> list[str]:
    return ["title", "summary", "search_text", "topics", *(STAR_FIELDS if draft["content"]["kind"] == "case" else ())]


def panel_notice(state: dict[str, Any], banner: str) -> tuple[bool, str]:
    error = state["error"]
    provider_result = state.get("result", {}).get("provider_result")
    if error and isinstance(provider_result, dict):
        # Reopened cards may contain an older full diagnostic dump.
        error = _batch_failure_notice(provider_result)
    return bool(banner or error), (banner or diagnostic_reason(error)) if banner or error else ""


def portable_delivery(state: dict[str, Any], route: ControlRoute | None, *, view: str = "overview", candidate_id: str = "", field: str = "", banner: str = "", opening: bool = False) -> ControlDelivery:
    batch_id = state["batch_id"]
    revision = str(state["revision"])

    def button(label: str, operation: str, candidate: str = "", key: str = "") -> InteractionButtonSpec:
        return InteractionButtonSpec(label, "control.action.dispatch", {
            "action_kind": "memory_candidate_decision", "target_scope": "memory", "target_id": batch_id,
            "args": {"decision": operation, "revision": revision, "candidate_id": candidate, "field": key}})

    if state["status"] == "completed":
        result = state["result"]
        text = "This proposal was invalidated by explicit forgetting; it was not submitted." if result.get("invalidated") else f"Memory review complete: {result.get('accepted', 0)} accepted, {result.get('skipped', 0)} skipped."
        if state["diagnostics"]:
            text += f"\nExtraction normalized or skipped {len(state['diagnostics'])} format issues."
        if opening:
            # A fresh client may have no card to resolve (including when
            # every optional candidate was rejected during normalization).
            return delivery_for_reply(route, text)
        spec = InteractionMessageSpec(batch_id, "memory_candidate_approval", route, text, revision=revision)
        return delivery_for_interaction(route, "interactive_resolve", spec)
    drafts = state["drafts"]
    counts = {key: sum(item["decision"] == key for item in drafts) for key in ("pending", "accepted", "skipped")}
    text = f"Memory proposals: {counts['pending']} pending · {counts['accepted']} accepted · {counts['skipped']} rejected\nReview one candidate at a time. Nothing is saved until final submission."
    text += "\nBatch: " + batch_id
    text += "\nReopen: /memory_review " + batch_id
    if state["source"].get("source_label"):
        text += "\nSource: " + str(state["source"]["source_label"])
    if state["diagnostics"]:
        text += f"\nExtraction normalized or skipped {len(state['diagnostics'])} format issues."
    append_notice, notice = panel_notice(state, banner)
    if append_notice:
        text += "\n" + notice
    selected = next((item for item in drafts if item["candidate_id"] == candidate_id), None)
    if view not in {"view", "edit", "field"} or selected is None:
        selected = next((item for item in drafts if item["decision"] == "pending"), None)
    if selected:
        text += f"\nCandidate {drafts.index(selected) + 1} of {len(drafts)}"
    inputs: tuple[InteractionInputSpec, ...] = ()
    items: list[InteractionItemSpec] = []
    rows: list[tuple[InteractionButtonSpec, ...]] = []
    if view in {"edit", "field"} and selected:
        content = selected["content"]
        if view == "field" and field in editable_fields(selected):
            value = content.get("star", {}).get(field, "") if field in STAR_FIELDS else content.get(field, "")
            if field == "topics":
                value = "\n".join(value)
            inputs = (InteractionInputSpec("value", FIELD_LABELS[field], value,
                button("Save changes", "save", candidate_id, field)),)
        else:
            rows.extend((button(FIELD_LABELS[key], "field", candidate_id, key),) for key in editable_fields(selected))
        rows.append((button("Back", "view", candidate_id),))
        text += "\nEditing: " + content["title"]
    elif selected:
        visible = [selected]
        for draft in visible:
            item = draft["content"]
            label = {"pending": "Pending", "accepted": "Accepted", "skipped": "Rejected"}[draft["decision"]]
            if draft["edited"]:
                label += " · Edited"
            task_id = state["source"].get("task_id") or item.get("task_id")
            detail = ("Scope: task · " + str(task_id) if task_id else "Scope: system") + "\n\n" + item["summary"]
            detail += "\n\nTopics: " + ", ".join(item["topics"])
            if item.get("star"):
                detail += "\n\n" + "\n\n".join(f"{FIELD_LABELS[key]}:\n{value}" for key, value in item["star"].items())
            if item.get("why_durable"):
                detail += "\n\nReason to retain: " + item["why_durable"]
            detail += "\n\nSearch text:\n" + item["search_text"] + "\n\nSource excerpt / retrieval context:\n" + item["source_excerpt"]
            cid = draft["candidate_id"]
            items.append(InteractionItemSpec(cid, f"{cid} · {item['kind']} · {item['title']}", detail, label,
                ((button("Accept", "accept", cid), button("Reject", "skip", cid), button("Edit", "edit", cid)),)))
        if not counts["pending"]:
            rows.append((button("Back to final review", "overview"),))
    else:
        text += "\n\nFinal review — submit the accepted items together, or revisit a candidate."
        for draft in drafts:
            label = "Accepted" if draft["decision"] == "accepted" else "Rejected"
            text += f"\n{draft['candidate_id']} · {label} · {draft['content']['title']}"
        rows.append((button("Submit accepted items" if counts["accepted"] else "Finish without saving", "submit"),))
        rows.extend((button(f"Review {draft['candidate_id']}", "view", draft["candidate_id"]),) for draft in drafts)
    spec = InteractionMessageSpec(batch_id, "memory_candidate_approval", route, text,
        tuple(rows), revision=revision, items=tuple(items), inputs=inputs)
    return delivery_for_interaction(route, "interactive_open" if opening else "interactive_update", spec)
