from __future__ import annotations

import asyncio
from contextlib import asynccontextmanager
import json
from types import SimpleNamespace
from unittest.mock import AsyncMock, MagicMock

import pytest

from pal.bunshin.failure_diagnostics import append_failure_diagnostic, exception_diagnostic
from pal.bunshin.contracts import AggregateType, PermanentEffectError
from pal.bunshin.orchestration import BunshinOutboxProcessor
from pal.bunshin.semantic_orchestration.attempt_process_result import ProcessResult
from pal.bunshin.semantic_orchestration.attempt_worker_execution import WorkerExecution


def _failure(depth=0):
    secret_local = "SECRET_LOCAL_MUST_NOT_APPEAR"
    if depth:
        return _failure(depth - 1)
    raise RuntimeError("SECRET_MESSAGE_MUST_NOT_BE_AMPLIFIED")


def _diagnostic(depth=0):
    try:
        _failure(depth)
    except RuntimeError as exc:
        return exception_diagnostic(exc)


def test_metadata_contains_no_values_source_or_absolute_paths():
    diagnostic = _diagnostic(20)
    encoded = json.dumps(diagnostic)
    assert diagnostic["error_type"] == "RuntimeError"
    assert len(diagnostic["frames"]) == 12
    assert "SECRET" not in encoded
    assert "raise" not in encoded
    assert all(set(frame) == {"file", "function", "line"} for frame in diagnostic["frames"])
    assert all(frame["file"] == "test_bunshin_failure_diagnostics.py" for frame in diagnostic["frames"])
    assert all(frame["function"] == "_failure" for frame in diagnostic["frames"])


def test_wire_metadata_is_bounded_and_missing_field_is_compatible():
    assert append_failure_diagnostic("old error", None) == "old error"
    assert append_failure_diagnostic("old error", {"frames": []}) == "old error"
    summary = append_failure_diagnostic("old error", {
        "error_type": "RuntimeError", "secret": "SECRET",
        "frames": [{"file": "/SECRET/fixture.py", "function": "f" * 200,
                    "line": 4, "locals": {"token": "SECRET"}}] * 50,
    })
    assert summary.startswith("old error\nworker_diagnostic=")
    assert "SECRET" not in summary
    parsed = json.loads(summary.split("worker_diagnostic=", 1)[1])
    assert len(parsed["frames"]) == 12
    assert all(len(f["function"]) == 96 for f in parsed["frames"])
    assert append_failure_diagnostic("old error", {"error_type": [], "frames": {}}) == "old error"








def test_background_role_failure_artifact_retains_diagnostics():
    from pal.bunshin.semantic_orchestration.assignment_failures import AssignmentFailures
    artifacts = MagicMock()
    repository = MagicMock()
    assignment = {"assignment_id": "a", "role": "coder", "state": "settled",
                  "submission_payload_hash": "hash",
                  "settlement_action": {"action_type": "SETTLE_ROLE_SUBMISSION"}}
    repository.role_assignments.read_role_assignment.return_value = assignment
    repository.role_attempts.list_role_attempts.return_value = []
    repository.transitions.legal_actions.return_value = []
    reads = MagicMock()
    reads.effect_snapshot.return_value = SimpleNamespace(state="TRIAGE_REQUIRED", aggregate_type=AggregateType.WORKFLOW)
    failures = AssignmentFailures(reads, MagicMock(), artifacts, repository)
    failures.require_cycle_triage = MagicMock()
    error = RuntimeError(append_failure_diagnostic("original error", _diagnostic()))
    failures.settle_background_role_failure({}, assignment, error, exhausted=True)
    stored = artifacts.put_json.call_args
    assert stored.kwargs["artifact_type"] == "RoleAssignmentFailureArtifact"
    assert "worker_diagnostic=" in stored.args[0]["error"]
    assert "_failure" in stored.args[0]["error"]
    assert "SECRET" not in json.dumps(stored.args[0])


def test_malformed_wire_frames_are_ignored_and_labels_are_safe():
    frames = [None, "bad", {"file": "x.py", "line": True},
              {"file": "x.py", "line": 1.5}, {"file": "x.py", "line": 10**9},
              {"file": "x.py", "line": -1}, {"file": [], "line": 2},
              {"file": "C:\\private\\file\nname.py", "function": "call\nname", "line": 2},
              {"file": "x.py", "function": {"secret": "SECRET"}, "line": 3}]
    summary = append_failure_diagnostic("old", {"error_type": "Some\nError", "frames": frames})
    parsed = json.loads(summary.split("worker_diagnostic=", 1)[1])
    assert parsed == {"error_type": "Some_Error", "frames": [
        {"file": "file_name.py", "function": "call_name", "line": 2},
        {"file": "x.py", "function": "", "line": 3},
    ]}
    assert "SECRET" not in summary


def test_checkpoint_classification_is_unchanged_with_metadata():
    from pal.bunshin.semantic_orchestration.worker_results import _worker_terminal_failure
    kind, details, directive = _worker_terminal_failure([{
        "event_kind": "terminal", "payload": {
            "status": "failed", "error_kind": "invalid_agent_session_checkpoint",
            "error_type": "AgentSessionCheckpointError", "retry_directive": "do_not_retry",
            "error": "continuation does not contain L1", "failure_diagnostic": _diagnostic(),
        },
    }])
    assert kind == "invalid_agent_session_checkpoint"
    assert directive == "do_not_retry"
    assert details.startswith("continuation does not contain L1\nworker_diagnostic=")


