"""Detached memory checkpoint metadata; no generation or tool execution."""
from __future__ import annotations

from copy import deepcopy

import msgpack
import pytest

from pal.memory.native_checkpoint_metadata import MetadataCode, NativeMemoryCheckpointMetadata
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnStore

from tests.test_native_live_bridge import native_module
from tests.test_native_turn_table import table_factory


def record(**changes):
    return {
        "op_id": "\u3000op\u00a0", "status": " installed ", "epoch_before": 1,
        "epoch_after": 2, "source_stamp": " 中文\n", "successor_revision": 0,
        "summary_source_id": "summary", "successor_turn_id": "turn",
        "removed_turn_ids": ["a", "b"], "removed_result_refs": ["snapshot"],
        "cleanup_status": "pending", "created_at": "time",
        **changes,
    }


def facts(prepared):
    return prepared.context_epoch, prepared.compaction_receipts, prepared.background_handoff_ids


def test_native_memory_metadata_parity_and_legacy_defaults(native_module, table_factory, monkeypatch):
    native = NativeMemoryCheckpointMetadata(native_module)
    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    port = MemoryRuntimeStatePort(service, native_checkpoint_metadata=native)
    portable = MemoryRuntimeStatePort(MemoryService())
    payloads = [
        {},
        {"context_epoch": None, "compaction_receipts": None},
        {"context_epoch": 7, "background_handoff_ids": ["one", "two", "one"],
         "compaction_receipts": {"op": record(), "other": record(op_id="other", cleanup_status=None)}},
        {"context_epoch": 2**64 - 1, "compaction_receipts": {"op": record(epoch_after=2**64 - 1)}},
    ]
    legacy = record()
    for name in ("summary_source_id", "successor_turn_id", "cleanup_status", "created_at"):
        del legacy[name]
    payloads.append({"compaction_receipts": {"op": legacy}})
    expected = [facts(portable.prepare_restore_state(deepcopy(payload))) for payload in payloads]

    monkeypatch.setattr("pal.memory.runtime_state._portable_checkpoint_metadata",
                        lambda *args: pytest.fail("native metadata fell back to Python"))
    for payload, wanted in zip(payloads, expected):
        assert facts(port.prepare_restore_state(deepcopy(payload))) == wanted
    assert native.decode({"l1_turns": object(), "l2_entries": object()}).context_epoch == 0


@pytest.mark.parametrize("payload,diagnostic", [
    ({"unknown": 0}, "unknown fields"),
    ({"context_epoch": -1}, "context_epoch"),
    ({"context_epoch": True}, "context_epoch"),
    ({"context_epoch": 1.0}, "context_epoch"),
    ({"background_handoff_ids": [""]}, "background_handoff_ids"),
    ({"background_handoff_ids": {}}, "background_handoff_ids"),
    ({"compaction_receipts": []}, "compaction_receipts"),
    ({"compaction_receipts": {"op": []}}, "invalid compaction receipt"),
    ({"compaction_receipts": {"op": record(op_id="wrong")}}, "identity mismatch"),
    ({"compaction_receipts": {"op": record(extra=0)}}, "unknown fields"),
    ({"compaction_receipts": {"op": record(epoch_before=True)}}, "epoch_before"),
    ({"compaction_receipts": {"op": record(successor_revision=-1)}}, "successor_revision"),
    ({"compaction_receipts": {"op": record(removed_result_refs=[None])}}, "removed_result_refs"),
    ({"compaction_receipts": {"op": record(cleanup_status="bad")}}, "cleanup_status"),
    ({"compaction_receipts": {"op": record(status="\u3000")}}, "invalid compaction receipt"),
])
def test_native_memory_metadata_refuses_before_history_decode(native_module, table_factory, monkeypatch, payload, diagnostic):
    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    port = MemoryRuntimeStatePort(service, native_checkpoint_metadata=NativeMemoryCheckpointMetadata(native_module))
    monkeypatch.setattr("pal.memory.runtime_state._turn_from_payload",
                        lambda *args: pytest.fail("history decoded after metadata refusal"))
    with pytest.raises(ValueError, match=diagnostic):
        port.prepare_restore_state({"l1_turns": [{}], **payload})
    assert service.context_epoch == 0
    assert service.compaction_receipts == {}


def test_native_metadata_wire_errors_are_typed_and_empty(native_module):
    decode = native_module.decode_memory_checkpoint_metadata
    packed = msgpack.packb({"context_epoch": 7})
    assert decode(packed) == (MetadataCode.OK, "", 7, (), ())
    for invalid in (b"\xc1", packed[:-1], b"\x82" + packed[1:] + packed[1:]):
        assert decode(invalid) == (MetadataCode.INVALID_WIRE, "", 0, (), ())
    # No successful prefix of a refused receipt map crosses the boundary.
    malformed = msgpack.packb({"compaction_receipts": {"op": record(), "z": record(op_id="wrong")}})
    assert decode(malformed) == (MetadataCode.IDENTITY_MISMATCH, "", 0, (), ())


def test_retired_native_projection_restores_legacy_data_without_l2_objects(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.contracts import L2Entry
    from pal.memory.turn_ir import L1TurnIR, L1TurnState

    legacy = MemoryService()
    legacy.l1_store.turns.append(L1TurnIR(
        "dialogue", (LLMMessageIR(MessageRole.USER, (TextPartIR("preserve"),), message_id="u"),),
        L1TurnState.SETTLED))
    legacy.project_l3_entries([L2Entry("row", "case", "project", "old title", "old body",
                                      source_ref="case:7", payload={"nested": ["old"]})], touch=True)
    payload = MemoryRuntimeStatePort(legacy).snapshot_state()
    assert payload["l2_entries"] and payload["l2_heat"]
    assert MemoryRuntimeStatePort(legacy).prepare_restore_state(payload).entries

    native = NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=True)
    # Discarded historical content never crosses the Portal, only its
    # structural facts. The opaque objects would fail MessagePack encoding.
    assert native.decode({"l2_entries": [{"entry_id": "row", "summary": object(),
                                          "payload": {"ignored": object()}}]}).context_epoch == 0
    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)), l2_store=None)
    port = MemoryRuntimeStatePort(service, native_checkpoint_metadata=native)

    def forbidden(*args, **kwargs):
        pytest.fail("retired projection was reconstructed in Python")

    monkeypatch.setattr("pal.memory.runtime_state._portable_checkpoint_projection", forbidden)
    monkeypatch.setattr("pal.memory.runtime_state._entry_from_payload", forbidden)
    monkeypatch.setattr("pal.memory.runtime_state.HeatState", forbidden)
    prepared = port.prepare_restore_state({**payload, "role_recall_refs": {"row": "case:7"}})
    assert (prepared.entries, prepared.top_of_mind_refs, prepared.heat, prepared.role_refs) == ({}, (), {}, {})
    port.install_prepared_state(prepared)
    assert service.l1_store.turns.get("dialogue").messages[0].text == "preserve"
    saved = port.snapshot_state()
    assert "l1_turns" in saved
    assert not set(saved).intersection({"l2_entries", "l2_top_of_mind_refs", "l2_heat", "role_recall_refs"})


@pytest.mark.parametrize("field,bad", [
    ("l2_entries", [{"entry_id": "row"}, {"entry_id": "row"}]),
    ("l2_entries", [{"entry_id": ""}]),
    ("l2_entries", [{"entry_id": "row", "payload": ["bad"]}]),
    ("l2_entries", [None]),
    ("l2_top_of_mind_refs", ["missing"]),
    ("l2_top_of_mind_refs", ["row", "row"]),
    ("l2_heat", {"missing": {"heat_level": "HOT"}}),
    ("l2_heat", {"row": {"key": "other", "heat_level": "HOT"}}),
    ("l2_heat", {"row": {"heat_level": "invalid"}}),
    ("l2_heat", {"row": {"heat_level": "HOT", "hot_ttl": []}}),
    ("role_recall_refs", {"row": "other:7"}),
    ("role_recall_refs", None),
])
def test_retired_native_projection_refuses_invalid_legacy_records(native_module, table_factory, monkeypatch, field, bad):
    native = NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=True)
    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)), l2_store=None)
    port = MemoryRuntimeStatePort(service, native_checkpoint_metadata=native)
    monkeypatch.setattr("pal.memory.runtime_state._turn_from_payload",
                        lambda *args: pytest.fail("history decoded after legacy projection refusal"))
    payload = {"l1_turns": [{}], "l2_entries": [{"entry_id": "row"}], field: bad}
    with pytest.raises(ValueError, match=field):
        port.prepare_restore_state(payload)
    assert not service.l1_store.turns.turns


def test_retired_native_projection_cannot_bind_a_real_l2_or_role_owner(native_module):
    native = NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=True)
    for service in (MemoryService(), MemoryService(l2_store=None, role_recall_refs={})):
        with pytest.raises(ValueError, match="without L2 or a role ledger"):
            MemoryRuntimeStatePort(service, native_checkpoint_metadata=native)
