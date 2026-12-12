"""The Manager row owns the delivery identity and its durable outcome."""
import pytest

from pal.bunshin.capabilities import BunshinManagerProvider
from pal.bunshin.event_contracts import delivery_payload
from pal.bunshin.manager import _delivery_event_from_row
from pal.bunshin.service import BunshinWorkflowService


@pytest.fixture
def delivery(tmp_path):
    service = BunshinWorkflowService(tmp_path)
    task = service.create_task({
        "title": "Weather", "objective": "Record weather", "profile": "general.generic",
        "workspace": {"kind": "managed_git"}, "actor": "pal", "source_channel": "local",
        "delivery_binding": {"channel_id": "local", "channel_kind": "socket", "reply_target": {"session_id": "one"}},
    })
    store = service.repository.deliveries
    wrong = dict(delivery_id="wrong", task_id="wrong", workflow_id="wrong", event_kind="terminal")
    row = store.enqueue_task_delivery(
        task_id=task["task_id"], workflow_id="workflow", event_kind="workflow_terminal",
        payload={**wrong, "payload": {**wrong, "summary": "done"}}, dedup_key="fixture",
    )
    event = _delivery_event_from_row(row)
    projected = delivery_payload(event)
    for key in wrong:
        assert projected[key] == event[key] == row[key]
    assert projected["summary"] == "done"
    return store, event, projected


@pytest.mark.parametrize("uncertain", [False, True])
def test_only_identical_terminal_receipts_can_be_replayed(delivery, uncertain):
    store, _, payload = delivery
    commit, conflict = store.acknowledge_task_delivery, store.mark_task_delivery_uncertain
    if uncertain:
        commit, conflict = conflict, commit
    key = payload["delivery_id"]
    assert not commit("absent")
    assert commit(key) and commit(key)
    assert not conflict(key)
    assert not store.list_pending_task_deliveries()


@pytest.mark.parametrize("first", [False, None, "false", 1, "lost"])
def test_unconfirmed_final_ack_keeps_accepted_parts(tmp_path, delivery, monkeypatch, first):
    store, event, payload = delivery
    provider = BunshinManagerProvider(tmp_path)
    monkeypatch.setattr(provider, "_prepare_delivery_event", lambda item: item)
    attempts = []

    def request(method, params):
        key = params["delivery_id"]
        assert key == payload["delivery_id"]
        if method == "list_task_delivery_parts":
            return {"parts": store.delivered_task_delivery_parts(key)}
        if method == "ack_task_delivery_part":
            return {"acknowledged": store.acknowledge_task_delivery_part(key, params["part_key"])}
        assert method == "ack_task_delivery"
        attempts.append(key)
        if len(attempts) == 1:
            if first == "lost":
                assert store.acknowledge_task_delivery(key)
                raise TimeoutError("reply lost")
            return {"acknowledged": first}
        return {"acknowledged": store.acknowledge_task_delivery(key)}

    monkeypatch.setattr(provider.client, "request_sync", request)
    provider._buffer_event(event)
    sent = []
    for expected in (False, True):
        item, = provider.drain_events_sync()["events"]
        packet = delivery_payload(item)
        if "primary" not in provider.delivered_event_parts(packet):
            sent.append("primary")
            assert provider.settle_event_part(packet, "primary")
        assert provider.settle_event(packet, accepted=True) is expected
    assert sent == ["primary"] and len(attempts) == 2
    assert not provider.has_pending_events() and not store.list_pending_task_deliveries()


def test_lost_uncertain_receipt_does_not_authorize_a_second_send(tmp_path, delivery, monkeypatch):
    from pal.foundation.background_inbox import BackgroundInbox

    store, event, payload = delivery
    inbox = BackgroundInbox(tmp_path)
    inbox.publish(payload["workflow_id"], {"result_text": "done"}, delivery_status="pending")
    provider = BunshinManagerProvider(tmp_path)
    monkeypatch.setattr(provider, "_prepare_delivery_event", lambda item: item)
    replies = []

    def request(method, params):
        assert method == "mark_task_delivery_uncertain"
        replies.append(store.mark_task_delivery_uncertain(params["delivery_id"]))
        if len(replies) == 1:
            raise TimeoutError("lost reply")
        return {"settled": replies[-1]}

    monkeypatch.setattr(provider.client, "request_sync", request)
    provider._buffer_event(event)
    assert provider.drain_events_sync()["events"] == [event]
    assert provider.begin_background_delivery(payload)
    with pytest.raises(TimeoutError):
        provider.mark_background_delivery_uncertain(payload)
    assert provider.drain_events_sync()["events"] == [event]
    assert not provider.begin_background_delivery(payload)
    assert replies == [True, True] and not provider.has_pending_events()
    assert inbox.pending()[0]["delivery_status"] == "unknown"
