"""Durable, host-owned review of memory proposals from any producer."""
from __future__ import annotations

import json
from contextlib import nullcontext
from dataclasses import asdict

from pal.control.contracts import ControlRoute
from pal.foundation import utc_now
from pal.memory.contracts import L3BatchCommitRequest
from pal.memory.mutations import content_hash
from pal.memory.proposals import MemoryProposalBatch
from pal.memory.review_store import ReviewRecord
from pal.memory.review_presentation import _batch_failure_notice, editable_fields
from pal.memory.review_state import ReviewState, ReviewStatePolicy


class MemoryReviewService:
    def __init__(self, memory, storage=None):
        self.memory = memory
        self.normalizer = memory.memory_candidate_normalizer
        self.state_policy: ReviewStatePolicy = memory.review_state_policy
        self.storage = storage
        self.store = memory.review_store_factory(storage)

    def close(self) -> None:
        self.store.close()

    def _read(self, db, batch_id):
        row = db.read(batch_id)
        if row is None:
            raise ValueError("Memory review batch not found.")
        return json.loads(row.state_json)

    def _save(self, db, state):
        db.save(state["batch_id"], json.dumps(state, ensure_ascii=False), utc_now())

    def stage(self, proposal: MemoryProposalBatch, route: ControlRoute, *, legacy=False):
        if route is None:
            raise ValueError("Memory proposal has no delivery route.")
        source = dict(proposal.source)
        digest = content_hash({"candidates": proposal.candidates, "source": source})
        batch_id = "mr_" + content_hash(proposal.batch_id)[:20]
        with self.store.operation() as operation, operation.transaction() as db:
            row = db.read(batch_id)
            if row is not None:
                state = json.loads(row.state_json)
                self._check_owner(state, route)
                if row.source_hash != digest:
                    raise ValueError("Proposal content changed under the same ID; use a new proposal version.")
                return state
            state = self.state_policy.create(batch_id, self.memory.l3_selector.active_provider_id,
                                             source, route, list(proposal.candidates), self.normalizer, legacy=legacy)
            db.insert(ReviewRecord(batch_id, digest, json.dumps(state, ensure_ascii=False), utc_now()))
            return state

    def stage_payload(self, payload, route, *, legacy=False):
        source = {key: payload[key] for key in ("source_kind", "source_ref", "source_label", "task_id",
            "workflow_id", "invocation_id", "memory_generation_id", "memory_refs", "source_dependencies", "normalization_diagnostics") if key in payload}
        stable_id = str(payload.get("candidate_batch_id") or payload.get("source_ref") or content_hash(payload))
        return self.stage(MemoryProposalBatch(stable_id, tuple(payload.get("memory_candidates") or ()), source), route, legacy=legacy)

    def _check_owner(self, state: ReviewState, route: ControlRoute | None) -> None:
        self.state_policy.check_owner(state, route)

    def get(self, batch_id, route, *, resume=False):
        with self.store.operation() as operation, operation.transaction() as db:
            if not batch_id:
                states = [json.loads(row.state_json) for row in db.list()]
                state = self.state_policy.select_pending(states, route)
            else:
                state = self._read(db, batch_id)
            self._check_owner(state, route)
            state = self._reconcile(state)
            if resume:
                state = self.state_policy.resume(state, route)
            self._save(db, state)
            return state

    def _requests(self, state):
        return self.state_policy.requests(state)

    def _reconcile(self, state):
        if not self.state_policy.should_reconcile(state):
            return state
        provider = self.memory._resolve_l3_provider()
        repo = getattr(provider, "repository", None)
        if repo is None or not self.state_policy.matches_provider(state, getattr(provider, "provider_id", None)):
            return state
        receipt = repo.database.execute_sql("SELECT request_hash,results_json FROM memory_batch_receipts WHERE batch_id=?", (state["batch_id"],)).fetchone()
        if receipt is not None:
            digest = content_hash([asdict(item) for item in self._requests(state)])
            return self.state_policy.reconcile(state, digest, receipt[0], receipt[1])
        return state

    def apply(self, batch_id, args, route):
        with self.store.operation() as operation, operation.transaction() as db:
            state = self._read(db, batch_id)
            self._check_owner(state, route)
            state = self._reconcile(state)
            action = self.state_policy.apply(state, args)
            state = action.state
            if action.submit:
                # Canonical request bytes are the original provider-facing
                # digest contract, shared with independent legacy receipts.
                requests = self._requests(state)
                digest = content_hash([asdict(item) for item in requests]) if requests else ""
                state = self.state_policy.submit(state, args, len(requests), digest)
            self._save(db, state)
            return state

    def commit(self, batch_id, *, validate_source=None):
        with self.store.operation() as operation:
            with operation.transaction() as db:
                state = self._read(db, batch_id)
                state = self._reconcile(state)
                if state["status"] == "completed":
                    self._save(db, state)
                    return {"status": "ok", **state["result"]}
                requests = self._requests(state)
                digest = content_hash([asdict(item) for item in requests])
                self.state_policy.check_submission(state, digest)
            provider = self.memory._resolve_l3_provider()
            commit = getattr(provider, "commit_batch", None)
            if not callable(commit) or not self.state_policy.matches_provider(state, getattr(provider, "provider_id", None)):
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
            provider_result = asdict(result)
            with operation.transaction() as db:
                if result.status == "ok":
                    state = self.state_policy.finish(state, [item.document_id for item in result.results], provider_result)
                else:
                    state = self.state_policy.fail(state, _batch_failure_notice(provider_result), provider_result)
                self._save(db, state)
            return {"status": result.status, **state["result"], "provider_result": provider_result}

    @staticmethod
    def fields(draft):
        return editable_fields(draft)

    def delivery(self, state, route, *, view="overview", candidate_id="", field="", banner="", opening=False):
        return self.state_policy.delivery(state, route, view=view, candidate_id=candidate_id,
                                          field=field, banner=banner, opening=opening)
