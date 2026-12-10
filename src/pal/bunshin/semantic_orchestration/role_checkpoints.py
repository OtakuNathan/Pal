from __future__ import annotations
from pal.bunshin.semantic_orchestration.callbacks import SkillInjector
from pal.bunshin.semantic_orchestration.role_environment import _workflow_skill_injections
from pal.bunshin.semantic_orchestration.review_results import _ref_from_mapping
from pal.bunshin.semantic_orchestration.workspace_safety import _safe_component
import contextlib
import json
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Mapping
from pal.bunshin.skill_context import normalized_skill_injection
from pal.bunshin.checkpoint import (
    AgentSessionCheckpointError, LogicalCoroutineCheckpointStore,
)
from pal.bunshin.artifacts import ArtifactRef, ContentAddressedArtifactStore
from pal.bunshin.harnesses import PAL_HARNESS_ID
from pal.bunshin.contracts import SubmissionInvariantError
from pal.bunshin.paths import invocation_root
from pal.bunshin.repository import BunshinRepository
from pal.bunshin.role_contracts import role_session_stage_key
from pal.bunshin.role_protocol import RoleSessionAction, RoleSessionState, stable_hash
from pal.foundation import utc_now
from pal.shared import BunshinInvocationPack


@dataclass
class RoleCheckpoints:
    artifacts: ContentAddressedArtifactStore
    inject_skill: SkillInjector | None
    repository: BunshinRepository
    runtime_root: Path

    def durable_assignment_prompt_ref(
        self,
        assignment: Mapping[str, Any],
    ) -> ArtifactRef | None:
        attempt_id = str(assignment.get("active_attempt_id") or "")
        if not attempt_id:
            return None
        attempt = self.repository.role_attempts.read_role_attempt(attempt_id)
        prompt_value = dict((attempt or {}).get("prompt_pack_ref") or {})
        if not prompt_value.get("sha256"):
            return None
        prompt_ref = _ref_from_mapping(prompt_value)
        if self.repository.artifacts.read_artifact_record(prompt_ref.sha256) is None:
            return None
        return prompt_ref

    def retry_assignment_prompt_ref(
        self, assignment: Mapping[str, Any], *, harness_id: str,
    ) -> ArtifactRef | None:
        """Select the pinned prompt only for a retry of the same harness."""
        # A newly claimed shell may be lost before it publishes its prompt.
        # In that window the active attempt is no longer the author of the
        # continuation's retained workspace. Walk back to the last publication.
        for attempt in reversed(self.repository.role_attempts.list_role_attempts(str(assignment["assignment_id"]))):
            if str(attempt.get("harness_id") or PAL_HARNESS_ID) != harness_id:
                return None
            value = dict(attempt.get("prompt_pack_ref") or {})
            if not value.get("sha256"):
                continue
            ref = _ref_from_mapping(value)
            if self.repository.artifacts.read_artifact_record(ref.sha256) is None:
                raise SubmissionInvariantError("durable role retry prompt is unavailable")
            return ref
        return None

    def durable_session_skill_injections(
        self,
        *,
        workflow_id: str,
        session_id: str,
    ) -> list[dict[str, str]] | None:
        for assignment in self.repository.role_assignments.list_role_assignments(
            workflow_id=workflow_id,
        ):
            if str(assignment.get("session_id") or "") != str(session_id):
                continue
            prompt_ref = self.durable_assignment_prompt_ref(assignment)
            if prompt_ref is None:
                continue
            prompt = BunshinInvocationPack.from_dict(
                dict(self.artifacts.read_json(prompt_ref))
            )
            result: list[dict[str, str]] = []
            for item in list(
                dict(prompt.metadata or {}).get("initial_skill_injections") or []
            ):
                if not isinstance(item, Mapping):
                    continue
                normalized = normalized_skill_injection(item)
                if normalized is not None:
                    result.append(normalized)
            return result
        return None

    def role_session_skill_injections(
        self,
        *,
        request: Mapping[str, Any],
        workflow_id: str,
        session_id: str,
    ) -> list[dict[str, str]]:
        prior = self.durable_session_skill_injections(
            workflow_id=workflow_id,
            session_id=session_id,
        )
        if prior is not None:
            return prior
        return _workflow_skill_injections(request, self.inject_skill)

    @staticmethod
    def require_success_receipt(assignment: Mapping[str, Any]) -> None:
        if dict(assignment.get("settlement_action") or {}).get("action_type") == "ROLE_FAILED":
            raise SubmissionInvariantError("recorded ROLE_FAILED receipt requires failure settlement")

    def terminal_from_assignment_receipt(
        self,
        assignment: Mapping[str, Any],
        *,
        primary_artifact_name: str,
        summary: str,
        original_terminal: Mapping[str, Any] | None = None,
    ) -> dict[str, Any]:
        self.require_success_receipt(assignment)
        artifact_ref = dict(assignment.get("submission_artifact_ref") or {})
        if not artifact_ref:
            raise SubmissionInvariantError("role assignment has no submission artifact")
        submitted = self.artifacts.read_json(artifact_ref)
        if stable_hash(submitted) != str(assignment.get("submission_payload_hash") or ""):
            raise SubmissionInvariantError(
                "role assignment submission payload hash does not match its artifact"
            )
        record = self.repository.artifacts.read_artifact_record(str(artifact_ref.get("sha256") or ""))
        if record is None:
            raise SubmissionInvariantError("role assignment submission artifact is unavailable")
        primary = {
            "path": str(record["storage_path"]),
            "relative_path": primary_artifact_name,
            "title": "Durable role submission",
            "role": "primary",
            "mime_type": "application/json",
        }
        original_payload = dict(dict(original_terminal or {}).get("payload") or {})
        legacy_timing = original_payload.pop("v2_timing", {})
        assignment_id = str(assignment.get("assignment_id") or "")
        payload_hash = str(assignment.get("submission_payload_hash") or "")
        if not assignment_id or not payload_hash:
            raise SubmissionInvariantError(
                "role assignment receipt has no durable assignment identity"
            )
        return {
            "event_kind": "terminal",
            "phase": "completed",
            "payload": {
                **original_payload,
                "status": "completed",
                "summary": str(summary or "Worker submission recorded."),
                # The assignment receipt durably owns exactly one primary
                # submission. Role-local supporting projections must be
                # reconstructed from their durable source, never retained as
                # invocation-directory paths in an otherwise replayable
                # terminal.
                "artifacts": [primary],
                "primary_artifact": primary,
                "submission_receipt": artifact_ref,
                "role_assignment_id": assignment_id,
                "role_submission_payload_hash": payload_hash,
                # Only receipt-only reconciliation is a replay. A fresh role
                # process also settles through the durable receipt, but its
                # original terminal carries the billable worker turn.
                "durable_receipt_replay": original_terminal is None,
                "session_turn_index": int(
                    original_payload.get("session_turn_index") or 0
                ),
                "worker_timing": dict(original_payload.get("worker_timing", legacy_timing) or {}),
            },
        }

    def prepare_agent_session_attempt(
        self,
        *,
        session_id: str,
        attempt_id: str,
    ) -> tuple[Path | None, Path]:
        session = self.repository.role_sessions.read_role_session(session_id)
        if session is None:
            raise AgentSessionCheckpointError(
                f"role session disappeared before process start: {session_id}"
            )
        attempt_dir = (
            invocation_root(self.runtime_root)
            / session_id
            / "session-attempts"
            / _safe_component(attempt_id)
        )
        attempt_dir.mkdir(parents=True, exist_ok=True)
        restore_path = attempt_dir / "continuation-input.json"
        checkpoint_path = attempt_dir / "continuation-output.json"
        store = LogicalCoroutineCheckpointStore(self.runtime_root, self.repository.role_sessions.checkpoint_opener)
        checkpoint = store.read(session_id)
        if checkpoint is None:
            if str(session.get("status") or "") != RoleSessionState.UNINITIALIZED.value:
                raise AgentSessionCheckpointError(
                    "role session requires a logical-coroutine checkpoint but it is missing"
                )
            for path in (restore_path, checkpoint_path):
                path.unlink(missing_ok=True)
            return None, checkpoint_path
        restored = checkpoint  # Already admitted by the selected store.
        if str(restored.get("logical_coroutine_id") or "") != session_id:
            raise AgentSessionCheckpointError(
                "role session continuation has the wrong session identity"
            )
        if str(restored.get("workflow_id") or "") != str(session.get("workflow_id") or ""):
            raise AgentSessionCheckpointError(
                "role session continuation has the wrong workflow"
            )
        expected_stage = role_session_stage_key(
            str(session.get("scope_kind") or ""),
            str(session.get("subject_key") or ""),
            str(session.get("role") or ""),
        )
        if str(restored.get("stage_key") or "") != expected_stage:
            raise AgentSessionCheckpointError(
                "role session continuation has the wrong stage"
            )
        self._validate_interaction_cursor(session_id, attempt_id, restored)
        materialized = store.materialize_input(session_id, restore_path, selected=restored)
        if materialized is None:
            raise AgentSessionCheckpointError("logical-coroutine checkpoint disappeared during restoration")
        checkpoint_path.unlink(missing_ok=True)
        # Reconcile a first publication whose file persisted but DB/ACK did
        # not. Never erase or bypass that continuation to fresh-start.
        with self.repository.database.write_connection() as connection:
            self.repository.role_sessions.transition_role_session_locked(
                connection, session_id, RoleSessionAction.INITIALIZE, now=utc_now(),
            )
        return materialized, checkpoint_path

    def _validate_interaction_cursor(self, session_id: str, attempt_id: str, checkpoint: Mapping[str, Any]) -> None:
        """Admit an actionable interaction or a definitively superseded tool cursor."""
        coroutine_state = self.repository.role_sessions.checkpoint_opener.open(self.runtime_root, checkpoint)["coroutine_state"]
        parked = coroutine_state.get("parked_batch")
        if parked is not None and (not isinstance(parked, Mapping) or not parked.get("wait_id")):
            raise AgentSessionCheckpointError("parked checkpoint has an invalid interaction cursor")
        with self.repository.database.read_connection() as connection:
            waits = connection.execute(
                "SELECT w.wait_id,w.state,w.assignment_id,w.resume_attempt_id,a.state AS assignment_state "
                "FROM bunshin_interaction_waits w JOIN bunshin_role_assignments a "
                "ON a.assignment_id=w.assignment_id WHERE a.session_id=?", (session_id,),
            ).fetchall()
            current = connection.execute(
                "SELECT p.assignment_id FROM bunshin_role_attempts p JOIN bunshin_role_assignments a "
                "ON a.assignment_id=p.assignment_id WHERE p.attempt_id=? AND a.session_id=? "
                "AND a.active_attempt_id=p.attempt_id AND a.state IN ('claimed','running') "
                "AND p.status IN ('starting','running')",
                (attempt_id, session_id),
            ).fetchone()
        unfinished = {row["wait_id"] for row in waits if row["state"] in {"open", "answered", "resuming"}}
        if parked is None:
            if unfinished:
                raise AgentSessionCheckpointError("closed checkpoint has an uncommitted interaction outcome")
            return
        wait = next((row for row in waits if row["wait_id"] == parked["wait_id"]), None)
        if wait is None:
            raise AgentSessionCheckpointError("parked checkpoint has no committed actionable interaction")
        if wait["state"] == "resuming" or (wait["state"] == "cancelled" and wait["resume_attempt_id"]):
            raise AgentSessionCheckpointError("interrupted interaction requires checkpoint reconciliation before resuming")
        if current is None:
            raise AgentSessionCheckpointError("parked checkpoint has no committed actionable interaction")
        if unfinished - {wait["wait_id"]}:
            raise AgentSessionCheckpointError("parked checkpoint has another uncommitted interaction outcome")
        response_key = str(coroutine_state.get("active_response_key") or "")
        if response_key and response_key != wait["assignment_id"]:
            raise AgentSessionCheckpointError("parked checkpoint has the wrong interaction assignment")
        if wait["state"] in {"open", "answered"} and current["assignment_id"] == wait["assignment_id"]:
            return
        if (wait["state"] == "cancelled" and wait["assignment_state"] in {"cancelled", "settled"}
                and current["assignment_id"] != wait["assignment_id"]):
            # The worker normalizes the obsolete tool turn when its current
            # response key differs from this superseded assignment.
            return
        raise AgentSessionCheckpointError("parked checkpoint has no committed actionable interaction")

    def publish_agent_session_checkpoint(
        self,
        invocation_id: str,
        fencing_token: int,
        checkpoint_path: Path,
    ) -> dict[str, Any] | None:
        if not checkpoint_path.is_file():
            return None
        try:
            raw = checkpoint_path.read_text(encoding="utf-8")
        except OSError as exc:
            raise RuntimeError("worker checkpoint output is unreadable") from exc
        try:
            payload = self.repository.role_sessions.checkpoint_opener.decode(raw)
        except json.JSONDecodeError as exc:
            raise RuntimeError("worker checkpoint output is unreadable") from exc
        except AgentSessionCheckpointError as exc:
            raise RuntimeError("worker checkpoint output has an invalid envelope") from exc
        if str(payload.get("logical_coroutine_id") or "") != invocation_id:
            raise RuntimeError("worker checkpoint output has the wrong session identity")
        if int(payload.get("producer_fencing_token") or 0) != int(fencing_token):
            raise RuntimeError("worker checkpoint output has a stale fencing token")
        session = self.repository.role_sessions.read_role_session(invocation_id)
        if session is None:
            raise RuntimeError("worker checkpoint output has no durable session")
        if str(payload.get("workflow_id") or "") != str(session.get("workflow_id") or ""):
            raise RuntimeError("worker checkpoint output has the wrong workflow")
        expected_stage = role_session_stage_key(
            str(session.get("scope_kind") or ""),
            str(session.get("subject_key") or ""),
            str(session.get("role") or ""),
        )
        if str(payload.get("stage_key") or "") != expected_stage:
            raise RuntimeError("worker checkpoint output has the wrong stage")
        with self.repository.database.write_connection() as connection:
            self.repository.role_sessions.publish_role_session_checkpoint_locked(
                connection,
                session_id=invocation_id,
                fencing_token=fencing_token,
                checkpoint=payload,
            )
        with contextlib.suppress(FileNotFoundError):
            checkpoint_path.unlink()
        return payload
