"""Durable timer admission and Manager receipts across plugin generations."""
import asyncio
from dataclasses import replace

import pytest

from pal.foundation import PalV2Database
from pal.proactive import ProactiveDefinition, ProactiveRepository
from pal.proactive.dispatch import dispatch_pending_run
from pal.shared import ProactiveTriggerEvent


DUE = "2026-02-01T09:00:00Z"
NEXT = "2026-02-02T09:00:00Z"
TASK = ProactiveDefinition("report", "read notes", out_channel_id="inbox",
                           out_reply_target={"thread": "frozen"},
                           schedule={"cadence": "once", "run_at_utc": DUE})
TRIGGER = ProactiveTriggerEvent("report", "scheduled", {"scheduled_for": DUE})


@pytest.fixture
def generations(tmp_path):
    old, new = [PalV2Database(tmp_path / "pal.sqlite3") for _ in range(2)]
    try:
        first, second = [ProactiveRepository(owner=db) for db in (old, new)]
        old.peewee_db.create_tables([first.definitions, first.runs])
        first.upsert_definition(TASK, next_due_at_utc=DUE)
        yield first, second
    finally:
        old.close()
        new.close()


def test_replayed_timer_does_not_rewind_replaced_schedule(generations):
    old, new = generations
    receipt = old.queue_background_run(TRIGGER, TASK, next_due=None)
    new.upsert_definition(replace(TASK, goal="replacement"), next_due_at_utc=NEXT)
    before = new.list_definitions()
    assert old.queue_background_run(TRIGGER, TASK, next_due=None) == receipt
    assert new.list_definitions() == before
    run, = new.pending_background_runs()
    assert run.trigger_metadata["definition"]["goal"] == TASK.goal


@pytest.mark.parametrize("change", ["disable", "delete", "reschedule", "replace"])
def test_stale_admission_rolls_back_insertion(generations, change):
    old, new = generations
    if change == "delete":
        new.delete_definition(TASK.proactive_id)
    else:
        updated = replace(TASK, enabled=change != "disable", goal="new" if change == "replace" else TASK.goal)
        new.upsert_definition(updated, next_due_at_utc=NEXT if change == "reschedule" else DUE)
    before = new.list_definitions()
    with pytest.raises(ValueError, match="stale"):
        old.queue_background_run(TRIGGER, TASK, next_due=None)
    assert new.run_count() == 0
    assert new.list_definitions() == before


@pytest.mark.parametrize("receipt", [None, {"workflow_id": " "}, {"status": "busy"}])
def test_retry_uses_exact_frozen_request_and_polls_after_ack(generations, receipt):
    old, new = generations
    run_id = old.queue_background_run(TRIGGER, TASK, next_due=None)
    calls = []

    class Manager:
        async def start_scheduled_run(self, request):
            calls.append(request)
            if len(calls) == 1:
                row, = new.pending_background_runs()
                assert row.status == "submitting" and row.trigger_metadata["dispatch_request"] == request
                if receipt is None:
                    raise TimeoutError("lost ack")
                return receipt
            return {"workflow_id": "wf"}

        async def scheduled_run_status(self, workflow_id):
            assert workflow_id == "wf"
            return {"workflow": {"workflow_state": "completed", "delivery": {"result_text": "finished"}}}

    def resolve(channel, target):
        return {"channel_id": channel, "reply_target": target, "channel_kind": "test"}

    manager = Manager()
    asyncio.run(dispatch_pending_run(old, manager, resolve))
    row, = new.pending_background_runs()
    assert row.status == "submitting"
    assert "workflow_id" not in row.trigger_metadata
    new.upsert_definition(replace(TASK, out_channel_id="other"), next_due_at_utc=NEXT)
    for _ in range(2):
        asyncio.run(dispatch_pending_run(new, manager, lambda *_: pytest.fail("route changed")))
    assert len(calls) == 2 and calls[0] == calls[1]
    assert calls[0]["run_id"] == run_id
    assert calls[0]["delivery_binding"]["reply_target"] == TASK.out_reply_target
    assert not new.pending_background_runs()
    assert new.latest_run("report").output_summary == "finished"


def test_manager_reopens_after_commit_before_ack_without_second_workflow(tmp_path, generations):
    from pal.bunshin.manager import BunshinManager

    old, new = generations
    old.queue_background_run(TRIGGER, TASK, next_due=None)
    root = tmp_path / "manager"

    class ManagerPort:
        def __init__(self, *, drop_ack):
            self.manager = BunshinManager(root)
            self.drop_ack = drop_ack

        async def start_scheduled_run(self, request):
            response = await self.manager._call_method("start_scheduled_run", request)
            if self.drop_ack:
                raise TimeoutError("lost after commit")
            return response

    def resolve(channel, target):
        return {"channel_id": channel, "channel_kind": "telegram", "reply_target": {"chat_id": "1"}}

    first = ManagerPort(drop_ack=True)
    asyncio.run(dispatch_pending_run(old, first, resolve))
    workflow, = first.manager.workflow_service.repository.queries.workflow_ids()
    assert new.latest_run("report").status == "submitting"
    replacement = ManagerPort(drop_ack=False)
    asyncio.run(dispatch_pending_run(new, replacement, lambda *_: pytest.fail("route re-resolved")))
    assert replacement.manager.workflow_service.repository.queries.workflow_ids() == (workflow,)
    recovered = new.latest_run("report")
    assert recovered.status == "dispatched"
    assert recovered.trigger_metadata["workflow_id"] == workflow
