"""Durable, host-owned review of memory proposals from any producer."""
from __future__ import annotations

import json
import sqlite3
import threading
from contextlib import contextmanager, nullcontext
from dataclasses import asdict

from pal.control.contracts import (ControlRoute, InteractionButtonSpec, InteractionInputSpec,
    InteractionItemSpec, InteractionMessageSpec)
from pal.control.interactions import delivery_for_interaction, delivery_for_reply
from pal.foundation import utc_now
from pal.foundation.diagnostics import diagnostic_reason
from pal.memory.contracts import L3BatchCommitRequest, L3CommitRequest
from pal.memory.mutations import content_hash
from pal.memory.proposals import MAX_MEMORY_CANDIDATES, MemoryProposalBatch, STAR_FIELDS

SCHEMA = """CREATE TABLE IF NOT EXISTS memory_reviews (
 batch_id TEXT PRIMARY KEY, source_hash TEXT NOT NULL, state_json TEXT NOT NULL,
 updated_at TEXT NOT NULL
)"""
FIELD_LABELS = {"title": "Title", "summary": "Body", "search_text": "Search text", "topics": "Topics",
    "situation": "Situation", "task": "Task", "action": "Action", "result": "Result"}


def _batch_failure_notice(result: dict) -> str:
    reasons = []
    for receipt in (result, *result.get("results", ())):
        metadata = receipt.get("metadata") or {}
        reason = metadata.get("error") or metadata.get("backend_error") or metadata.get("reason")
        if reason:
            reasons.append(diagnostic_reason(reason))
    cause = diagnostic_reason("; ".join(dict.fromkeys(reasons)))
    return (f"Batch returned {result.get('status', 'error')}. " + (cause + "\n" if cause else "")
            + "Review decisions are saved. Inspect the provider result before retrying.")


class MemoryReviewService:
    def __init__(self, memory, storage=None):
        self.memory = memory
        self.normalizer = memory.memory_candidate_normalizer
        self.storage = storage
        self.lock = threading.RLock()
        self._ephemeral = sqlite3.connect(":memory:", check_same_thread=False) if storage is None else None
        with self.connection() as db:
            db.execute(SCHEMA)

    @contextmanager
    def connection(self):
        if self.storage is not None:
            with self.storage.connection(write=True) as db:
                yield db
        else:
            with self._ephemeral as db:
                yield db

    def _read(self, db, batch_id):
        row = db.execute("SELECT state_json FROM memory_reviews WHERE batch_id=?", (batch_id,)).fetchone()
        if row is None:
            raise ValueError("Memory review batch not found.")
        return json.loads(row[0])

    def _save(self, db, state):
        db.execute("UPDATE memory_reviews SET state_json=?,updated_at=? WHERE batch_id=?",
            (json.dumps(state, ensure_ascii=False), utc_now(), state["batch_id"]))

    def stage(self, proposal: MemoryProposalBatch, route: ControlRoute, *, legacy=False):
        if route is None:
            raise ValueError("Memory proposal has no delivery route.")
        source = dict(proposal.source)
        digest = content_hash({"candidates": proposal.candidates, "source": source})
        batch_id = "mr_" + content_hash(proposal.batch_id)[:20]
        with self.lock, self.connection() as db:
            row = db.execute("SELECT source_hash,state_json FROM memory_reviews WHERE batch_id=?", (batch_id,)).fetchone()
            if row:
                state = json.loads(row[1])
                self._check_owner(state, route)
                if row[0] != digest:
                    raise ValueError("Proposal content changed under the same ID; use a new proposal version.")
                return state
            candidates, diagnostics = self.normalizer(list(proposal.candidates), limit=None if legacy else MAX_MEMORY_CANDIDATES)
            diagnostics.extend(source.get("normalization_diagnostics") or [])
            drafts = []
            for index, item in enumerate(candidates):
                item["search_text"] = item.get("search_text") or item["source_excerpt"]
                item.setdefault("topics", [])
                drafts.append({"candidate_id": f"c{index + 1}", "content": item, "decision": "pending", "edited": False})
            state = {"batch_id": batch_id, "revision": 1, "status": "reviewing" if drafts else "completed",
                "source": source, "route": asdict(route), "drafts": drafts, "diagnostics": diagnostics,
                "provider_id": self.memory.l3_selector.active_provider_id, "authorization": "", "result": {}, "error": ""}
            db.execute("INSERT INTO memory_reviews VALUES (?,?,?,?)", (batch_id, digest, json.dumps(state, ensure_ascii=False), utc_now()))
            return state

    def stage_payload(self, payload, route, *, legacy=False):
        source = {key: payload[key] for key in ("source_kind", "source_ref", "source_label", "task_id",
            "workflow_id", "invocation_id", "memory_generation_id", "memory_refs", "source_dependencies", "normalization_diagnostics") if key in payload}
        stable_id = str(payload.get("candidate_batch_id") or payload.get("source_ref") or content_hash(payload))
        return self.stage(MemoryProposalBatch(stable_id, tuple(payload.get("memory_candidates") or ()), source), route, legacy=legacy)

    @staticmethod
    def _check_owner(state, route):
        owner = state["route"]
        if route is None or route.endpoint_id != owner["endpoint_id"]:
            raise ValueError("This review belongs to a different endpoint.")
        old = owner.get("reply_target") or {}
        for key in ("chat_id", "thread_id", "user_id"):
            if key == "user_id" and not old.get(key):
                continue  # Legacy routes rely on the endpoint binding.
            if str(old.get(key) or "") != str(route.reply_target.get(key) or ""):
                raise ValueError("This review belongs to a different user or conversation.")

    def get(self, batch_id, route, *, resume=False):
        with self.lock, self.connection() as db:
            if not batch_id:
                rows = db.execute("SELECT state_json FROM memory_reviews ORDER BY updated_at DESC").fetchall()
                states = [json.loads(row[0]) for row in rows]
                state = None
                for item in states:
                    if item["status"] == "completed":
                        continue
                    try:
                        self._check_owner(item, route)
                    except ValueError:
                        continue
                    state = item
                    break
                if state is None:
                    raise ValueError("No pending memory proposals.")
            else:
                state = self._read(db, batch_id)
            self._check_owner(state, route)
            self._reconcile(state)
            if resume:
                state["route"] = asdict(route)
                state["revision"] += 1
            self._save(db, state)
            return state

    def _requests(self, state):
        source = state["source"]
        task_id = str(source.get("task_id") or "") or None
        if source.get("source_kind") == "bunshin" and not task_id:
            raise ValueError("Bunshin proposal has no authoritative Task binding.")
        requests = []
        for draft in state["drafts"]:
            if draft["decision"] != "accepted":
                continue
            item = draft["content"]
            star = item.get("star") or {}
            bound_task = task_id or item.get("task_id") or None
            requests.append(L3CommitRequest(kind=item["kind"], title=item["title"], summary=item["summary"],
                search_text=item["search_text"], topics=list(item["topics"]), scope="task" if bound_task else "system",
                task_id=bound_task, canonical_key=item.get("canonical_key"),
                mutation_id=f"{state['batch_id']}:{draft['candidate_id']}",
                payload={"memory_candidate_source": "approval", "source": source,
                    "source_excerpt": item["source_excerpt"], "user_edited": draft["edited"], **star},
                **{f"{key}_text": star.get(key, "") for key in STAR_FIELDS}))
        return tuple(requests)

    def _reconcile(self, state):
        if state["status"] == "completed" or not state.get("authorization"):
            return
        provider = self.memory._resolve_l3_provider()
        repo = getattr(provider, "repository", None)
        if repo is None or getattr(provider, "provider_id", None) != state["provider_id"]:
            return
        receipt = repo.database.execute_sql("SELECT request_hash,results_json FROM memory_batch_receipts WHERE batch_id=?", (state["batch_id"],)).fetchone()
        if receipt is not None:
            if receipt[0] != content_hash([asdict(item) for item in self._requests(state)]):
                raise ValueError("The batch commit receipt does not match the draft.")
            self._finish(state, json.loads(receipt[1]))

    @staticmethod
    def _finish(state, refs):
        state["result"] = {"references": refs, "accepted": sum(item["decision"] == "accepted" for item in state["drafts"]),
            "skipped": sum(item["decision"] == "skipped" for item in state["drafts"])}
        state["status"] = "completed"
        state["drafts"] = []
        state["authorization"] = ""
        state["error"] = ""
        state["revision"] += 1

    def apply(self, batch_id, args, route):
        with self.lock, self.connection() as db:
            state = self._read(db, batch_id)
            self._check_owner(state, route)
            self._reconcile(state)
            if state["status"] == "completed":
                self._save(db, state)
                return state
            if str(args.get("revision")) != str(state["revision"]):
                raise ValueError("This review has changed; reopen the current batch.")
            operation = args.get("decision")
            if operation in {"submit", "retry"}:
                if any(item["decision"] == "pending" for item in state["drafts"]):
                    raise ValueError("Mark every candidate before submitting the batch.")
                requests = self._requests(state)
                if not requests:
                    self._finish(state, [])
                else:
                    state["authorization"] = content_hash([asdict(item) for item in requests])
                    state["status"] = "authorized"
            elif operation in {"accept", "skip", "save"}:
                draft = next((item for item in state["drafts"] if item["candidate_id"] == args.get("candidate_id")), None)
                if draft is None:
                    raise ValueError("Candidate not found.")
                if operation == "save":
                    key = str(args.get("field") or "")
                    if key not in self.fields(draft):
                        raise ValueError("This field cannot be edited.")
                    values = args.get("input_values")
                    value = values.get("value") if isinstance(values, dict) else None
                    if not isinstance(value, str) or (key != "topics" and not value.strip()):
                        raise ValueError("Enter the complete field value.")
                    if key in STAR_FIELDS:
                        draft["content"]["star"][key] = value
                    elif key == "topics":
                        draft["content"][key] = list(dict.fromkeys(line.strip() for line in value.splitlines() if line.strip()))
                    else:
                        draft["content"][key] = value
                    draft["edited"] = True
                    draft["decision"] = "pending"
                else:
                    draft["decision"] = "accepted" if operation == "accept" else "skipped"
                state["authorization"] = ""
                state["status"] = "reviewing"
            elif operation not in {"view", "edit", "field", "overview"}:
                raise ValueError("Unknown review action.")
            state["revision"] += 1
            self._save(db, state)
            return state

    def commit(self, batch_id, *, validate_source=None):
        with self.lock:
            with self.connection() as db:
                state = self._read(db, batch_id)
                self._reconcile(state)
                if state["status"] == "completed":
                    self._save(db, state)
                    return {"status": "ok", **state["result"]}
                requests = self._requests(state)
                digest = content_hash([asdict(item) for item in requests])
                if state["status"] != "authorized" or state["authorization"] != digest:
                    raise ValueError("This batch has not received final submission authorization.")
            provider = self.memory._resolve_l3_provider()
            commit = getattr(provider, "commit_batch", None)
            if not callable(commit) or getattr(provider, "provider_id", None) != state["provider_id"]:
                raise ValueError("The original memory provider is unavailable or does not support atomic batch commits.")
            repository = getattr(provider, "repository", None)
            if "source_dependencies" in state["source"]:
                if not callable(validate_source) or not validate_source(state["source"]):
                    raise ValueError("The proposal source is invalid or cannot currently be verified; nothing was submitted.")
            # Share the mutation boundary with explicit forgetting. A deletion
            # cannot slip between the tombstone check and the batch commit.
            with getattr(repository, "write_lock", nullcontext()):
                catalog = getattr(repository, "catalog", None)
                if catalog and any(catalog.is_deleted(ref) for ref in state["source"].get("memory_refs", [])):
                    raise ValueError("The proposal references forgotten content; review its source again.")
                result = commit(L3BatchCommitRequest(batch_id, requests))
            with self.connection() as db:
                if result.status == "ok":
                    self._finish(state, [item.document_id for item in result.results])
                else:
                    state["status"] = "failed"
                    state["error"] = _batch_failure_notice(asdict(result))
                    state["revision"] += 1
                state["result"]["provider_result"] = asdict(result)
                self._save(db, state)
            return {"status": result.status, **state["result"]}

    @staticmethod
    def fields(draft):
        return ["title", "summary", "search_text", "topics", *(STAR_FIELDS if draft["content"]["kind"] == "case" else ())]

    def delivery(self, state, route, *, view="overview", candidate_id="", field="", banner="", opening=False):
        batch_id = state["batch_id"]
        revision = str(state["revision"])

        def button(label, operation, candidate="", key=""):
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
        error = state["error"]
        provider_result = state.get("result", {}).get("provider_result")
        if error and isinstance(provider_result, dict):
            # Reopened cards may contain an older full diagnostic dump.
            error = _batch_failure_notice(provider_result)
        text += ("\n" + (banner or diagnostic_reason(error))) if banner or error else ""
        selected = next((item for item in drafts if item["candidate_id"] == candidate_id), None)
        if view not in {"view", "edit", "field"} or selected is None:
            selected = next((item for item in drafts if item["decision"] == "pending"), None)
        if selected:
            text += f"\nCandidate {drafts.index(selected) + 1} of {len(drafts)}"
        inputs = ()
        items = []
        rows = []
        if view in {"edit", "field"} and selected:
            content = selected["content"]
            if view == "field" and field in self.fields(selected):
                value = content.get("star", {}).get(field, "") if field in STAR_FIELDS else content.get(field, "")
                if field == "topics":
                    value = "\n".join(value)
                inputs = (InteractionInputSpec("value", FIELD_LABELS[field], value,
                    button("Save changes", "save", candidate_id, field)),)
            else:
                rows.extend((button(FIELD_LABELS[key], "field", candidate_id, key),) for key in self.fields(selected))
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
