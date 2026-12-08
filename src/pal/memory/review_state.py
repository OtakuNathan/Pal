"""Detached memory-review domain state contract and portable oracle."""
from __future__ import annotations

import json
from dataclasses import asdict, dataclass
from typing import Any, Protocol

from pal.control.contracts import ControlDelivery, ControlRoute
from pal.memory.contracts import L3CommitRequest
from pal.memory.mutations import content_hash
from pal.memory.proposals import MAX_MEMORY_CANDIDATES, MemoryCandidateNormalizer, STAR_FIELDS
from pal.memory.review_presentation import editable_fields, portable_delivery


ReviewState = dict[str, Any]


@dataclass(frozen=True, slots=True)
class ReviewAction:
    state: ReviewState
    submit: bool = False


@dataclass(frozen=True, slots=True)
class ReviewRequestBatch:
    requests: tuple[L3CommitRequest, ...]
    digest: str
    requires_source_validation: bool
    source_refs: tuple[str, ...]


class ReviewStatePolicy(Protocol):
    def create(self, batch_id: str, provider_id: str, source: dict[str, Any], route: ControlRoute,
               candidates: list[dict[str, Any]], normalizer: MemoryCandidateNormalizer, *, legacy: bool) -> ReviewState: ...
    def check_owner(self, state: ReviewState, route: ControlRoute | None) -> None: ...
    def select_pending(self, states: list[ReviewState], route: ControlRoute | None) -> ReviewState: ...
    def requests(self, state: ReviewState) -> tuple[L3CommitRequest, ...]: ...
    def request_batch(self, state: ReviewState) -> ReviewRequestBatch: ...
    def resume(self, state: ReviewState, route: ControlRoute) -> ReviewState: ...
    def apply(self, state: ReviewState, args: dict[str, Any]) -> ReviewAction: ...
    def submit(self, state: ReviewState, args: dict[str, Any], requests: int, digest: str) -> ReviewState: ...
    def check_submission(self, state: ReviewState, digest: str) -> None: ...
    def should_reconcile(self, state: ReviewState) -> bool: ...
    def matches_provider(self, state: ReviewState, provider_id: str | None) -> bool: ...
    def reconcile(self, state: ReviewState, digest: str, receipt_digest: str, refs_json: str) -> ReviewState: ...
    def delivery(self, state: ReviewState, route: ControlRoute | None, *, view: str = "overview",
                 candidate_id: str = "", field: str = "", banner: str = "", opening: bool = False) -> ControlDelivery: ...
    def finish(self, state: ReviewState, refs: list[str], provider_result: dict[str, Any] | None = None) -> ReviewState: ...
    def fail(self, state: ReviewState, error: str, provider_result: dict[str, Any]) -> ReviewState: ...


class PortableReviewStatePolicy:
    def create(self, batch_id: str, provider_id: str, source: dict[str, Any], route: ControlRoute,
               candidates: list[dict[str, Any]], normalizer: MemoryCandidateNormalizer, *, legacy: bool) -> ReviewState:
        candidates, diagnostics = normalizer(candidates, limit=None if legacy else MAX_MEMORY_CANDIDATES)
        diagnostics.extend(source.get("normalization_diagnostics") or [])
        drafts = []
        for index, item in enumerate(candidates):
            item["search_text"] = item.get("search_text") or item["source_excerpt"]
            item.setdefault("topics", [])
            drafts.append({"candidate_id": f"c{index + 1}", "content": item, "decision": "pending", "edited": False})
        return {"batch_id": batch_id, "revision": 1, "status": "reviewing" if drafts else "completed",
                "source": source, "route": asdict(route), "drafts": drafts, "diagnostics": diagnostics,
                "provider_id": provider_id, "authorization": "", "result": {}, "error": ""}

    def check_owner(self, state: ReviewState, route: ControlRoute | None) -> None:
        owner = state["route"]
        if route is None or route.endpoint_id != owner["endpoint_id"]:
            raise ValueError("This review belongs to a different endpoint.")
        old = owner.get("reply_target") or {}
        for key in ("chat_id", "thread_id", "user_id"):
            if key == "user_id" and not old.get(key):
                continue
            if str(old.get(key) or "") != str(route.reply_target.get(key) or ""):
                raise ValueError("This review belongs to a different user or conversation.")

    def select_pending(self, states: list[ReviewState], route: ControlRoute | None) -> ReviewState:
        for item in states:
            if item["status"] == "completed":
                continue
            try:
                self.check_owner(item, route)
            except ValueError:
                continue
            return item
        raise ValueError("No pending memory proposals.")

    def requests(self, state: ReviewState) -> tuple[L3CommitRequest, ...]:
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

    def request_batch(self, state: ReviewState) -> ReviewRequestBatch:
        requests = self.requests(state)
        source = state["source"]
        refs = source.get("memory_refs", [])
        if not isinstance(refs, list) or not all(isinstance(ref, str) for ref in refs):
            raise RuntimeError("invalid durable memory review state")
        return ReviewRequestBatch(requests, content_hash([asdict(row) for row in requests]),
                                  "source_dependencies" in source, tuple(refs))

    def resume(self, state: ReviewState, route: ControlRoute) -> ReviewState:
        state["route"] = asdict(route)
        state["revision"] += 1
        return state

    def apply(self, state: ReviewState, args: dict[str, Any]) -> ReviewAction:
        if state["status"] == "completed":
            return ReviewAction(state)
        if str(args.get("revision")) != str(state["revision"]):
            raise ValueError("This review has changed; reopen the current batch.")
        operation = args.get("decision")
        if operation in {"submit", "retry"}:
            if any(item["decision"] == "pending" for item in state["drafts"]):
                raise ValueError("Mark every candidate before submitting the batch.")
            return ReviewAction(state, True)
        if operation in {"accept", "skip", "save"}:
            draft = next((item for item in state["drafts"] if item["candidate_id"] == args.get("candidate_id")), None)
            if draft is None:
                raise ValueError("Candidate not found.")
            if operation == "save":
                key = str(args.get("field") or "")
                if key not in editable_fields(draft):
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
        return ReviewAction(state)

    def submit(self, state: ReviewState, args: dict[str, Any], requests: int, digest: str) -> ReviewState:
        if not requests:
            state = self.finish(state, [])
        else:
            state["authorization"] = digest
            state["status"] = "authorized"
        state["revision"] += 1
        return state

    def check_submission(self, state: ReviewState, digest: str) -> None:
        if state["status"] != "authorized" or state["authorization"] != digest:
            raise ValueError("This batch has not received final submission authorization.")

    def should_reconcile(self, state: ReviewState) -> bool:
        return state["status"] != "completed" and bool(state.get("authorization"))

    def matches_provider(self, state: ReviewState, provider_id: str | None) -> bool:
        return bool(provider_id == state["provider_id"])

    def reconcile(self, state: ReviewState, digest: str, receipt_digest: str, refs_json: str) -> ReviewState:
        if receipt_digest != digest:
            raise ValueError("The batch commit receipt does not match the draft.")
        return self.finish(state, json.loads(refs_json))

    def delivery(self, state: ReviewState, route: ControlRoute | None, *, view: str = "overview",
                 candidate_id: str = "", field: str = "", banner: str = "", opening: bool = False) -> ControlDelivery:
        return portable_delivery(state, route, view=view, candidate_id=candidate_id, field=field, banner=banner, opening=opening)

    def finish(self, state: ReviewState, refs: list[str], provider_result: dict[str, Any] | None = None) -> ReviewState:
        state["result"] = {"references": refs, "accepted": sum(item["decision"] == "accepted" for item in state["drafts"]),
                           "skipped": sum(item["decision"] == "skipped" for item in state["drafts"])}
        state["status"] = "completed"
        state["drafts"] = []
        state["authorization"] = ""
        state["error"] = ""
        state["revision"] += 1
        if provider_result is not None:
            state["result"]["provider_result"] = provider_result
        return state

    def fail(self, state: ReviewState, error: str, provider_result: dict[str, Any]) -> ReviewState:
        state["status"] = "failed"
        state["error"] = error
        state["revision"] += 1
        state["result"]["provider_result"] = provider_result
        return state
