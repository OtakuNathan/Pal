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


@pytest.mark.parametrize("disposition,reason", [(1, "part ACK"), (3, "uncertainty receipt")])
def test_shutdown_reports_unconfirmed_notice_receipt(tmp_path, delivery, monkeypatch, disposition, reason):
    from pal.plugins_builtin.bunshin.native_events import RETRY, NativeTaskEvents

    _, event, _ = delivery
    owner = BunshinManagerProvider(tmp_path, native_model_service=True, exclusive_attachment=True)
    monkeypatch.setattr(owner, "_prepare_delivery_event", lambda item: item)

    def request(method, params):
        if method == "list_task_delivery_parts":
            return {"parts": []}
        raise TimeoutError("receipt unavailable")

    monkeypatch.setattr(owner.client, "request_sync", request)
    events = NativeTaskEvents(owner)
    owner._buffer_event({**event, "payload": {"summary": "done", "route": {
        "endpoint_id": "local", "channel_kind": "socket", "control_scope_key": "opaque", "reply_target": {"session_id": "one"},
    }}})
    claim, *_ = events.take()
    assert events.settle(claim, disposition) == RETRY
    with pytest.raises(RuntimeError, match=reason):
        events.close()
    assert owner.event_notify is None
    assert events.reader.fileno() == events.writer.fileno() == -1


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


@pytest.mark.parametrize("committed", [False, True])
def test_background_parts_resume_after_lost_attachment_ack(tmp_path, delivery, monkeypatch, committed):
    from pal.foundation.background_inbox import BackgroundInbox
    from pal.plugins_builtin.bunshin.native_events import ACCEPTED, ADVANCED, EMPTY, FAILED, RETRY, NativeTaskEvents

    store, event, payload = delivery
    owner = BunshinManagerProvider(tmp_path, native_model_service=True, exclusive_attachment=True)
    inbox = BackgroundInbox(tmp_path)
    inbox.publish(payload["workflow_id"], {"result_text": "done"}, delivery_status="pending")
    ref = owner._event_artifacts.put_bytes(b"report", artifact_type="TaskDeliverableArtifact", media_type="text/plain")
    path = owner._event_repository.artifacts.read_artifact_record(ref.sha256)["storage_path"]
    files = [{"path": path, "file_name": f"part-{i}.txt"} for i in range(2)]
    packet = {**event, "payload": {"summary": "done", "attachments": files, "background_handoff": True, "route": {
        "endpoint_id": "local", "channel_kind": "socket", "control_scope_key": "opaque", "reply_target": {"session_id": "one"},
    }}}
    monkeypatch.setattr(owner, "_prepare_delivery_event", lambda item: item)
    attempts = []

    def request(method, params):
        key = params["delivery_id"]
        if method == "list_task_delivery_parts":
            return {"parts": store.delivered_task_delivery_parts(key)}
        if method == "ack_task_delivery":
            return {"acknowledged": store.acknowledge_task_delivery(key)}
        assert method == "ack_task_delivery_part"
        attempts.append(params["part_key"])
        if len(attempts) == 1:
            if committed:
                assert store.acknowledge_task_delivery_part(key, params["part_key"])
            raise TimeoutError("receipt lost")
        return {"acknowledged": store.acknowledge_task_delivery_part(key, params["part_key"])}

    monkeypatch.setattr(owner.client, "request_sync", request)
    events = NativeTaskEvents(owner)
    try:
        owner._buffer_event(packet)
        first = events.take()
        assert first[2][1] == "part-0.txt"
        assert events.settle(first[0], ACCEPTED) == RETRY
        second = events.take()
        assert second[2][1] == "part-1.txt" and second[0] != first[0]
        assert events.settle(first[0], ACCEPTED) == FAILED
        primary = events.settle(second[0], ACCEPTED)
        assert primary[2] == "done"
        assert inbox.pending()[0]["delivery_status"] == "sending"
        assert events.settle(primary[0], ACCEPTED) == ADVANCED
        assert inbox.pending()[0]["delivery_status"] == "delivered"
        assert events.take() == EMPTY
        assert attempts == ["attachment:0", "attachment:0", "attachment:1", "primary"]
    finally:
        events.close()


def test_task_file_requires_canonical_product_and_matching_digest(tmp_path, delivery):
    import hashlib

    owner = BunshinManagerProvider(tmp_path, native_model_service=True, exclusive_attachment=True)
    for kind in ("TaskDeliverableArtifact", "ProducerReportArtifact"):
        ref = owner._event_artifacts.put_bytes(b"report", artifact_type=kind, media_type="text/plain")
        path = owner._event_artifacts.root / ref.sha256[:2] / ref.sha256
        if kind == "ProducerReportArtifact":
            with pytest.raises(ValueError):
                owner.verified_delivery_digest(str(path))
            continue
        assert owner.verified_delivery_digest(str(path)) == hashlib.sha256(b"report").hexdigest()
        foreign = tmp_path / ref.sha256
        foreign.write_bytes(b"report")
        with pytest.raises(ValueError):
            owner.verified_delivery_digest(str(foreign))
        path.write_bytes(b"changed")
        with pytest.raises(IOError):
            owner.verified_delivery_digest(str(path))


@pytest.mark.parametrize("outcome", ["unknown", "lost", "terminal"])
def test_card_selection_never_retries_an_unconfirmed_action(tmp_path, delivery, monkeypatch, outcome):
    import json
    from pal.plugins_builtin.bunshin.native_events import NativeTaskEvents, ADVANCED, REFUSED, UNCERTAIN, ACCEPTED

    store, event, _ = delivery
    provider = BunshinManagerProvider(tmp_path, native_model_service=True, exclusive_attachment=True)
    calls = []

    def request(method, params):
        key = params["delivery_id"]
        if method == "list_task_delivery_parts":
            return {"parts": store.delivered_task_delivery_parts(key)}
        if method == "ack_task_delivery_part":
            return {"acknowledged": store.acknowledge_task_delivery_part(key, params["part_key"])}
        if method == "ack_task_delivery":
            return {"acknowledged": store.acknowledge_task_delivery(key)}
        assert method == "select_task_card"
        calls.append(params)
        if outcome == "lost":
            raise TimeoutError("unknown effect")
        return {"ok": 1}

    monkeypatch.setattr(provider.client, "request_sync", request)
    events = NativeTaskEvents(provider)

    def publish(kind, body):
        row = store.enqueue_task_delivery(task_id=event["task_id"], workflow_id="workflow", event_kind=kind,
                                          payload={"payload": body}, dedup_key=kind)
        provider._buffer_event(_delivery_event_from_row(row))

    try:
        publish("approval_requested", {"approval_id": "private-request", "run_id": "run", "title": "Review"})
        claim, _, (mode, raw), endpoint, channel, _, scope = events.take()
        assert mode == "open" and "private-request" not in raw
        card = json.loads(raw)
        click = (card["interaction_id"], card["buttons"][0][2]["token"], None, endpoint, channel, scope)
        assert events.settle(claim, ACCEPTED) == ADVANCED
        if outcome == "terminal":
            publish("terminal", {"resolved_interactions": [
                {"interaction_kind": "bunshin_approval", "interaction_id": "private-request"}]})
            claim, _, (mode, raw), *_ = events.take()
            assert mode == "resolve" and json.loads(raw)["interaction_id"] == card["interaction_id"]
            assert events.settle(claim, ACCEPTED) == ADVANCED
            assert not calls
        else:
            assert events.select(click) == UNCERTAIN
        assert events.select(click) == REFUSED
        assert len(calls) == int(outcome != "terminal")
    finally:
        events.close()


@pytest.mark.parametrize("status", ["discarded", "not_requested", "pending"])
def test_native_uncertain_card_close_preserves_silent_result(tmp_path, delivery, monkeypatch, status):
    from pal.foundation.background_inbox import BackgroundInbox
    from pal.plugins_builtin.bunshin.native_events import ADVANCED, EMPTY, RETRY, UNCERTAIN, NativeTaskEvents

    store, event, payload = delivery
    owner = BunshinManagerProvider(tmp_path, native_model_service=True, exclusive_attachment=True)
    inbox = BackgroundInbox(tmp_path)
    inbox.publish(payload["workflow_id"], {"result_text": "private result"}, delivery_status=status)
    packet = {**event, "frozen_delivery_binding": {
        "channel_id": "local", "channel_kind": "socket", "control_scope_key": "opaque",
        "reply_target": {"session_id": "one"},
    }, "payload": {
        "summary": "private result", "background_handoff": True, "channel_delivery_requested": status == "pending",
        "resolved_interactions": [{"interaction_kind": "bunshin_clarification", "interaction_id": "old-card"}],
    }}
    attempts = []

    def request(method, params):
        key = params["delivery_id"]
        if method == "list_task_delivery_parts":
            return {"parts": store.delivered_task_delivery_parts(key)}
        assert method == "mark_task_delivery_uncertain"
        attempts.append(key)
        if len(attempts) == 1:
            raise TimeoutError("Manager receipt lost")
        return {"settled": store.mark_task_delivery_uncertain(key)}

    monkeypatch.setattr(owner.client, "request_sync", request)
    events = NativeTaskEvents(owner)
    try:
        owner._buffer_event(packet)
        claim, identity, content, *_ = events.take()
        assert identity == payload["delivery_id"] and content[0] == "resolve"
        if status != "pending":
            assert "private result" not in content[1]
        assert events.settle(claim, UNCERTAIN) == RETRY
        first = inbox.pending()[0]["delivery_status"]
        assert events.take() == ADVANCED and events.take() == EMPTY
        assert attempts == [identity, identity]
        assert not store.list_pending_task_deliveries()
        assert first == inbox.pending()[0]["delivery_status"] == ("unknown" if status == "pending" else status)
    finally:
        events.close()
