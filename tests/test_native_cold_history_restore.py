"""Cold record ownership, using a detached native table and inert messages."""
from __future__ import annotations

from copy import deepcopy

import pytest

from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, TextPartIR
from pal.llm.serde import message_to_payload
from pal.memory import runtime_state
from pal.memory.history_owner import native_history_owner_factory
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnStore
from tests.test_native_live_bridge import native_module
from tests.test_native_turn_table import table_factory


def message(identity, text, role=MessageRole.USER, **kwargs):
    return message_to_payload(LLMMessageIR(role, (TextPartIR(text),), message_id=identity, **kwargs))


def row(identity, *messages, state="settled", metadata=None):
    return {"turn_id": identity, "state": state, "revision": 7,
            "metadata": metadata or {}, "messages": list(messages)}


def test_native_cold_history_import_owns_full_candidate_without_constructing_l1(
    native_module, table_factory, monkeypatch,
):
    records = [
        row("seed", message("s", "Summary text", MessageRole.ASSISTANT, semantic_kind="runtime_context_summary")),
        row("tracked", message("u", "hello"), message("a", "draft", MessageRole.ASSISTANT, state=MessageState.IN_PROGRESS),
            state="active", metadata={"conversation_tracking": True}),
        row("other", message("u2", "世界")),
    ]
    payload = {"l1_turns": records, "context_epoch": 5,
               "history_root": {"incarnation": "original", "left_generation": 2,
                                "cut": {"turn_count": 1, "intra_messages": 0, "revision": 3, "cut_id": "cut"},
                                "abandoned_run": None}}
    legacy = MemoryService()
    legacy_port = MemoryRuntimeStatePort(legacy)
    legacy_port.install_prepared_state(legacy_port.prepare_restore_state(deepcopy(payload)))
    expected = legacy_port.snapshot_state()
    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)),
                            history_owner_factory=native_history_owner_factory(native_module))
    port = MemoryRuntimeStatePort(service)

    def refuse(*args):
        pytest.fail("native cold history materialized a Python L1 record")

    with monkeypatch.context() as patch:
        patch.setattr(runtime_state, "_turn_from_payload", refuse)
        patch.setattr(runtime_state, "L1TurnIR", refuse)
        patch.setattr(runtime_state, "_prepared_history_root", refuse)
        from pal.memory.native_turn_storage import NativeTurnTable
        patch.setattr(NativeTurnTable, "prepare_restored_root", refuse)
        prepared = port.prepare_restore_state(deepcopy(payload))
        assert not prepared.turns._records._views
        assert service.l1_store.turns is not prepared.turns
        port.install_prepared_state(prepared)
    assert port.snapshot_state() == expected
    assert service._conversation_turns == {"tracked"}
    assert service.l1_store.turns.summary_turn_id == "seed"
    assert service.l1_store.turns.continuity == legacy.l1_store.turns.continuity
    assert not service.l1_store.turns._records._views


def test_native_cold_record_refuses_entire_bad_inventory(native_module, table_factory):
    store = L1TurnStore(table_factory=table_factory)
    native = store._records._native
    import json
    good = row("one", message("a", "first"))
    bad = row("one", message("b", "another"))
    reply = native.prepare_cold_records((json.dumps(good), json.dumps(bad)), "")
    assert reply[0] != 0 and reply[2] == 0
    assert not reply[3] and not reply[4] and not any(reply[5:])
    assert not store.turns
    assert store.restore_cold_records([good]) == frozenset()
    assert store.turns[0].turn_id == "one"
    assert native.prepare_cold_records((json.dumps(bad),), "")[0] != 0


def test_native_candidate_refusal_keeps_live_history_without_portable_retry(table_factory, monkeypatch):
    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    service.l1_store.turns.restore_cold_records([row("saved", message("u", "retain"))])
    port = MemoryRuntimeStatePort(service)
    before = port.snapshot_state()

    def refuse(*args):
        pytest.fail("a native cold record refusal entered the portable converter")

    monkeypatch.setattr(runtime_state, "_turn_from_payload", refuse)
    candidate = {"l1_turns": [row("new", message("u", "new")), row("invalid", {"message_id": "x", "parts": {}})]}
    with pytest.raises(ValueError):
        port.prepare_restore_state(candidate)
    assert port.snapshot_state() == before


def test_missing_cold_record_contract_refuses_native_table_factory():
    from types import SimpleNamespace
    from pal.memory.native_turn_storage import native_turn_table_factory

    for version in (0, 1):
        old = SimpleNamespace(HISTORY_PAYLOAD_ENABLED=1, HISTORY_ROUND_ENABLED=1,
                              HISTORY_COLD_RECORD_ENABLED=version, HistoryTable=lambda _: None)
        with pytest.raises(RuntimeError, match="cold history record contract unavailable"):
            native_turn_table_factory(old)


@pytest.mark.parametrize("saved_cut", [False, True])
def test_cold_restore_prepares_cut_and_metadata_before_live_publication(
    native_module, table_factory, monkeypatch, saved_cut,
):
    from pal.memory.history_owner import NativeHistoryOwner, HistoryOwnerError, OwnerStatus

    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)),
                            history_owner_factory=native_history_owner_factory(native_module))
    service.l1_store.turns.restore_cold_records([row("old", message("old", "keep"))])
    old_root = service.history_root
    old_root.promote()
    old_table = service.l1_store.turns
    old_metadata = service.metadata_state
    service._conversation_times[("old", "old")] = "timestamp"
    port = MemoryRuntimeStatePort(service)
    before = deepcopy(port.snapshot_state())
    candidate = {
        "l1_turns": [row("new", message("new", "replace"))],
        "context_epoch": 19,
        "history_root": {"incarnation": "restored", "left_generation": 2, "abandoned_run": None,
                         "cut": {"turn_count": 1, "intra_messages": 0, "revision": 3, "cut_id": "saved"}}
        if saved_cut else None,
    }

    def refused(*args, **kwargs):
        raise HistoryOwnerError("prepare", OwnerStatus.INVALID)

    with monkeypatch.context() as patch:
        patch.setattr(NativeHistoryOwner, "prepare", refused)
        with pytest.raises(HistoryOwnerError):
            port.prepare_restore_state(deepcopy(candidate))
    assert service.history_root is old_root and service.l1_store.turns is old_table
    assert service.metadata_state is old_metadata
    assert service._conversation_times == {("old", "old"): "timestamp"}
    assert port.snapshot_state() == before

    prepared = port.prepare_restore_state(deepcopy(candidate))
    assert prepared.history_root.store is prepared.turns
    assert prepared.history_root.cut.turn_count == 1
    assert service.history_root is old_root and service.l1_store.turns is old_table

    def no_owner_call(*args, **kwargs):
        pytest.fail("publication entered a potentially refusing cut owner operation")

    with monkeypatch.context() as patch:
        patch.setattr(NativeHistoryOwner, "prepare", no_owner_call)
        patch.setattr(NativeHistoryOwner, "publish", no_owner_call)
        patch.setattr(NativeHistoryOwner, "read", no_owner_call)
        patch.setattr(runtime_state, "HistoryRoot", no_owner_call)
        port.install_prepared_state(prepared)
    assert service.history_root is prepared.history_root
    assert service.l1_store.turns is prepared.turns
    assert service.metadata_state is prepared.metadata_state
    assert service.context_epoch == 19
    assert service._conversation_times == {}
    if saved_cut:
        assert service.history_root.owner_state() == candidate["history_root"]


def test_joined_cold_snapshot_refusal_discards_exact_candidate(table_factory):
    import json

    store = L1TurnStore(table_factory=table_factory)
    native = store._records._native
    records = [row("left", message("left", "frozen")), row("right", message("right", "tail"))]
    payloads = tuple(json.dumps(item) for item in records)
    root = {"incarnation": "before", "left_generation": 7, "abandoned_run": None,
            "cut": {"turn_count": 3, "intra_messages": 0, "revision": 2, "cut_id": "saved"}}
    result, stamp = native.prepare_cold_snapshot(payloads, "", json.dumps(root))
    assert result[0] != 0 and result[2] == 0 and stamp is None
    assert not result[3] and not result[4] and not any(result[5:])
    assert not store.turns

    # The refusal retired the pending reservation: the same detached owner
    # can prepare a valid exact snapshot without restarting or clearing it.
    root["cut"]["turn_count"] = 1
    result, stamp = native.prepare_cold_snapshot(payloads, "", json.dumps(root))
    assert result[0] == 0 and result[2] > 0
    assert stamp == ("before", "saved", 1, 0, 2, 7)
    assert not store.turns
    assert native.publish(result[2])[0] == 0
    assert [turn.turn_id for turn in store.turns] == ["left", "right"]
