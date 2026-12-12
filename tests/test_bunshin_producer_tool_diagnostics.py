"""Content-free producer routing diagnostics, authority, and finite retention."""
from __future__ import annotations
from tests.core_factory import build_core

import asyncio
import json
import sqlite3
from contextlib import asynccontextmanager
from copy import deepcopy
from types import SimpleNamespace
from unittest.mock import AsyncMock, MagicMock, Mock, patch

import pytest
from pydantic import ValidationError

from pal.bunshin.manager import BunshinManager, BunshinRunState
from pal.bunshin.producer_tool_diagnostics import (
    MAX_PRODUCER_TOOL_DIAGNOSTICS, ProducerToolDiagnostic, _PRODUCER_ALIASES,
    is_producer_pack, producer_tool_alias, producer_tool_diagnostic,
)
from pal.execution.tool_facade import rejection
from pal.shared import BunshinInvocationPack, ToolExecutionResult
from pal.shared.tool_protocol import new_tool_call


SECRET = "PRIVATE_ARGS_COMMAND_PATH_OUTPUT_CREDENTIAL_ERROR_REASONING" * 4000
ATTEMPT = "att_" + "a" * 24
FIELDS = {"phase", "round", "tool_call_index", "tool_alias", "route", "stage",
          "ok", "status", "error_code", "error_type", "attempt_id"}
PRODUCER_BINDINGS = [("implementation", "submit_candidate"), ("architect", "submit_contract")]


def call(name="submit_candidate", args=None):
    return new_tool_call(name=name, args=args or {}, call_id="private-call-id")


def pack(role="implementation", **metadata):
    return BunshinInvocationPack(invocation_id="session", bunshin_profile="bunshin.coder", metadata={
        "bunshin": {"role": role}, "prompt_log_enabled": False, **metadata})


def payload(**updates):
    return {**ProducerToolDiagnostic(round=7, tool_call_index=2,
        tool_alias="submit_candidate", stage="started").model_dump(), **updates}


async def heartbeat(operation, **kwargs):
    return await operation


def observation_fixture(execute, write, *, invocation=None, runtime=None):
    observation = ToolObservation(SimpleNamespace(await_with_progress_heartbeat=heartbeat),
        Reporter("session", invocation or pack(), "run", write),
        SimpleNamespace(execute_allowed_tool=execute), ToolSession())
    state = SimpleNamespace(execution_runtime=runtime or SimpleNamespace(),
                            llm_round_count=7, tool_call_count=0)
    continuation = SimpleNamespace(pending_tool_results=[], turn_id="turn")
    return observation, state, continuation


@pytest.mark.parametrize("canonical,alias", _PRODUCER_ALIASES.items())
@pytest.mark.parametrize("wrapper", [None, "call_tool", "op_tool_call", "man_tool", "op_tool_read"])
def test_exact_allowlisted_aliases_and_routes(canonical, alias, wrapper):
    for name in (canonical, alias):
        tool = call(wrapper, {"name": name, "args": {"private": SECRET}}) if wrapper else call(name)
        assert producer_tool_alias(tool) == alias
        item = producer_tool_diagnostic(tool, round_index=7, tool_call_index=2, stage="started")
        assert item["tool_alias"] == alias
        assert item["route"] == ("man_tool" if wrapper in {"man_tool", "op_tool_read"}
                                 else "call_tool" if wrapper else "direct")
        assert set(item) == FIELDS
        assert "PRIVATE" not in json.dumps(item)


@pytest.mark.parametrize("name,args", [
    ("submit_candidate_private", {}), (SECRET, {}), ("run_shell", {}),
    ("submit_verification_pass", {}), ("search_tools", {"query": "submit_candidate"}),
    ("call_tool", {"name": SECRET}), ("man_tool", {"name": ["submit_candidate"]}),
    ("call_tool", {"args": {"name": "submit_candidate"}}),
])
def test_other_tools_and_discovery_search_are_not_recorded(name, args):
    assert producer_tool_diagnostic(call(name, args), round_index=1,
        tool_call_index=0, stage="started") is None


@pytest.mark.parametrize("updates", [
    *({field: SECRET} for field in ("args", "command", "path", "output", "error",
       "message", "traceback", "reasoning", "provenance", "tool_alias", "status",
       "error_code", "error_type", "attempt_id", "stage", "route", "phase")),
    {"error_type": "UnknownError"}, {"error_type": 1}, {"error_type": ["ValueError"]},
    {"error_type": "ValueError"},
    {"round": True}, {"round": "7"}, {"round": -1}, {"round": 10**100},
    {"tool_call_index": 10**100}, {"tool_call_index": 1.5}, {"ok": "false"},
])
def test_wire_schema_rejects_unbounded_untyped_and_content_fields(updates):
    with pytest.raises(ValidationError):
        ProducerToolDiagnostic.model_validate(payload(**updates))






@pytest.mark.parametrize("role", ["coder", "producer", "architect", "verifier", "", None])
def test_only_explicit_implementation_binding_authorizes_diagnostics(role):
    invocation = pack(role)
    assert not is_producer_pack(invocation)
    invocation.metadata["bunshin"] = {"role": "implementation"}
    assert is_producer_pack(invocation)




@pytest.mark.parametrize("normalized", [False, True])
@pytest.mark.parametrize("error,started,code,error_type", [
    ("validation", False, "invalid_contract_submission", "SubmissionValidationError"),
    (OSError(SECRET), False, "submission_infrastructure_error", "OSError"),
    (sqlite3.OperationalError(SECRET), False, "submission_infrastructure_error", "OperationalError"),
    (TimeoutError(SECRET), True, "submission_outcome_unknown", "TimeoutError"),
    (type("PrivateException", (Exception,), {})(SECRET), False, "submission_infrastructure_error", "other"),
])
def test_contract_submission_error_projection_uses_only_normalized_type_tokens(normalized, error, started, code, error_type):
    from pal.bunshin.submission_errors import SubmissionValidationError, submission_error_result
    from pal.execution.runtime import ExecutionRuntime

    if error == "validation":
        error = SubmissionValidationError(SECRET)
    result = submission_error_result(call("submit_contract"), error,
        submission_started=started, invalid_code="invalid_contract_submission", correction=SECRET)
    if normalized:
        result = ExecutionRuntime._canonical_result_from_invocation("submit_contract", "private", result.invocation_result)
    original = deepcopy(result)
    item = producer_tool_diagnostic(call("call_tool", {"name": "submit_contract", "args": {"private": SECRET}}),
        round_index=7, tool_call_index=2, stage="completed", result=result)
    assert item["ok"] is False
    assert item["error_code"] == code
    assert item["error_type"] == error_type
    assert item["status"] == (code if normalized else "invalid" if code == "invalid_contract_submission" else "error")
    assert set(item) == FIELDS and len(json.dumps(item)) < 512
    assert "PRIVATE" not in json.dumps(item) and "PrivateException" not in json.dumps(item)
    assert result == original
















@pytest.mark.parametrize("role,alias", PRODUCER_BINDINGS)
@pytest.mark.parametrize("debug_enabled", [False, True])
def test_manager_owns_identity_and_rejects_wrong_roles_and_untyped_payloads(tmp_path, debug_enabled, role, alias):
    async def scenario():
        manager = BunshinManager(tmp_path)
        recorded = []
        manager.workflow_service.repository.role_events.record_worker_event = recorded.append
        manager.events.queue_event = Mock()
        state = BunshinRunState(bunshin_id="session", run_id="run",
            pack=pack(role, prompt_log_enabled=debug_enabled))
        manager.runs["run"] = state
        event = {"event_kind": "producer_tool_diagnostic", "run_id": "run", "invocation_id": SECRET,
            "_attempt_id": ATTEMPT, "_owner_run_id": "run", "unexpected": SECRET,
            "payload": payload(tool_alias=alias, attempt_id="att_" + "b" * 24)}
        await manager._publish_worker_event(event)
        assert recorded == [{"event_kind": "producer_tool_diagnostic", "invocation_id": "session",
                             "payload": payload(tool_alias=alias, attempt_id=ATTEMPT)}]
        for changes in ({"payload": payload(tool_alias=alias, error=SECRET)},
                        {"payload": payload(tool_alias=alias, status=SECRET)},
                        {"payload": payload(tool_alias=alias, error_type=SECRET)},
                        {"payload": payload(tool_alias=alias, error_type="UnknownError")},
                        {"payload": payload(tool_alias="submit_candidate" if role == "architect" else "submit_contract")},
                        {"payload": payload(tool_alias="submit_candidate", error_type="ValueError")},
                        {"_attempt_id": SECRET}, {"_attempt_id": ""}, {"_owner_run_id": "missing"},
                        {"_owner_run_id": None}, {"_owner_run_id": ["run"]}):
            await manager._publish_worker_event({**event, **changes})
        for wrong_role in ("coder", "reviewer", "verifier", "", "implementation" if role == "architect" else "architect"):
            state.pack.metadata["bunshin"]["role"] = wrong_role
            await manager._publish_worker_event(event)
        assert len(recorded) == 1
        assert state.producer_diagnostic_count == 1
        manager.events.queue_event.assert_not_called()
        assert not state.last_event and state.status == "running"
    asyncio.run(scenario())




@pytest.mark.parametrize("debug_enabled", [False, True])
def test_worker_cannot_forge_manager_git_diagnostics(tmp_path, debug_enabled):
    async def scenario():
        manager = BunshinManager(tmp_path)
        record = Mock()
        manager.workflow_service.repository.role_events.record_worker_event = record
        manager.events.queue_event = Mock()
        state = BunshinRunState(bunshin_id="session", run_id="run",
            pack=pack(prompt_log_enabled=debug_enabled))
        manager.runs["run"] = state
        await manager._publish_worker_event({"event_kind": "git_gateway_diagnostic",
            "run_id": "run", "_attempt_id": ATTEMPT, "_owner_run_id": "run", "payload": {"private": SECRET}})
        record.assert_not_called()
        manager.events.queue_event.assert_not_called()
        assert not state.last_event
    asyncio.run(scenario())




@pytest.mark.parametrize("role,alias", PRODUCER_BINDINGS)
def test_durable_retention_survives_manager_reconstruction_without_affecting_progress(tmp_path, role, alias):
    from pal.bunshin import AggregateType, ContentAddressedArtifactStore
    from pal.bunshin.submission_drafts import AUTHORING_CONTRACT_VERSION

    async def scenario():
        manager = BunshinManager(tmp_path)
        repository = manager.workflow_service.repository
        artifacts = ContentAddressedArtifactStore(tmp_path, repository.artifacts)
        prompt = artifacts.put_json({"prompt": "fixture"}, artifact_type="RolePromptPackArtifact")
        lease = repository.leases.claim_lease(f"{role}:node", "session", ttl_seconds=60)
        repository.role_invocations.record_role_invocation(
            invocation_id="session", workflow_id="workflow", aggregate_type=AggregateType.DAG_NODE_RUN,
            aggregate_id="node", lease_resource_key=lease.resource_key, fencing_token=lease.fencing_token,
            role=role, mode="produce", role_profile_id="software_engineering.coder",
            family_binding_sha="binding", authoring_contract_version=AUTHORING_CONTRACT_VERSION,
            prompt_pack_ref=prompt.to_dict())
        for cycle in range(2):
            manager = BunshinManager(tmp_path)
            manager.runs["run"] = BunshinRunState(bunshin_id="session", run_id="run", pack=pack(role))
            for index in range(180):
                await manager._publish_worker_event({"event_kind": "producer_tool_diagnostic",
                    "run_id": "run", "invocation_id": SECRET, "_attempt_id": ATTEMPT, "_owner_run_id": "run",
                    "payload": payload(tool_alias=alias, round=index,
                        stage="started" if index % 2 == 0 else "completed",
                        error_type="SubmissionValidationError" if role == "architect" and index % 2 else None)})
            await manager._publish_worker_event({"event_kind": "progress", "run_id": "run",
                "invocation_id": "session", "_attempt_id": ATTEMPT, "_owner_run_id": "run",
                "payload": {"phase": "llm_round_completed", "round": 90 + cycle, "tool_call_count": 90}})
        with repository.database.read_connection() as connection:
            rows = connection.execute("SELECT payload_json FROM bunshin_worker_events "
                "WHERE event_kind='producer_tool_diagnostic' ORDER BY event_id").fetchall()
            completed = connection.execute("SELECT last_completed_turn FROM bunshin_role_invocations "
                "WHERE invocation_id='session'").fetchone()[0]
        assert len(rows) == MAX_PRODUCER_TOOL_DIAGNOSTICS
        assert completed == 91
        diagnostics = [json.loads(row["payload_json"]) for row in rows]
        assert all(set(item) == FIELDS and item["attempt_id"] == ATTEMPT for item in diagnostics)
        assert all(item["tool_alias"] == alias for item in diagnostics)
        assert all(len(row["payload_json"]) < 512 for row in rows)
        assert "PRIVATE" not in json.dumps(diagnostics)
    asyncio.run(scenario())
