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
        from pal.memory import native_turn_storage
        from pal.memory.native_turn_storage import NativeTurnTable
        patch.setattr(native_turn_storage, "message_from_payload", refuse)
        patch.setattr(NativeTurnTable, "prepare_restored_root", refuse)
        # A version-3 normal cold owner consumes a packed value contract.
        original_call = NativeTurnTable.prepare_cold_records
        def packed_call(owner, *args, **kwargs):
            class OnlyPacked:
                def __getattr__(self, name):
                    if name in {"prepare_cold_snapshot", "prepare_cold_records"}:
                        refuse()
                    return getattr(binding, name)
            binding = owner._native
            owner._native = OnlyPacked()
            try:
                return original_call(owner, *args, **kwargs)
            finally:
                owner._native = binding
        patch.setattr(NativeTurnTable, "prepare_cold_records", packed_call)
        prepared = port.prepare_restore_state(deepcopy(payload))
        assert not prepared.turns._records._views
        assert service.l1_store.turns is not prepared.turns
        port.install_prepared_state(prepared)
    assert port.snapshot_state() == expected
    assert service._conversation_turns == (set() if service.l1_store.turns.conversation_stamps_owned else {"tracked"})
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

    for version in (0, 1, 2, 3, 4, 5, 6):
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


def test_packed_cold_record_uses_same_cut_and_preserves_order(table_factory):
    import json
    import msgpack

    records = [row("left", message("a", "中文", metadata={"z": 1, "a": [1.25, -7]})),
               row("right", message("b", "tail"))]
    root = {"incarnation": "before", "left_generation": 7, "abandoned_run": None,
            "cut": {"turn_count": 1, "intra_messages": 0, "revision": 2, "cut_id": "saved"}}
    text_store = L1TurnStore(table_factory=table_factory)
    packed_store = L1TurnStore(table_factory=table_factory)
    text_native = text_store._records._native
    packed_native = packed_store._records._native
    text, text_stamp = text_native.prepare_cold_snapshot(
        tuple(json.dumps(item, ensure_ascii=False) for item in records), "", json.dumps(root))
    packed, packed_stamp = packed_native.prepare_cold_snapshot_packed(
        msgpack.packb((records, root), use_bin_type=True), "")
    assert text[0] == packed[0] == 0
    assert text_stamp == packed_stamp == ("before", "saved", 1, 0, 2, 7)
    assert text[4:] == packed[4:]
    assert text_native.publish(text[2])[0] == packed_native.publish(packed[2])[0] == 0
    # The ordered owner payload, not just sorted object equality, matches.
    for record in records:
        a = text_store.get(record["turn_id"])
        b = packed_store.get(record["turn_id"])
        assert a is not None and b is not None
        assert json.dumps(message_to_payload(a.messages[0])) == json.dumps(message_to_payload(b.messages[0]))


@pytest.mark.parametrize("bad_wire", [
    b"", b"\xc1", b"\x92\x90\xc0\xc0",  # empty, invalid tag, trailing root
    b"\x92\x91\x82\xa1a\x01\xa1a\x02\xc0",  # duplicate map key
    b"\x92\x91\xa1\xff\xc0",  # invalid UTF-8
    b"\x92\x91\xc4\x01x\xc0",  # binary value
])
def test_packed_cold_refusal_leaves_fresh_candidate_retryable(table_factory, bad_wire):
    import msgpack

    store = L1TurnStore(table_factory=table_factory)
    native = store._records._native
    result, stamp = native.prepare_cold_snapshot_packed(bad_wire, "")
    assert result[0] != 0 and result[2] == 0 and stamp is None
    assert not result[3] and not result[4] and not any(result[5:])
    assert not store.turns
    valid = [row("left", message("a", "saved"))]
    result, stamp = native.prepare_cold_snapshot_packed(msgpack.packb((valid, None)), "")
    assert result[0] == 0 and stamp is None
    assert native.publish(result[2])[0] == 0
    assert [turn.turn_id for turn in store.turns] == ["left"]


def test_packed_cold_snapshot_refuses_nonfinite_and_bad_cut(table_factory):
    import msgpack

    store = L1TurnStore(table_factory=table_factory)
    native = store._records._native
    valid = [row("left", message("a", "saved"))]
    root = {"incarnation": "before", "left_generation": 7, "abandoned_run": None,
            "cut": {"turn_count": 2, "intra_messages": 0, "revision": 2, "cut_id": "saved"}}
    invalid = deepcopy(valid)
    invalid[0]["metadata"]["number"] = float("nan")
    for candidate, stamp_input in ((invalid, None), (valid, root)):
        result, stamp = native.prepare_cold_snapshot_packed(
            msgpack.packb((candidate, stamp_input), use_bin_type=True), "")
        assert result[0] != 0 and result[2] == 0 and stamp is None
        assert not result[3] and not result[4] and not any(result[5:])
        assert not store.turns
    root["cut"]["turn_count"] = 1
    result, stamp = native.prepare_cold_snapshot_packed(msgpack.packb((valid, root)), "")
    assert result[0] == 0 and stamp == ("before", "saved", 1, 0, 2, 7)
    assert native.publish(result[2])[0] == 0


def test_packed_cold_input_cannot_enter_foreign_owner(table_factory):
    from concurrent.futures import ThreadPoolExecutor
    from pal.memory.native_turn_storage import TableCode

    store = L1TurnStore(table_factory=table_factory)
    native = store._records._native
    with ThreadPoolExecutor(max_workers=1) as pool:
        result, stamp = pool.submit(native.prepare_cold_snapshot_packed, b"\xc1", "").result()
    assert result[0] == TableCode.WRONG_OWNER and stamp is None
    assert not store.turns


def test_packed_cold_facade_accepts_explicit_frozen_value_containers(table_factory):
    from types import MappingProxyType

    store = L1TurnStore(table_factory=table_factory)
    saved = row("frozen", message("a", "saved"))
    saved["metadata"] = MappingProxyType({"labels": frozenset(("one",)), "nested": MappingProxyType({"x": 7})})
    assert store.restore_cold_records([MappingProxyType(saved)]) == frozenset()
    restored = store.get("frozen")
    assert restored is not None
    assert restored.metadata["labels"] == ("one",)
    assert restored.metadata["nested"]["x"] == 7


def test_detached_recovery_uses_the_same_candidate_and_preserves_live_state(native_module, table_factory, monkeypatch):
    import msgpack
    from pal.memory.persistence.contracts import NativeRecoveryHistory
    from pal.memory.native_turn_storage import NativeTurnTable
    from pal.memory.turn_storage import L1TurnProtocolError

    records = [
        row("seed", message("summary", "old context", MessageRole.ASSISTANT, semantic_kind="runtime_context_summary")),
        row("tracked", message("u", "frozen"), message("draft", "unfinished", MessageRole.ASSISTANT,
            state=MessageState.IN_PROGRESS), state="active", metadata={"conversation_tracking": True}),
        row("tail", message("u2", "right")),
    ]
    root = {"incarnation": "saved", "left_generation": 2, "abandoned_run": None,
            "cut": {"turn_count": 1, "intra_messages": 0, "revision": 3, "cut_id": "cut"}}
    shell = {"history_root": root, "context_epoch": 7}
    portable = MemoryRuntimeStatePort(MemoryService())
    portable.install_prepared_state(portable.prepare_restore_state({**shell, "l1_turns": deepcopy(records)}))
    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)),
                            history_owner_factory=native_history_owner_factory(native_module))
    service.l1_store.turns.restore_cold_records([row("old", message("old", "keep"))])
    port = MemoryRuntimeStatePort(service)
    original = port.snapshot_state()

    history = NativeRecoveryHistory(msgpack.packb(records, use_bin_type=True), len(records), (),
                                    history_root=msgpack.packb(root, use_bin_type=True))
    shell = {"context_epoch": 7}
    with pytest.raises(L1TurnProtocolError, match="invalid native cold history receipt"):
        port.prepare_restore_detached_history(shell, NativeRecoveryHistory(history.records, 999, (), history_root=history.history_root))
    assert port.snapshot_state() == original

    def forbidden(*args, **kwargs):
        pytest.fail("detached recovery used the text or repacking facade")

    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "prepare_cold_records", forbidden)
        patch.setattr(NativeTurnTable, "_cold_root_value", forbidden)
        patch.setattr(runtime_state, "_turn_from_payload", forbidden)
        prepared = port.prepare_restore_detached_history(shell, history)
        assert not prepared.turns._records._views
        assert port.snapshot_state() == original
        port.install_prepared_state(prepared)
    assert port.snapshot_state() == portable.snapshot_state()
    assert service._conversation_turns == (set() if service.l1_store.turns.conversation_stamps_owned else {"tracked"})
    assert not service.l1_store.turns._records._views
    with pytest.raises(ValueError, match="duplicate payload"):
        port.prepare_restore_detached_history({**shell, "l1_turns": []}, history)
    with pytest.raises(ValueError, match="duplicate payload"):
        port.prepare_restore_detached_history({**shell, "history_root": root}, history)
    for invalid_root in (b"\xc1", b"\xc0", msgpack.packb({"cut": {}}, use_bin_type=True)):
        with pytest.raises(ValueError):
            port.prepare_restore_detached_history(shell, NativeRecoveryHistory(
                history.records, history.count, (), history_root=invalid_root))
    assert port.snapshot_state() == portable.snapshot_state()



def test_detached_memory_metadata_requires_exact_owner_and_refuses_duplicate_authority(native_module, table_factory, monkeypatch):
    import msgpack
    from pal.memory.metadata_state import NativeMemoryMetadataState
    from pal.memory.native_checkpoint_metadata import NativeMemoryCheckpointMetadata
    from pal.memory.persistence.contracts import NativeRecoveryHistory

    state = NativeMemoryMetadataState(native_module)
    state.epoch = 3
    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)),
                            history_owner_factory=native_history_owner_factory(native_module),
                            metadata_state=state, l2_store=None)
    codec = NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=True)
    port = MemoryRuntimeStatePort(service, native_checkpoint_metadata=codec)
    records = msgpack.packb([], use_bin_type=True)
    def detached(payload):
        return NativeRecoveryHistory(records, 0, (), msgpack.packb(payload, use_bin_type=True))

    def forbidden(*args, **kwargs):
        pytest.fail("detached restore rebuilt Python checkpoint metadata")

    monkeypatch.setattr(codec, "encode_header", forbidden)
    monkeypatch.setattr(codec, "decode", forbidden)
    with pytest.raises(ValueError, match="exact native memory metadata owner"):
        port.prepare_restore_detached_history({"context_epoch": 8}, detached({"context_epoch": 7}))
    with pytest.raises(ValueError, match="unknown fields"):
        port.prepare_restore_detached_history({}, detached({"foreign": True}))
    with pytest.raises(ValueError, match="retired projection l2_entries"):
        port.prepare_restore_detached_history({}, detached({"l2_entries": False}))
    for duplicate in ("l1_turns", "history_root"):
        with pytest.raises(ValueError, match="unknown fields"):
            port.prepare_restore_detached_history({}, detached({duplicate: None}))
    portable = MemoryRuntimeStatePort(MemoryService())
    with pytest.raises(ValueError, match="exact native memory metadata owner"):
        portable.prepare_restore_detached_history({}, detached({"context_epoch": 7}))
    assert service.metadata_state is state and state.epoch == 3
    candidate = port.prepare_restore_detached_history({}, detached({
        "context_epoch": 7, "background_handoff_ids": ["one", "one"], "compaction_receipts": {},
    }))
    assert candidate.context_epoch == 7 and candidate.background_handoff_ids == {"one"}
    assert service.metadata_state is state and state.epoch == 3
    port.install_prepared_state(candidate)
    assert service.context_epoch == 7


@pytest.mark.parametrize("valid", [True, False])
def test_native_summary_presentation_preserves_window_validation(native_module, table_factory, monkeypatch, valid):
    from pal.llm.ir import ReplayEnvelope, WireShape
    from pal.memory import native_turn_storage

    marker = {"version": 1, "origin": "0" * 64} if valid else {"version": 1}
    replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, "fixture", "model", {
        "_pal_compaction": marker,
        "output": [{"type": "compaction", "encrypted_content": "fixture"}],
    })
    seed = message_to_payload(LLMMessageIR(MessageRole.ASSISTANT, (), message_id="window",
        semantic_kind="runtime_context_summary", replay=replay))
    data = {"l1_turns": [row("seed", seed)], "context_epoch": 1}
    old = MemoryRuntimeStatePort(MemoryService())
    native = MemoryRuntimeStatePort(MemoryService(
        l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)),
        history_owner_factory=native_history_owner_factory(native_module)))
    if valid:
        old_view = old.prepare_restore_state(deepcopy(data)).turns.continuity
    else:
        with pytest.raises(ValueError):
            old.prepare_restore_state(deepcopy(data))
    def refuse(*args, **kwargs):
        pytest.fail("native window summary used the general message decoder")
    monkeypatch.setattr(native_turn_storage, "message_from_payload", refuse)
    if valid:
        summary = native.prepare_restore_state(deepcopy(data)).turns.continuity
        assert summary == old_view and summary.native_window == replay
    else:
        with pytest.raises(ValueError):
            native.prepare_restore_state(deepcopy(data))
