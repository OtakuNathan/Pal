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


@pytest.mark.parametrize("invalid", [None, False, 0, "", {}, {"turn": {}}, "turn"])
def test_invalid_history_container_refuses_without_replacing_current_history(
    native_module, table_factory, invalid,
):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.turn_ir import L1TurnIR, L1TurnState

    for service, codec in (
        (MemoryService(), None),
        (MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory))),
         NativeMemoryCheckpointMetadata(native_module)),
    ):
        service.l1_store.turns.append(L1TurnIR(
            "saved", (LLMMessageIR(MessageRole.USER, (TextPartIR("keep me"),), message_id="u"),),
            L1TurnState.SETTLED,
        ))
        port = MemoryRuntimeStatePort(service, native_checkpoint_metadata=codec)
        before = port.snapshot_state()
        with pytest.raises(ValueError, match="l1_turns must be a list"):
            port.prepare_restore_state({**before, "l1_turns": invalid})
        assert port.snapshot_state() == before
        # The old schema's omitted history and an explicit empty list are
        # different from a malformed present field.
        assert not port.prepare_restore_state({}).turns.turns
        assert not port.prepare_restore_state({"l1_turns": []}).turns.turns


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


@pytest.mark.parametrize("async_mode", [False, True])
@pytest.mark.parametrize("archive", [False, True])
def test_typed_memory_metadata_written_directly_on_journal_lane(native_module, table_factory, tmp_path, monkeypatch, async_mode, archive):
    import asyncio
    from types import SimpleNamespace
    from pal.core.runtime_state import RuntimeSnapshotCoordinator, RuntimeSnapshotIdentity
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.contracts import CompactionReceipt
    from pal.memory.turn_ir import L1TurnIR, L1TurnState
    from pal.memory.persistence.native_journal import NativeMappedJournalStore
    from pal.memory.persistence.contracts import NativeHistoryCapture, NativeCheckpointShell, NativeMemoryMetadataCapture
    from pal.memory.persistence.mapped_journal import MappedJournalStore
    from pal.memory.persistence.journal_wire import MappedJournalError

    from pal.memory.history_owner import native_history_owner_factory

    from pal.memory.metadata_state import NativeMemoryMetadataState

    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)), l2_store=None,
                            history_owner_factory=native_history_owner_factory(native_module),
                            metadata_state=NativeMemoryMetadataState(native_module))
    service.l1_store.turns.append(L1TurnIR(
        "history", (LLMMessageIR(MessageRole.USER, (TextPartIR("text"),), message_id="u"),), L1TurnState.SETTLED))
    service.history_root.owner_state()
    service.context_epoch = 7
    service.background_handoff_ids = {"z", "a", "中文"}
    service.compaction_receipts = {"op": CompactionReceipt(
        "op", "installed", 5, 7, "summary", "source", "successor", 2, ("old",), ("snapshot",), "pending", "time")}
    portable = MemoryRuntimeStatePort(service)
    codec = NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=True)
    port = MemoryRuntimeStatePort(service, native_checkpoint_metadata=codec)
    expected = portable.snapshot_state()
    assert port.snapshot_state() == expected
    registry = SimpleNamespace(modules={"memory": SimpleNamespace(runtime_state_port=port)})
    coordinator = RuntimeSnapshotCoordinator(registry)
    identity = RuntimeSnapshotIdentity("pal:resident", "pal:resident", "resident_compact", 1, 1, "spec")
    store = NativeMappedJournalStore(tmp_path, native_module, history_delta=True, async_mode=async_mode)

    def forbidden(*args, **kwargs):
        pytest.fail("native journal write materialized the Python memory metadata dictionary")
    monkeypatch.setattr(codec, "encode_payload", forbidden)
    monkeypatch.setattr("pal.memory.runtime_state._receipt_to_payload", forbidden)
    monkeypatch.setattr(service.history_root, "owner_state", forbidden)
    monkeypatch.setattr(service.history_root._owner, "read", forbidden)
    monkeypatch.setattr(NativeCheckpointShell, "portable_snapshot", forbidden)
    monkeypatch.setattr(RuntimeSnapshotIdentity, "to_dict", forbidden)
    from pal.memory.persistence import native_journal
    pack_scoped = native_journal._pack_native

    def scoped_only(value):
        assert "modules" not in value and "logical_coroutine_id" not in value
        return pack_scoped(value)

    monkeypatch.setattr(native_journal, "_pack_native", scoped_only)
    async def capture_once():
        with monkeypatch.context() as patch:
            patch.setattr(service.metadata_state, "snapshot", forbidden)
            patch.setattr(codec, "write_query", forbidden)
            if archive:
                shell, capture = await coordinator.snapshot_native_archive(identity, store.history_cursor)
                return shell, capture.history
            return await coordinator.snapshot_native_history(identity, store.history_cursor)
    async def save(shell, capture, *, rebase=False):
        assert isinstance(shell, NativeCheckpointShell)
        assert not isinstance(capture.storage_payload(), bytes)
        with monkeypatch.context() as patch:
            patch.setattr(NativeHistoryCapture, "read_payload", forbidden)
            if async_mode:
                return await store.save_history_async(shell, capture, rebase=rebase)
            return store.save_history(shell, capture, rebase=rebase)
    async def run():
        shell, capture = await capture_once()
        memory = shell.require_payload("memory")
        assert not set(memory).intersection({"context_epoch", "background_handoff_ids", "compaction_receipts", "history_root"})
        assert isinstance(capture.memory_metadata, NativeMemoryMetadataCapture)
        assert capture.history_incarnation == expected["history_root"]["incarnation"]
        # The previously captured pin stays immutable when the live owner
        # advances before its first physical journal write.
        service.context_epoch = 8
        service.background_handoff_ids.add("new")
        assert await save(shell, capture)
        assert MappedJournalStore(tmp_path, read_only=True).read()["modules"]["memory"]["payload"] == expected
        # A metadata-only change is persisted without materializing history.
        shell, capture = await capture_once()
        assert msgpack.unpackb(capture.read_payload(), raw=False)["changed"] == []
        assert await save(shell, capture)
        actual = MappedJournalStore(tmp_path, read_only=True).read()["modules"]["memory"]["payload"]
        assert actual == {**expected, "context_epoch": 8,
                          "background_handoff_ids": sorted(service.background_handoff_ids)}
        before = store.sequence
        shell, capture = await capture_once()
        assert not await save(shell, capture)
        assert store.sequence == before
        shell, capture = await capture_once()
        assert await save(shell, capture, rebase=True)
        assert store.sequence == before + 1
        assert MappedJournalStore(tmp_path, read_only=True).read()["modules"]["memory"]["payload"] == actual
        before = store.sequence
        for field, value in (("context_epoch", 99), ("history_root", actual["history_root"])):
            shell, capture = await capture_once()
            shell.require_payload("memory")[field] = value
            with pytest.raises(MappedJournalError, match="invalid"):
                await save(shell, capture)
            assert store.sequence == before
            assert MappedJournalStore(tmp_path, read_only=True).read()["modules"]["memory"]["payload"] == actual
    try:
        asyncio.run(run())
    finally:
        store.close()


def test_native_memory_metadata_writer_preserves_payload_values(native_module):
    from pal.memory.contracts import CompactionReceipt
    from pal.memory.runtime_state import _receipt_to_payload

    first = CompactionReceipt("z", "state", 2, 3, "", "stamp", "next", 0,
                              ("中文", "a\0b"), (), "pending", "time")
    second = CompactionReceipt("a", "state", 2, 3, "", "stamp", "next", 2**64 - 1, (), (), "ok", "")
    writer = NativeMemoryCheckpointMetadata(native_module)
    payload = writer.encode_payload(writer.write_query(7, ["z", "中文", "a"], [first, second]))
    assert payload == {"context_epoch": 7, "background_handoff_ids": sorted(["z", "中文", "a"]),
                       "compaction_receipts": {row.op_id: _receipt_to_payload(row) for row in (first, second)},
                       "history_root": None}
    root = (("inc", "cut", 3, 2, 8, 4), ("diagnostic", "running"))
    value = writer.encode_payload(writer.write_query(7, [], [], root))
    assert value["history_root"] == {"incarnation": "inc", "left_generation": 4,
                                     "cut": {"turn_count": 3, "intra_messages": 2, "revision": 8, "cut_id": "cut"},
                                     "abandoned_run": {"run_id": "diagnostic", "phase": "running"}}


@pytest.mark.parametrize("native_owner", [False, True])
def test_typed_root_checkpoint_keeps_lazy_root_unattached(native_module, table_factory, native_owner):
    from pal.memory.metadata_state import NativeMemoryMetadataState, PortableMemoryMetadataState
    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)),
                            metadata_state=NativeMemoryMetadataState(native_module) if native_owner else PortableMemoryMetadataState())
    codec = NativeMemoryCheckpointMetadata(native_module)
    port = MemoryRuntimeStatePort(service, native_checkpoint_metadata=codec)
    shell, capture = port.snapshot_native_history((0, ()))
    assert service._history_root is None and "history_root" not in shell
    assert capture.memory_metadata is not None and capture.history_incarnation is None
    assert port.snapshot_state()["history_root"] is None
    assert service._history_root is None
