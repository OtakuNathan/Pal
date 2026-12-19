"""Current-workflow selection must not depend on a bounded history page."""
from __future__ import annotations

import json
from concurrent.futures import ThreadPoolExecutor
from threading import Barrier

import pytest

from pal.bunshin.contracts import AggregateType
from pal.bunshin.service import BunshinWorkflowService


@pytest.fixture
def service(tmp_path):
    result = BunshinWorkflowService(tmp_path)
    result.create_task({
        "task_id": "task", "title": "Selection regression", "objective": "Select current workflow",
        "profile": "software_engineering.v2_coder", "actor": "nathan",
        "workspace": {"kind": "new_project", "project_name": "selection"},
    })
    return result


def row(service, identity, state, *, time=0, archived=False, owner="nathan", task="task"):
    # Fixture storage only: materialize history shapes without running workers.
    with service.repository.database.transaction() as connection:
        connection.execute(
            "INSERT INTO bunshin_aggregate_snapshots "
            "(aggregate_type, aggregate_id, workflow_id, state, version, payload_json, created_at, updated_at) "
            "VALUES (?, ?, ?, ?, 1, ?, ?, ?)",
            (AggregateType.WORKFLOW.value, identity, identity, state,
             json.dumps({"task_id": task, "owner": owner, "archived": archived}),
             f"2026-10-09T00:{time:02d}:00Z", f"2026-10-09T00:{time:02d}:00Z"),
        )


def history(service):
    for index in range(25):
        row(service, f"history-{index:02d}", "COMPLETED", time=index + 1, archived=True)


def select(service, include_terminal=True):
    return service.resolve_task_workflow_selector(
        selector="Selection regression", actor="nathan", include_terminal=include_terminal,
    )[1]


@pytest.mark.parametrize("state", ["ACTIVE", "RESTARTING"])
def test_current_workflow_survives_more_than_twenty_newer_archived_rows(service, state):
    row(service, "current", state)
    history(service)
    assert select(service) == "current"


@pytest.mark.parametrize("include_terminal", [False, True])
def test_replacement_precedes_newer_restarting_source_and_history(service, include_terminal):
    row(service, "replacement", "ACTIVE")
    row(service, "source", "RESTARTING", time=40)
    history(service)
    assert select(service, include_terminal) == "replacement"


def test_lone_restarting_is_not_a_control_target(service):
    row(service, "source", "RESTARTING")
    assert select(service, False) == ""


def test_multiple_active_workflows_cannot_hide_behind_history_or_restarting(service):
    row(service, "first", "ACTIVE")
    row(service, "second", "PAUSED")
    for index in range(25):
        row(service, f"source-{index}", "RESTARTING", time=index + 1)
    history(service)
    for include_terminal in (False, True):
        with pytest.raises(ValueError, match="multiple active workflows"):
            select(service, include_terminal)


def test_terminal_fallback_returns_latest_archived_history_only_for_status(service):
    history(service)
    assert select(service) == "history-24"
    assert select(service, False) == ""


def test_no_workflows_returns_empty_identity(service):
    assert select(service) == ""
    assert select(service, False) == ""


def test_selection_is_scoped_to_actor_and_task(service):
    row(service, "mine", "ACTIVE")
    row(service, "other-actor", "ACTIVE", time=30, owner="someone-else")
    row(service, "other-task", "ACTIVE", time=30, task="another-task")
    assert select(service) == "mine"


def test_archived_filter_is_preserved_even_for_invalid_active_history(service):
    row(service, "archived-active", "ACTIVE", archived=True)
    assert select(service) == "archived-active"
    assert select(service, False) == ""


def test_newest_restarting_fallback_and_identity_tie_break(service):
    row(service, "older", "RESTARTING")
    row(service, "z-source", "RESTARTING", time=1)
    row(service, "a-source", "RESTARTING", time=1)
    history(service)
    assert select(service) == "a-source"


def test_database_contract_returns_only_two_ranked_candidates(service):
    row(service, "replacement", "ACTIVE")
    row(service, "source", "RESTARTING")
    history(service)
    candidates = service.repository.search.task_workflow_candidates(
        actor_id="nathan", task_id="task", include_terminal=True,
    )
    assert [item["workflow_id"] for item in candidates] == ["replacement", "source"]


def test_latest_workflow_for_plan_recovery_uses_launch_order(service):
    row(service, "older-plan", "CANCELLED", time=1, archived=True)
    row(service, "latest-plan", "CANCELLED", time=2)
    with service.repository.database.write_connection() as connection:
        connection.execute(
            "UPDATE bunshin_aggregate_snapshots SET updated_at='2026-10-09T00:15:00Z' "
            "WHERE aggregate_id='older-plan'"
        )
    latest = service.repository.search.latest_task_workflow(actor_id="nathan", task_id="task")
    assert latest == {"workflow_id": "latest-plan", "workflow_state": "CANCELLED"}


def test_concurrent_one_click_starts_create_one_task_and_one_workflow(service, monkeypatch):
    request = {
        "title": "Concurrent intake", "actor": "nathan", "goal": "Check the new project",
        "profile": "software_engineering.v2_coder",
        "workspace": {"kind": "new_project", "project_name": "concurrent-intake"},
        "task_spec": {"objective": "Check the new project"},
        "delivery_binding": {
            "channel_id": "test", "channel_kind": "socket", "reply_target": {"session_id": "test"},
        },
    }
    both_missed = Barrier(2, timeout=30)
    prepare = service._prepare_task_creation

    def prepare_concurrently(data):
        both_missed.wait()
        return prepare(data)

    with pytest.raises(ValueError, match="requires task_spec"):
        service.start_workflow({**request, "task_spec": None})
    assert not service.repository.search.search_tasks(query="Concurrent intake", owner="nathan")

    def start(channel):
        try:
            return channel, service.start_workflow({
                **request, "delivery_binding": {**request["delivery_binding"], "channel_id": channel},
            })
        except ValueError as exc:
            return channel, exc

    monkeypatch.setattr(service, "_prepare_task_creation", prepare_concurrently)
    with ThreadPoolExecutor(max_workers=2) as workers:
        outcomes = list(workers.map(start, ("session-a", "session-b")))
    accepted = [(channel, result) for channel, result in outcomes if isinstance(result, dict)]
    rejected = [result for _, result in outcomes if isinstance(result, ValueError)]
    assert len(accepted) == len(rejected) == 1
    assert "Task already has an active workflow" in str(rejected[0])
    task_id, workflow_id = service.resolve_task_workflow_selector(
        selector="Concurrent intake", actor="nathan", include_terminal=False,
    )
    channel, launched = accepted[0]
    assert (task_id, workflow_id) == (launched["task_id"], launched["workflow_id"])
    assert service.repository.delivery_bindings.read_task_delivery(task_id)["current"]["channel_id"] == channel


@pytest.mark.parametrize(("method", "params", "expected"), [
    ("restart_execution", {"workflow_id": "private-missing", "reason": "retry"}, "workflow not found"),
    ("start_workflow", {"role_endpoints": []}, "role_endpoints"),
    ("start_workflow", {"goal": "review", "profile": "private-unknown", "delivery_binding": {"channel_id": "local"}},
     "unknown bunshin profile"),
    ("submit_human_decision", {"workflow_id": "private-missing", "decision": "edit"}, "edit_instruction"),
])
def test_manager_reports_only_public_pre_admission_failures(service, method, params, expected):
    import asyncio
    from types import SimpleNamespace

    from pal.bunshin.ipc import BunshinManagerRpcError
    from pal.bunshin.manager import BunshinManager
    from pal.bunshin.workflow_operations import apply_workflow_write
    from pal.plugins_builtin.bunshin.native_tools import _confirmed_rejection

    async def invoke(name, data):
        if name == "start_workflow":
            return service.start_workflow(data)
        return apply_workflow_write(service, name, data)

    manager = SimpleNamespace(_call_method=invoke, logger=None)
    request = {"method": method, "params": {**params, "actor": "nathan", "source_channel": "local"}}
    response = asyncio.run(BunshinManager._dispatch(manager, request))
    error = response["error"]
    rejection = _confirmed_rejection(BunshinManagerRpcError("private-rpc", kind=error["kind"], payload=error))
    assert rejection is not None, error["kind"]
    assert expected in rejection.llm_text
    assert "private-" not in rejection.llm_text
    assert rejection.effect_receipt.outcome.value == "not_started"
    assert rejection.structured["retry"] == "correct_input"


@pytest.mark.parametrize(("subject", "reason"), [
    ("", "multiple TRIAGE_REQUIRED"),
    ("private-subject", "no TRIAGE_REQUIRED item matches"),
    ("phase:workflow", "ambiguous"),
])
def test_triage_selector_rejects_before_dispatch(service, monkeypatch, subject, reason):
    from types import SimpleNamespace
    from pal.bunshin.contracts import WorkflowRequestRejected

    candidate = SimpleNamespace(aggregate_type=AggregateType.WORKFLOW, payload={})
    monkeypatch.setattr(BunshinWorkflowService, "_triage_candidates", lambda *_: (candidate, candidate))
    with pytest.raises(WorkflowRequestRejected, match=reason) as failure:
        service.resolve_triage(workflow_id="private-id", actor="nathan", source_channel="local",
                               subject=subject, resolution="ready")
    assert "private-" not in str(failure.value)


def _dispatch_write(manager, method, params):
    """Exercise Manager dispatch and tool projection with only the socket replaced."""
    import asyncio
    from pal.bunshin.ipc import BunshinManagerRpcError
    from pal.plugins_builtin.bunshin.native_tools import _submit_operation

    class Client:
        def request_sync(self, name, arguments):
            response = asyncio.run(manager._dispatch({"method": name, "params": arguments}))
            if response["ok"]:
                return response["result"]
            error = response["error"]
            raise BunshinManagerRpcError("private-rpc", kind=error["kind"], payload=error)

    return _submit_operation(Client(), method, params, "test")


@pytest.mark.parametrize(("method", "params", "expected"), [
    ("submit_external_product", {"target": "node", "node_run_id": "missing", "generation": 1,
                                 "submission_id": "s"}, "unknown workflow or node"),
    ("submit_external_product", {"target": "plan", "node_run_id": "missing", "generation": 1,
                                 "submission_id": "s", "artifact_ref": {}}, "unknown workflow plan"),
    ("answer_workflow_question", {"answer": "private-answer"}, "0 pending worker questions"),
    ("submit_human_decision", {"decision": "accept"}, "no pending human decision"),
    ("rebind_task_delivery", {"task_id": "missing", "binding": {"channel_id": "local", "channel_kind": "socket",
                              "reply_target": {"session_id": "private-route"}}}, "no delivery binding"),
])
def test_manager_write_refusal_reaches_tool_without_private_diagnostics(tmp_path, method, params, expected):
    from pal.bunshin.manager import BunshinManager

    manager = BunshinManager(tmp_path)

    result = _dispatch_write(manager, method, {
        "actor": "nathan", "source_channel": "local", "workflow_id": "private-id", **params,
    })
    assert result.effect_receipt.outcome.value == "not_started", result.llm_text
    assert result.structured["retry"] == "correct_input"
    assert expected in result.llm_text
    assert "private-" not in result.llm_text


def test_rebind_replay_failure_preserves_committed_effect(service, monkeypatch):
    from pal.bunshin.manager import BunshinManager

    manager = BunshinManager(service.runtime_root)
    store = manager.workflow_service.repository.delivery_bindings
    origin = {"channel_id": "old", "channel_kind": "socket", "reply_target": {"session_id": "private-old"}}
    store.bind_task_delivery(task_id="task", binding=origin)
    destination = {**origin, "channel_id": "new", "reply_target": {"session_id": "private-new"}}

    def replay(*args, **kwargs):
        raise RuntimeError("private-replay-diagnostic")

    monkeypatch.setattr(manager, "_replay_waiting_task_deliveries", replay)

    result = _dispatch_write(manager, "rebind_task_delivery", {
        "task_id": "task", "task": "Selection regression", "binding": destination,
    })
    assert store.read_task_delivery("task")["binding_version"] == 2
    assert result.effect_receipt.outcome.value == "applied"
    assert result.structured["retry"] == "reconcile_first"
    assert "binding changed" in result.llm_text and "replay" in result.llm_text
    assert "private-" not in str(result)
