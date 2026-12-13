from __future__ import annotations

import asyncio

import pytest

from tests.legacy_host.native_bridge import NativeResidentBridge
from tests.legacy_host.native_effect_values import ReceiptKind, effect_receipt, fault_receipt
from tests.test_native_live_bridge import AsyncOwner, native_module, until  # noqa: F401


@pytest.mark.parametrize("operation,value,kind", [
    ("open", {"point": "saved"}, ReceiptKind.POINT),
    ("open_background", {"point": "degraded"}, ReceiptKind.POINT),
    ("preflight", {"advice": "prepared"}, ReceiptKind.PREPARED),
    ("preflight", {"advice": "needs_compaction", "target_input_budget": 1, "reserved_output_tokens": 2}, ReceiptKind.NEEDS_COMPACTION),
    ("preflight", {"advice": "terminal_failure", "text": "2"}, ReceiptKind.TERMINAL_FAILURE),
    ("interject", {"acknowledged_prefix": 1}, ReceiptKind.MERGED),
    ("generate", {"draft": "1"}, ReceiptKind.DRAFT),
    ("generate", {"failure_text": "2"}, ReceiptKind.TERMINAL_FAILURE),
    ("generate", {"advice": "needs_compaction", "target_input_budget": 1, "reserved_output_tokens": 2}, ReceiptKind.NEEDS_COMPACTION),
    ("compact", {"kind": "installed"}, ReceiptKind.COMPACTION_INSTALLED),
    ("compact", {"kind": "refused", "text": "2"}, ReceiptKind.COMPACTION_REFUSED),
    ("accept", {"kind": "answer", "text": "2"}, ReceiptKind.ANSWER),
    ("accept", {"kind": "batch", "batch": "2", "calls": ["a", "b"], "mid_text": None}, ReceiptKind.BATCH),
    ("invoke", {"call_id": "a", "tool_ok": False, "stop_after_batch": True}, ReceiptKind.RECORDED_RESULT),
    ("seal_round", {"point": "not_required"}, ReceiptKind.POINT),
    ("present_update", {"presented": True}, ReceiptKind.PRESENTED),
    ("reply", {"reply_id": "accepted"}, ReceiptKind.OUTBOX),
    ("reply", {"stream_update_id": "accepted"}, ReceiptKind.STREAM),
    ("reply", {"delivery_rejected": "rejected"}, ReceiptKind.DELIVERY_REJECTED),
])
def test_each_effect_receipt_uses_a_distinct_variant(operation, value, kind):
    receipt = effect_receipt(operation, {"status": "ok", **value})
    assert receipt[0] == kind


@pytest.mark.parametrize("fields", [
    {"kind": "native_batch", "response_pin": None},
    {"kind": "native_batch", "response_pin": object(), "calls": ["a"]},
    {"kind": "batch", "response_pin": object(), "calls": ["a"]},
])
def test_batch_receipt_does_not_accept_mixed_or_untyped_authority(fields):
    with pytest.raises(ValueError):
        effect_receipt("accept", {"status": "ok", "batch": "1", "mid_text": None, **fields})


def test_close_and_fault_preserve_independent_extent():
    closed = effect_receipt("close_turn", {"status": "close", "memory": "pending", "checkpoint": "not_attempted",
        "diagnostic": {"kind": "closure_pending", "diagnostic": "retry cleanup"}})
    assert closed == (ReceiptKind.CLOSE, (1, 0, (6, "retry cleanup")))
    assert fault_receipt("transport", "uncertain", "unknown") == (ReceiptKind.FAULT, (7, 2, "unknown"))
    for terminal in ({"status": "ok", "draft": "0"}, {"status": "ok", "draft": "1", "failure_text": "2"},
                     {"status": "ok", "advice": "needs_compaction", "target_input_budget": True, "reserved_output_tokens": 1}):
        with pytest.raises(ValueError):
            effect_receipt("generate", terminal)


def test_native_effect_mailbox_never_serializes_json(native_module, monkeypatch):
    if not getattr(native_module, "EFFECT_VALUES_ENABLED", False):
        pytest.skip("typed native terminal contract required")
    if not getattr(native_module, "NOTICE_VALUES_ENABLED", False):
        pytest.skip("typed native mailbox contract required")
    import tests.legacy_host.native_bridge as bridge_module
    old = bridge_module.json.dumps
    old_loads = bridge_module.json.loads

    def no_notice_json(value, *args, **kwargs):
        if isinstance(value, str) and value.startswith("["):
            pytest.fail("ordinary native effect mailbox parsed JSON")
        return old_loads(value, *args, **kwargs)

    monkeypatch.setattr(bridge_module.json, "loads", no_notice_json)
    def no_terminal_json(value, *args, **kwargs):
        if isinstance(value, dict) and value.get("status") in {"ok", "close", "fault"}:
            pytest.fail("ordinary native effect terminal serialized JSON")
        return old(value, *args, **kwargs)
    monkeypatch.setattr(bridge_module.json, "dumps", no_terminal_json)

    async def run():
        owner = AsyncOwner()
        bridge = NativeResidentBridge(owner)
        assert bridge._typed_effects and bridge._typed_notices
        try:
            assert bridge.post_user("t", "hello", "binding") == "queued"
            await until(bridge, lambda snapshot: snapshot["phase"] == "idle" and bool(owner.operations))
            assert [operation for operation, _ in owner.operations] == ["open", "preflight", "generate", "accept", "seal_round", "reply", "close_turn"]
        finally:
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
    asyncio.run(run())


def test_native_owner_mailbox_never_serializes_json(native_module, monkeypatch):
    if not getattr(native_module, "OWNER_VALUES_ENABLED", False):
        pytest.skip("typed native owner receipt required")
    from tests.legacy_host.native_event_owner import OwnerEventBatch, OwnerEventReference, OwnerDispatchResult
    import tests.legacy_host.native_bridge as bridge_module

    old = bridge_module.json.dumps
    def no_terminal_json(value, *args, **kwargs):
        if isinstance(value, dict) and value.get("status") in {"ok", "close", "fault"}:
            pytest.fail("ordinary native owner terminal serialized JSON")
        return old(value, *args, **kwargs)
    monkeypatch.setattr(bridge_module.json, "dumps", no_terminal_json)
    monkeypatch.setattr(NativeResidentBridge, "_batch", staticmethod(lambda *_: pytest.fail("owner result rebuilt as a mapping")))

    async def run():
        class Owner:
            dispatched = asyncio.Event()
            scanned = False
            def scan(self, capacity):
                if self.scanned:
                    return OwnerEventBatch((), False)
                self.scanned = True
                assert capacity > 0
                return OwnerEventBatch((OwnerEventReference("1", "ordinary"),), False)
            async def dispatch(self, reference, capacity):
                assert reference == "1"
                self.dispatched.set()
                return OwnerDispatchResult("settled", OwnerEventBatch((), False))
            def discard(self, reference):
                pytest.fail(f"unexpected event discard {reference}")
            def release_unadmitted(self):
                return 0

        owner = Owner()
        bridge = NativeResidentBridge(AsyncOwner(), event_owner=owner)
        assert bridge._typed_owner
        scope = bridge.open_timer_scope()
        fired = asyncio.Event()
        try:
            assert bridge.notify_sources()
            await asyncio.wait_for(owner.dispatched.wait(), 5)
            async def callback():
                fired.set()
            scope.schedule(0, callback)
            await asyncio.wait_for(fired.wait(), 5)
            await until(bridge, lambda snapshot: not snapshot["owner_work_active"])
        finally:
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
    asyncio.run(run())


def test_receipt_text_and_fault_diagnostics_are_portal_utf8():
    with pytest.raises(ValueError):
        effect_receipt("reply", {"status": "ok", "reply_id": "\udcff"})
    assert fault_receipt("schema", "uncertain", "invalid \udcff") == (
        ReceiptKind.FAULT, (0, 2, "invalid \\udcff"))
    assert effect_receipt("reply", {"status": "ok", "reply_id": "你好"}) == (
        ReceiptKind.OUTBOX, ("你好",))


def test_invalid_receipt_is_one_uncertain_fault_not_an_effect_replay(native_module):
    if not getattr(native_module, "EFFECT_VALUES_ENABLED", False):
        pytest.skip("typed native terminal contract required")

    async def run():
        class InvalidOwner(AsyncOwner):
            async def execute_effect(self, operation, args):
                if operation == "generate":
                    self.operations.append((operation, args))
                    return {"status": "ok", "draft": "0"}
                return await super().execute_effect(operation, args)

        owner = InvalidOwner()
        bridge = NativeResidentBridge(owner)
        try:
            assert bridge.post_user("t", "hello", "binding") == "queued"
            await until(bridge, lambda snapshot: snapshot["phase"] == "idle" and bool(owner.operations))
            assert [op for op, _ in owner.operations] == ["open", "preflight", "generate", "close_turn"]
            assert owner.operations[-1][1][-2:] == ["aborted", "fault:schema:generate"]
        finally:
            report = await asyncio.wait_for(bridge.close(), 5)
        assert not report["clean"]
        assert [(fault["kind"], fault["extent"]) for fault in report["unresolved"]] == [("schema", "uncertain")]
    asyncio.run(run())


def test_invalid_native_batch_capsule_settles_as_one_uncertain_fault(native_module, monkeypatch):
    if not getattr(native_module, "NATIVE_BATCH_PIN_ENABLED", False):
        pytest.skip("native accepted batch pin required")
    import tests.legacy_host.native_bridge as bridge_module

    original = bridge_module.effect_receipt
    def malformed(operation, terminal):
        if operation == "accept":
            # Exercise the native converter independently of the checked
            # Python receipt factory. No arbitrary object is a native pin.
            return (int(ReceiptKind.NATIVE_BATCH), (90, object(), 0))
        return original(operation, terminal)
    monkeypatch.setattr(bridge_module, "effect_receipt", malformed)

    async def run():
        owner = AsyncOwner()
        owner.use_tools = True
        bridge = NativeResidentBridge(owner)
        try:
            assert bridge.post_user("t", "hello", "binding") == "queued"
            await until(bridge, lambda snapshot: snapshot["phase"] == "idle" and bool(owner.operations))
            assert [op for op, _ in owner.operations] == ["open", "preflight", "generate", "accept", "close_turn"]
            assert owner.operations[-1][1][-2:] == ["aborted", "fault:schema:accept"]
        finally:
            report = await asyncio.wait_for(bridge.close(), 5)
        assert not report["clean"]
        assert [(f["kind"], f["extent"]) for f in report["unresolved"]] == [("schema", "uncertain")]
    asyncio.run(run())


def test_native_typed_and_legacy_turn_mailbox_observable_parity(native_module):
    if not getattr(native_module, "NOTICE_VALUES_ENABLED", False):
        pytest.skip("typed native mailbox required")

    async def run(typed):
        owner = AsyncOwner()
        owner.use_tools = True
        transport = None if typed else native_module.LiveSession(64, 128, False, True)
        bridge = NativeResidentBridge(owner, transport=transport)
        try:
            assert bridge.post_user("same", "你好\x00\n🌱", "binding") == "queued"
            await until(bridge, lambda snapshot: snapshot["phase"] == "idle" and bool(owner.operations))
            return owner.operations
        finally:
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]

    assert asyncio.run(run(True)) == asyncio.run(run(False))


def test_registered_user_preserves_exact_identity_and_empty_inline_text(native_module):
    if not getattr(native_module, "REGISTERED_USER_INPUT_ENABLED", False):
        pytest.skip("requires registered native ingress")

    async def run(typed):
        owner = AsyncOwner()
        owner.generate_release.clear()
        transport = None if typed else native_module.LiveSession(64, 128, False, True)
        bridge = NativeResidentBridge(owner, transport=transport)
        try:
            port = bridge.transport
            for invalid in ("", "0", "+1", "01", " 1", "1\x00", str(2**64)):
                assert port.post_user_reference("bad", invalid) == "invalid"
            assert port.post_user_reference("", "1") == "invalid"
            assert port.post_user_reference("first", str(2**64 - 1)) == "queued"
            await asyncio.wait_for(owner.generating.wait(), 5)
            assert port.post_user_reference("first", "2") == "duplicate"
            assert bridge.post_user("second", "", "inline") == "queued"
            owner.generate_release.set()
            await until(bridge, lambda v: v["phase"] == "idle" and v["pending_users"] == 0)
            opened = [args[3:] for operation, args in owner.operations if operation == "open"]
            assert opened == [["first", None, str(2**64 - 1)], ["second", "", "inline"]]
            return owner.operations
        finally:
            owner.generate_release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]

    assert asyncio.run(run(True)) == asyncio.run(run(False))
