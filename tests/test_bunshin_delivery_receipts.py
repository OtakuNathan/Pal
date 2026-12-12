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


@pytest.mark.parametrize("disposition", [1, 3])
def test_native_notice_claim_replays_only_the_receipt(tmp_path, delivery, monkeypatch, disposition):
    from pal.plugins_builtin.bunshin.native_events import ADVANCED, EMPTY, FAILED, RETRY, NativeTaskEvents

    store, event, payload = delivery
    provider = BunshinManagerProvider(tmp_path, native_model_service=True, exclusive_attachment=True)
    packet = {**event, "payload": {"summary": "done", "route": {
        "endpoint_id": "local", "channel_kind": "socket", "control_scope_key": "opaque", "reply_target": {"session_id": "one"},
    }}}
    monkeypatch.setattr(provider, "_prepare_delivery_event", lambda item: item)
    operations = []

    def request(method, params):
        key = params["delivery_id"]
        if method == "list_task_delivery_parts":
            return {"parts": store.delivered_task_delivery_parts(key)}
        operations.append(method)
        if len(operations) == 1:
            raise TimeoutError("lost before reaching Manager")
        if method == "ack_task_delivery_part":
            return {"acknowledged": store.acknowledge_task_delivery_part(key, params["part_key"])}
        if method == "ack_task_delivery":
            return {"acknowledged": store.acknowledge_task_delivery(key)}
        assert method == "mark_task_delivery_uncertain"
        return {"settled": store.mark_task_delivery_uncertain(key)}

    monkeypatch.setattr(provider.client, "request_sync", request)
    events = NativeTaskEvents(provider)
    try:
        provider._buffer_event(packet)
        claim, identity, text, *_ = events.take()
        assert identity == payload["delivery_id"] and text == "done"
        assert events.take() == FAILED and events.settle("wrong", disposition) == FAILED and not operations
        assert events.settle(claim, disposition) == RETRY
        assert events.settle(claim, disposition) == FAILED
        assert events.take() == ADVANCED and events.take() == EMPTY
        assert not store.list_pending_task_deliveries()
        if disposition == 1:
            assert operations == ["ack_task_delivery_part", "ack_task_delivery_part", "ack_task_delivery"]
        else:
            assert operations == ["mark_task_delivery_uncertain"] * 2
    finally:
        events.close()


def test_native_refusal_preserves_claim_order_and_skips_unsupported_events(tmp_path, delivery, monkeypatch):
    from pal.plugins_builtin.bunshin.native_events import REFUSED, RETRY, NativeTaskEvents

    _, event, _ = delivery
    owner = BunshinManagerProvider(tmp_path, native_model_service=True, exclusive_attachment=True)
    monkeypatch.setattr(owner, "_prepare_delivery_event", lambda item: item)
    deferred = []

    def request(method, params):
        if method == "list_task_delivery_parts":
            return {"parts": []}
        assert method == "defer_task_delivery"
        deferred.append(params["delivery_id"])
        return {"deferred": True}

    monkeypatch.setattr(owner.client, "request_sync", request)
    route = {"endpoint_id": "local", "channel_kind": "socket", "control_scope_key": "opaque",
             "reply_target": {"session_id": "one"}}
    events = NativeTaskEvents(owner)
    try:
        for key, task in (("file", "c"), ("first", "a"), ("later", "a"), ("other", "b")):
            body = {"route": route, "summary": key, "attachments": ["file"] if key == "file" else []}
            owner._buffer_event({**event, "delivery_id": key, "task_id": task, "payload": body})
        for expected in ("first", "other", "first"):
            token, identity, *_ = events.take()
            assert identity == expected
            assert events.settle(token, REFUSED) == RETRY
        assert deferred == ["first", "other", "first"]
        assert owner.has_pending_events()
        assert not owner._inflight_event_keys
    finally:
        events.close()
