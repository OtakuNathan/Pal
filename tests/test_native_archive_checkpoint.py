"""Capture the full checkpoint and visible archive facts from the same L1 owner."""
from __future__ import annotations

import asyncio
from types import SimpleNamespace

import pytest
import msgpack

from pal.core.runtime_state import RuntimeSnapshotCoordinator, RuntimeSnapshotIdentity
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.memory.native_turn_storage import NativeTurnTable
from pal.memory.persistence.archive import HistoryArchiveStore
from pal.memory.persistence.contracts import NativeArchiveRows
from pal.memory.persistence.conversation import (
    ConversationTextJournal, finalize_native_archive_rows, records_from_memory_payload,
)
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore

from tests.test_native_live_bridge import native_module
from tests.test_native_turn_table import table_factory
from tests.test_resident_history import app, begin


def _memory(table_factory, *, malformed=False):
    source = L1TurnIR(
        "turn",
        (LLMMessageIR(MessageRole.USER, (TextPartIR("中文\nAuthorization: Bearer secret-value"),),
                      message_id="user", semantic_kind="user_request"),
         LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("visible"),), message_id="answer")),
        L1TurnState.SETTLED,
        metadata={"conversation_replies": {"bad": True} if malformed else []},
    )
    store = L1TurnStore((source,), table_factory=table_factory)
    return MemoryService(l1_store=InMemoryL1Store(store))


def test_native_archive_capture_is_bound_to_complete_snapshot_without_ir(
    native_module, table_factory, monkeypatch, tmp_path,
):
    assert native_module.HISTORY_ARCHIVE_CHECKPOINT_ENABLED == 7
    memory = _memory(table_factory)
    memory.l1_store.turns.append(L1TurnIR(
        "summary-turn", (LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("private summary"),),
                                      message_id="summary", semantic_kind="runtime_context_summary",
                                      metadata={"schema": "pal.compaction.continuity.v1", "kind": "pal",
                                                "conversation_history": {"compact_op_id": "operation"}}),),
        L1TurnState.SETTLED))
    memory.history_root.owner_state()
    port = MemoryRuntimeStatePort(memory)
    expected_payload = port.snapshot_state()
    expected_rows = records_from_memory_payload(expected_payload)
    registry = SimpleNamespace(modules={"memory": SimpleNamespace(runtime_state_port=port)})
    coordinator = RuntimeSnapshotCoordinator(registry)
    identity = RuntimeSnapshotIdentity("pal:resident", "pal:resident", "resident_compact", 1, 1, "spec")

    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "get", lambda *args: pytest.fail("archive re-read native history"))
        patch.setattr("pal.memory.runtime_state.message_to_payload",
                      lambda *args: pytest.fail("archive materialized Python IR"))
        snapshot, archive = asyncio.run(coordinator.snapshot_archive(identity))
    assert snapshot["modules"]["memory"]["payload"] == expected_payload
    assert archive is not None
    rows = finalize_native_archive_rows(archive.require_rows())
    assert rows == expected_rows
    assert "secret-value" not in repr(rows)
    assert archive.require_compact_ids() == frozenset({"operation"})
    from pal.memory.persistence.native_archive_plan import NativeArchivePlanner
    writer = HistoryArchiveStore(tmp_path, ConversationTextJournal(tmp_path), planner=NativeArchivePlanner(native_module))
    # The captured facts, not a second read/reconstitution of L1, supply
    # both the live keys and the source's compact receipt identities.
    monkeypatch.setattr("pal.memory.persistence.archive.records_from_memory_payload",
                        lambda *args: pytest.fail("reconciliation materialized payload"))
    payload = snapshot["modules"]["memory"]["payload"]
    incarnation = payload["history_root"]["incarnation"]
    archived = {"type": "message", "message_id": "retired-message", "turn_id": "retired",
                "timestamp": "2000-01-01T12:00:00+00:00", "role": "user", "origin": "user",
                "text": "archived visible text", "redacted": False,
                "conversation_id": incarnation, "archive_op_id": "operation"}
    writer.stage({"operation_id": "operation", "kind": "compact", "source_incarnation": incarnation,
                  "timezone": str(writer.writer.timezone), "records": [archived]})
    payload["l1_turns"] = object()
    writer.reconcile(snapshot, live_rows=rows, compact_ids=archive.require_compact_ids())
    assert writer.pending_count() == 0
    assert writer.writer.contains_rows([archived])


def test_archive_projection_refusal_retains_complete_checkpoint(
    native_module, table_factory,
):
    assert native_module.HISTORY_ARCHIVE_CHECKPOINT_ENABLED
    port = MemoryRuntimeStatePort(_memory(table_factory, malformed=True))
    expected = port.snapshot_state()
    payload, archive = port.snapshot_archive_state()
    assert payload == expected
    assert archive is not None
    with pytest.raises(ValueError, match="invalid conversation reply ledger"):
        archive.require_rows()


@pytest.mark.parametrize("history", [None, [], {"compact_op_id": []}])
@pytest.mark.parametrize("classified", [False, True])
def test_malformed_summary_index_does_not_refuse_complete_checkpoint(table_factory, history, classified):
    memory = _memory(table_factory)
    memory.l1_store.turns.append(L1TurnIR(
        "summary-turn", (LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("summary text"),),
                                     message_id="summary", semantic_kind="runtime_context_summary",
                                     metadata={"conversation_history": history, **(
                                         {"schema": "pal.compaction.continuity.v1", "kind": "pal"} if classified else {})}),),
        L1TurnState.SETTLED))
    port = MemoryRuntimeStatePort(memory)
    expected = port.snapshot_state()
    payload, archive = port.snapshot_archive_state()
    assert payload == expected
    assert archive is not None
    with pytest.raises(ValueError, match="invalid archive summary reference"):
        archive.require_compact_ids()
    with pytest.raises(ValueError, match="invalid archive summary reference"):
        archive.require_rows()


@pytest.mark.parametrize("version", [0, 1, 2, 3, 4, 5, 6])
def test_archive_capture_contract_refuses_old_receipt_at_binding(version):
    from pal.memory.native_turn_storage import native_turn_table_factory
    module = SimpleNamespace(HISTORY_PAYLOAD_ENABLED=1, HISTORY_ROUND_ENABLED=1, HISTORY_COLD_RECORD_ENABLED=5, HistoryTable=lambda *_: None,
                             HISTORY_ARCHIVE_CHECKPOINT_ENABLED=version)
    with pytest.raises(RuntimeError, match="unsupported native archive checkpoint receipt version"):
        native_turn_table_factory(module)


@pytest.mark.parametrize("version", [0, 1])
def test_frozen_archive_contract_refuses_unmasked_receipt_at_binding(version):
    from pal.memory.native_turn_storage import native_turn_table_factory
    module = SimpleNamespace(HISTORY_PAYLOAD_ENABLED=1, HISTORY_ROUND_ENABLED=1, HISTORY_COLD_RECORD_ENABLED=5, HistoryTable=lambda *_: None,
                             HISTORY_ARCHIVE_CHECKPOINT_ENABLED=7, HISTORY_FROZEN_ARCHIVE_ENABLED=version)
    with pytest.raises(RuntimeError, match="unsupported native frozen archive receipt version"):
        native_turn_table_factory(module)


def test_frozen_archive_preparation_contract_refuses_missing_native_stage_input():
    from pal.memory.native_turn_storage import native_turn_table_factory
    module = SimpleNamespace(HISTORY_PAYLOAD_ENABLED=1, HISTORY_ROUND_ENABLED=1, HISTORY_COLD_RECORD_ENABLED=5, HistoryTable=lambda *_: None,
                             HISTORY_ARCHIVE_CHECKPOINT_ENABLED=7, HISTORY_FROZEN_ARCHIVE_ENABLED=2,
                             HISTORY_ARCHIVE_REFERENCE_ENABLED=0)
    with pytest.raises(RuntimeError, match="native frozen archive preparation unavailable"):
        native_turn_table_factory(module)


@pytest.mark.parametrize("version", [0, 1, 2])
def test_reset_archive_contract_refuses_missing_native_preparation(version):
    from pal.memory.native_turn_storage import native_turn_table_factory
    module = SimpleNamespace(HISTORY_PAYLOAD_ENABLED=1, HISTORY_ROUND_ENABLED=1, HISTORY_COLD_RECORD_ENABLED=5, HistoryTable=lambda *_: None,
                             HISTORY_ARCHIVE_CHECKPOINT_ENABLED=7, HISTORY_FROZEN_ARCHIVE_ENABLED=2,
                             HISTORY_ARCHIVE_REFERENCE_ENABLED=1, HISTORY_RESET_ARCHIVE_ENABLED=version)
    with pytest.raises(RuntimeError, match="native reset archive preparation unavailable"):
        native_turn_table_factory(module)


def test_checkpoint_contract_refuses_missing_native_payload_pin():
    from pal.memory.native_turn_storage import native_turn_table_factory
    module = SimpleNamespace(HISTORY_PAYLOAD_ENABLED=1, HISTORY_ROUND_ENABLED=1, HISTORY_COLD_RECORD_ENABLED=5, HistoryTable=lambda *_: None,
                             HISTORY_ARCHIVE_CHECKPOINT_ENABLED=7, HISTORY_FROZEN_ARCHIVE_ENABLED=2,
                             HISTORY_ARCHIVE_REFERENCE_ENABLED=1, HISTORY_RESET_ARCHIVE_ENABLED=3,
                             HISTORY_CHECKPOINT_PIN_ENABLED=0)
    with pytest.raises(RuntimeError, match="native checkpoint payload pin unavailable"):
        native_turn_table_factory(module)


def test_archive_refusal_is_not_a_checkpoint_save_failure(tmp_path, monkeypatch):
    instance = app(tmp_path)
    begin(instance)
    original = instance.history._capture_archive

    async def refused(reason):
        snapshot, _ = await original(reason)
        return snapshot, NativeArchiveRows(10, "invalid archive facts", None)

    monkeypatch.setattr(instance.history, "_capture_archive", refused)
    assert asyncio.run(instance.history.checkpoint_async("compact"))
    assert instance.history.store.sequence == 1
    assert instance.history.status == "degraded"
    assert instance.history.archive_error == "ValueError: resident history archive failed"


@pytest.mark.parametrize("async_mode,native_outbox", [(False, False), (True, False), (True, True)])
@pytest.mark.parametrize("typed_metadata", [False, True])
def test_native_archive_save_uses_packed_capture_and_retains_journal_cursor(
    native_module, table_factory, tmp_path, monkeypatch, async_mode, typed_metadata, native_outbox,
):
    from pal.memory.persistence.native_archive_plan import NativeArchivePlanner
    from pal.memory.persistence.native_journal import NativeMappedJournalStore
    from pal.memory.persistence.mapped_journal import MappedJournalStore
    from pal.memory.persistence.owner import ResidentHistory
    from pal.shared.result_snapshot import ResultSnapshotRef

    memory = _memory(table_factory)
    reference = ResultSnapshotRef("fixture", "opaque-fixture-path", "digest", 1)
    memory.l1_store.turns.append(L1TurnIR(
        "data-turn", (LLMMessageIR(MessageRole.USER, (TextPartIR("persisted data"),),
                                   message_id="data", metadata={"result_snapshots": [reference.to_dict()]}),),
        L1TurnState.SETTLED))
    summary_metadata = {"schema": "pal.compaction.continuity.v1", "kind": "pal",
                        "summary": {"summary": "中文"}, "continuity": {"state": ["old"]},
                        "memory_candidates": None, "compaction_diagnostics": ["local diagnostic"],
                        "conversation_history": {"compact_op_id": "packed-op"}}
    memory.l1_store.turns.append(L1TurnIR(
        "summary-turn", (LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("summary"),),
                                     message_id="summary", semantic_kind="runtime_context_summary",
                                     metadata=summary_metadata),),
        L1TurnState.SETTLED))
    if typed_metadata:
        from pal.memory.history_owner import native_history_owner_factory
        memory.history_owner_factory = native_history_owner_factory(native_module)
    incarnation = memory.history_root.owner_state()["incarnation"]
    from pal.memory.native_checkpoint_metadata import NativeMemoryCheckpointMetadata
    codec = NativeMemoryCheckpointMetadata(native_module) if typed_metadata else None
    port = MemoryRuntimeStatePort(memory, native_checkpoint_metadata=codec)
    registry = SimpleNamespace(modules={"memory": SimpleNamespace(runtime_state_port=port)})
    coordinator = RuntimeSnapshotCoordinator(registry)
    expected_memory = port.snapshot_state()
    assert expected_memory["l1_turns"][-1]["messages"][0]["metadata"] == summary_metadata
    refs = []
    # The unchanged reference-protection interface consumes detached data;
    # no file authority or actual tool execution is involved in this fixture.
    snapshots = SimpleNamespace(new_owner=object,
                                own=lambda owner, values: refs.append(tuple(values)),
                                release=lambda owner: None)
    context = SimpleNamespace(require_port=lambda _: memory,
                              execution_runtime=SimpleNamespace(result_snapshots=snapshots))
    store = NativeMappedJournalStore(tmp_path, native_module, history_delta=True, async_mode=async_mode)
    range_writer = outbox = None
    if native_outbox:
        from pal.memory.persistence.native_archive_range import NativeArchiveBatchWriter
        from pal.memory.persistence.native_archive_outbox import NativeArchiveOutbox
        layout = tmp_path / "data/core/history-layout.json"
        layout.parent.mkdir(parents=True, exist_ok=True)
        layout.write_text('{"schema_version":1,"phase":"done"}')
        range_writer = NativeArchiveBatchWriter(tmp_path, native_module)
        outbox = NativeArchiveOutbox(tmp_path, native_module)
    owner = ResidentHistory(tmp_path, context, [], coordinator=coordinator, spec_hash=lambda: "spec",
                            journal_store=store, native_history_store=store,
                            native_async_store=store if async_mode else None,
                            archive_planner=NativeArchivePlanner(native_module),
                            archive_range_writer=range_writer, archive_outbox=outbox)
    from tests.test_native_archive_plan import batch
    staged = batch("packed-op", incarnation, ["archived-id"])
    owner.archives.stage(staged)

    def forbidden(*args, **kwargs):
        pytest.fail("native archive save materialized or re-encoded the complete Python snapshot")

    monkeypatch.setattr("pal.memory.runtime_state.unpack_complete_history", forbidden)
    monkeypatch.setattr("pal.memory.persistence.owner.snapshot_references", forbidden)
    monkeypatch.setattr("pal.memory.persistence.owner.finalize_native_archive_rows", forbidden)
    monkeypatch.setattr(owner, "_save_async", forbidden)
    if native_outbox:
        monkeypatch.setattr(owner.archives, "reconcile", forbidden)
        monkeypatch.setattr(outbox, "reconcile_current", forbidden)
        monkeypatch.setattr(asyncio, "to_thread", forbidden)
    from pal.memory.persistence.contracts import NativeCheckpointShell, RuntimeSnapshotIdentity
    monkeypatch.setattr(NativeCheckpointShell, "portable_snapshot", forbidden)
    monkeypatch.setattr(RuntimeSnapshotIdentity, "to_dict", forbidden)
    if typed_metadata:
        monkeypatch.setattr(memory.history_root, "owner_state", forbidden)
    calls = []
    original = NativeTurnTable.checkpoint_native
    archive_calls = []
    original_archive = NativeTurnTable.checkpoint_archive

    def delta(table, prior):
        capture = original(table, prior)
        calls.append((prior, len(msgpack.unpackb(capture.read_payload(), raw=False)["changed"])))
        return capture

    def archive_delta(table, prior, identities_only):
        assert identities_only
        capture = original_archive(table, prior, identities_only)
        assert capture is not None
        assert capture.archive.rows is None and capture.archive.index_mode
        packed = msgpack.unpackb(capture.history.read_payload(), raw=False)
        archive_calls.append((prior, len(packed["changed"]),
                              capture.archive.require_live_ids(),
                              capture.archive.index_projected, capture.archive.index_reused))
        return capture

    monkeypatch.setattr(NativeTurnTable, "checkpoint_native", delta)
    monkeypatch.setattr(NativeTurnTable, "checkpoint_archive", archive_delta)
    try:
        async def run():
            assert await owner.checkpoint_async("compact")
            assert owner.status == "saved"
            assert owner.archives.pending_count() == 0
            assert owner.text_store.contains_rows(staged["records"])
            cursor = store.history_cursor
            assert cursor[0] and cursor[1]
            assert MappedJournalStore(tmp_path, read_only=True).read()["modules"]["memory"]["payload"] == expected_memory
            # Add one new record after the first archive save. The next
            # archive receipt encodes only that record but has all rows.
            memory.l1_store.turns.append(L1TurnIR(
                "new-turn", (LLMMessageIR(MessageRole.USER, (TextPartIR("new data"),),
                                          message_id="new-message", semantic_kind="user_request"),),
                L1TurnState.SETTLED))
            assert await owner.checkpoint_async("archive_reconcile")
            updated = store.history_cursor
            assert updated != cursor
            assert await owner.checkpoint_async("archive_reconcile")
            assert store.history_cursor == updated
            assert await owner.checkpoint_async("round")
            assert archive_calls == [
                ((0, ()), 3, {"user", "answer"}, 3, 0),
                (cursor, 1, {"user", "answer", "new-message"}, 1, 3),
                (updated, 0, {"user", "answer", "new-message"}, 0, 4),
            ]
            assert calls == [(updated, 0)]
            assert refs and all(facts == (reference,) for facts in refs)
            persisted = MappedJournalStore(tmp_path, read_only=True).read()["modules"]["memory"]["payload"]
            assert persisted["l1_turns"][:-1] == expected_memory["l1_turns"]
            assert persisted["l1_turns"][-1]["turn_id"] == "new-turn"
        asyncio.run(run())
    finally:
        store.close()


def test_native_archive_error_still_saves_packed_recovery_point(native_module, table_factory, tmp_path, monkeypatch):
    from pal.memory.persistence.native_archive_plan import NativeArchivePlanner
    from pal.memory.persistence.native_journal import NativeMappedJournalStore
    from pal.memory.persistence.mapped_journal import MappedJournalStore
    from pal.memory.persistence.owner import ResidentHistory

    memory = _memory(table_factory, malformed=True)
    memory.history_root.owner_state()
    port = MemoryRuntimeStatePort(memory)
    expected = port.snapshot_state()
    coordinator = RuntimeSnapshotCoordinator(SimpleNamespace(modules={
        "memory": SimpleNamespace(runtime_state_port=port)}))
    snapshots = SimpleNamespace(new_owner=object, own=lambda owner, values: None, release=lambda owner: None)
    context = SimpleNamespace(require_port=lambda _: memory,
                              execution_runtime=SimpleNamespace(result_snapshots=snapshots))
    store = NativeMappedJournalStore(tmp_path, native_module, history_delta=True, async_mode=True)
    owner = ResidentHistory(tmp_path, context, [], coordinator=coordinator, spec_hash=lambda: "spec",
                            journal_store=store, native_history_store=store, native_async_store=store,
                            archive_planner=NativeArchivePlanner(native_module))
    monkeypatch.setattr("pal.memory.runtime_state.unpack_complete_history",
                        lambda *args: pytest.fail("refused archive materialized complete history"))
    monkeypatch.setattr("pal.memory.persistence.owner.snapshot_references",
                        lambda *args: pytest.fail("refused archive re-read references"))
    try:
        assert asyncio.run(owner.checkpoint_async("compact"))
        assert owner.status == "degraded"
        assert owner.archive_error == "ValueError: resident history archive failed"
        assert store.history_cursor[0] and store.sequence == 1
        assert MappedJournalStore(tmp_path, read_only=True).read()["modules"]["memory"]["payload"] == expected
    finally:
        store.close()


@pytest.mark.parametrize("second_stamp,missing_stamp,refuses", [(2, False, True), (2, True, False), ("b", False, False)])
def test_archive_identity_index_preserves_legacy_stamp_comparison_and_first_duplicate(
    table_factory, second_stamp, missing_stamp, refuses,
):
    first = L1TurnIR("first", (LLMMessageIR(MessageRole.USER, (TextPartIR("first body"),),
                                          message_id="first-user", semantic_kind="user_request",
                                          metadata={"conversation_timestamp": "a"}),),
                     L1TurnState.SETTLED, metadata={"conversation_replies": [
                         {"message_id": "duplicate", "source_message_id": "first-user",
                          "text": "first duplicate body", "timestamp": "a"}]})
    second = L1TurnIR("second", (LLMMessageIR(MessageRole.USER, (TextPartIR("second body"),),
                                           message_id="second-user", semantic_kind="user_request",
                                           metadata={"conversation_timestamp": None if missing_stamp else second_stamp}),),
                      L1TurnState.SETTLED, metadata={"conversation_replies": [
                          {"message_id": "duplicate", "source_message_id": "second-user",
                           "text": "second duplicate body", "timestamp": {"ignored after dedup": True}}]})
    store = L1TurnStore((first, second), table_factory=table_factory)
    full = store.capture_native_archive()
    assert full is not None
    raw_rows = full.archive.require_rows()
    assert [row["message_id"] for row in raw_rows] == ["first-user", "duplicate", "second-user"]
    assert raw_rows[1]["text"] == "first duplicate body"
    index = store.capture_native_archive(full.history.cursor, identities_only=True)
    assert index is not None and index.archive.rows is None and index.archive.index_mode
    assert index.archive.identity_rows == (
        ("first-user", "a"), ("duplicate", "a"), ("second-user", None if missing_stamp else second_stamp))
    assert not msgpack.unpackb(index.history.read_payload(), raw=False)["changed"]
    if refuses:
        with pytest.raises(TypeError):
            finalize_native_archive_rows(full.archive.require_rows())
        with pytest.raises(TypeError):
            index.archive.require_live_ids()
    else:
        assert index.archive.require_live_ids() == frozenset(
            row["message_id"] for row in finalize_native_archive_rows(full.archive.require_rows()))


def test_archive_identity_cache_invalidates_on_record_revision_and_stream_draft(table_factory):
    from dataclasses import replace
    from pal.llm.ir import MessageState

    store = _memory(table_factory).l1_store.turns
    old = store.get("turn")
    first = store.capture_native_archive(identities_only=True)
    assert first.archive.require_live_ids() == {"user", "answer"}
    assert (first.archive.index_projected, first.archive.index_reused) == (1, 0)
    assert not first.archive.index_cache_hit
    warm = store.capture_native_archive(first.history.cursor, identities_only=True)
    assert (warm.archive.index_projected, warm.archive.index_reused) == (0, 1)
    assert warm.archive.index_cache_hit

    # A new revision of the same identity must not inherit the old reply index.
    replacement = replace(old, revision=old.revision + 1, metadata={
        "conversation_tracking": True,
        "conversation_replies": [{"source_message_id": "answer", "message_id": "reply",
                                  "timestamp": None, "text": "delivered"}],
    })
    store.replace(replacement)
    replaced = store.capture_native_archive(warm.history.cursor, identities_only=True)
    assert replaced.archive.require_live_ids() == {"user", "reply"}
    assert (replaced.archive.index_projected, replaced.archive.index_reused) == (1, 0)
    assert not replaced.archive.index_cache_hit

    store.begin("active", user_message=LLMMessageIR(MessageRole.USER, (TextPartIR("next"),),
                                                    message_id="active-user", semantic_kind="user_request"))
    draft = LLMMessageIR(MessageRole.ASSISTANT, (), message_id="draft", state=MessageState.IN_PROGRESS)
    store.stream_assistant("active", draft)
    empty = store.capture_native_archive(replaced.history.cursor, identities_only=True)
    assert "draft" not in empty.archive.require_live_ids()
    assert (empty.archive.index_projected, empty.archive.index_reused) == (1, 1)
    store.stream_assistant("active", replace(draft, parts=(TextPartIR("visible draft"),)))
    changed = store.capture_native_archive(empty.history.cursor, identities_only=True)
    assert changed.archive.require_live_ids() == {"user", "reply", "active-user", "draft"}
    assert (changed.archive.index_projected, changed.archive.index_reused) == (1, 1)
    assert not changed.archive.index_cache_hit
    full = store.capture_native_archive()
    assert changed.archive.require_live_ids() == frozenset(
        row["message_id"] for row in finalize_native_archive_rows(full.archive.require_rows()))


def test_merged_archive_index_is_exact_and_independent_of_recovery_cursor(table_factory):
    store = _memory(table_factory).l1_store.turns
    first = store.capture_native_archive(identities_only=True)
    assert not first.archive.index_cache_hit
    full_rows = store.capture_native_archive()
    assert not full_rows.archive.index_cache_hit
    # A request for a full recovery record is not a change to the archive.
    full_recovery = store.capture_native_archive(identities_only=True)
    assert full_recovery.archive.index_cache_hit
    assert full_recovery.archive.identity_rows == first.archive.identity_rows
    assert full_recovery.archive.require_compact_ids() == first.archive.require_compact_ids()
    assert msgpack.unpackb(full_recovery.history.read_payload(), raw=False)["changed"]

    store.replace_all(())
    empty = store.capture_native_archive(first.history.cursor, identities_only=True)
    assert not empty.archive.index_cache_hit
    assert empty.archive.require_live_ids() == frozenset()
    assert empty.archive.require_compact_ids() == frozenset()
    warm = store.capture_native_archive(empty.history.cursor, identities_only=True)
    assert warm.archive.index_cache_hit
    assert (warm.archive.index_projected, warm.archive.index_reused) == (0, 0)


def test_merged_archive_index_does_not_retain_oversized_detached_index(table_factory):
    # One large passive message ID exceeds the extra merge-cache budget.
    identity = "user-" + "x" * (4 * 1024 * 1024)
    turn = L1TurnIR("large", (LLMMessageIR(MessageRole.USER, (TextPartIR("body"),),
                                         message_id=identity, semantic_kind="user_request"),),
                    L1TurnState.SETTLED)
    store = L1TurnStore((turn,), table_factory=table_factory)
    first = store.capture_native_archive(identities_only=True)
    warm = store.capture_native_archive(first.history.cursor, identities_only=True)
    assert not warm.archive.index_cache_hit
    assert (warm.archive.index_projected, warm.archive.index_reused) == (0, 1)
    assert warm.archive.require_live_ids() == {identity}


def test_merged_archive_index_refuses_changed_malformed_revision(table_factory):
    from dataclasses import replace

    store = _memory(table_factory).l1_store.turns
    first = store.capture_native_archive(identities_only=True)
    previous = store.get("turn")
    assert first.archive.require_live_ids() == {"user", "answer"}
    store.replace(replace(previous, revision=previous.revision + 1,
                          metadata={"conversation_replies": {"invalid": True}}))
    invalid = store.capture_native_archive(first.history.cursor, identities_only=True)
    assert not invalid.archive.index_cache_hit
    assert msgpack.unpackb(invalid.history.read_payload(), raw=False)["changed"]
    with pytest.raises(ValueError, match="invalid conversation reply ledger"):
        invalid.archive.require_live_ids()
    store.replace(replace(previous, revision=previous.revision + 2))
    valid = store.capture_native_archive(invalid.history.cursor, identities_only=True)
    assert not valid.archive.index_cache_hit
    assert valid.archive.require_live_ids() == first.archive.require_live_ids()
    assert store.capture_native_archive(valid.history.cursor, identities_only=True).archive.index_cache_hit


def test_redaction_refusal_preserves_recovery_and_no_partial_archive(table_factory):
    turn = L1TurnIR("redaction-fixture", (
        LLMMessageIR(MessageRole.USER, (TextPartIR("ordinary first row"),),
                     message_id="first", semantic_kind="user_request"),
        LLMMessageIR(MessageRole.USER, (TextPartIR('"\\ud800 password=fixture"'),),
                     message_id="refused", semantic_kind="user_request"),
    ), L1TurnState.SETTLED)
    store = L1TurnStore((turn,), table_factory=table_factory)
    captured = store.capture_native_archive()
    assert captured is not None
    assert captured.archive.code != 0 and captured.archive.rows is None
    with pytest.raises(ValueError, match="archive text redaction refused"):
        captured.archive.require_rows()
    assert msgpack.unpackb(captured.history.read_payload(), raw=False)["changed"]
    assert store.get("redaction-fixture") == turn


@pytest.mark.parametrize("undated", [False, True])
def test_native_archive_rows_have_canonical_order_before_python(table_factory, undated):
    stamps = ("b", "a", "a", None if undated else "c")
    turns = tuple(L1TurnIR(f"turn-{i}", (
        LLMMessageIR(MessageRole.USER, (TextPartIR(f"user text {i}"),),
                     message_id=f"message-{i}", semantic_kind="user_request",
                     metadata={"conversation_timestamp": stamp}),
    ), L1TurnState.SETTLED) for i, stamp in enumerate(stamps))
    store = L1TurnStore(turns, table_factory=table_factory)
    captured = store.capture_native_archive()
    assert captured is not None
    raw = captured.archive.require_rows()
    assert [row["message_id"] for row in raw] == (
        ["message-0", "message-1", "message-2", "message-3"] if undated
        else ["message-1", "message-2", "message-0", "message-3"]
    )
    from pal.memory.persistence.conversation import conversation_records
    assert raw == conversation_records(turns)


@pytest.mark.parametrize("async_mode", [False, True])
def test_native_reset_archive_stages_exact_capture_before_clearing_history(
    native_module, table_factory, tmp_path, monkeypatch, async_mode,
):
    import json
    from pal.memory.persistence.checkpoint import atomic_json
    from pal.memory.persistence.native_archive_outbox import NativeArchiveOutbox
    from pal.memory.persistence.native_archive_plan import NativeArchivePlanner
    from pal.memory.persistence.native_archive_range import NativeArchiveBatchWriter
    from pal.memory.persistence.native_journal import NativeMappedJournalStore
    from pal.memory.persistence.owner import ResidentHistory, snapshot_references
    from pal.memory.persistence.journal_wire import unpack_complete_history
    from pal.shared.result_snapshot import ResultSnapshotRef

    assert native_module.HISTORY_RESET_ARCHIVE_ENABLED == 3
    memory = _memory(table_factory)
    ref = ResultSnapshotRef("fixture-reference", "opaque-fixture-path", "digest", 1)
    memory.l1_store.turns.append(L1TurnIR("reference-turn", (
        LLMMessageIR(MessageRole.USER, (TextPartIR("another visible message"),),
                     message_id="reference-message", semantic_kind="user_request",
                     metadata={"result_snapshots": [ref.to_dict()]}),
    ), L1TurnState.SETTLED))
    memory.history_root.owner_state()
    port = MemoryRuntimeStatePort(memory)
    coordinator = RuntimeSnapshotCoordinator(SimpleNamespace(modules={"memory": SimpleNamespace(runtime_state_port=port)}))
    expected = port.snapshot_state()
    expected_rows = records_from_memory_payload(expected)
    incarnation = expected["history_root"]["incarnation"]
    owned = []
    references = SimpleNamespace(new_owner=object, own=lambda _, values: owned.append(tuple(values)), release=lambda *_: None)
    context = SimpleNamespace(require_port=lambda _: memory, execution_runtime=SimpleNamespace(result_snapshots=references))
    journal = NativeMappedJournalStore(tmp_path, native_module, async_mode=async_mode)
    outbox = NativeArchiveOutbox(tmp_path, native_module)
    atomic_json(tmp_path / "data/core/history-layout.json", {"schema_version": 1, "phase": "done"})
    owner = ResidentHistory(tmp_path, context, [], coordinator=coordinator, spec_hash=lambda: "spec",
                            journal_store=journal, native_async_store=journal if async_mode else None,
                            archive_planner=NativeArchivePlanner(native_module),
                            archive_range_writer=NativeArchiveBatchWriter(tmp_path, native_module), archive_outbox=outbox)
    def forbidden(*args, **kwargs):
        pytest.fail("native reset materialized or reconstructed searchable archive rows")

    try:
        with monkeypatch.context() as patch:
            patch.setattr(owner, "_capture_archive", forbidden)
            patch.setattr(owner.archives, "stage", forbidden)
            patch.setattr("pal.memory.persistence.owner.records_from_memory_payload", forbidden)
            patch.setattr("pal.memory.persistence.owner.finalize_native_archive_rows", forbidden)
            def only_empty_recovery(snapshot):
                if snapshot["modules"]["memory"]["payload"]["l1_turns"]:
                    pytest.fail("native reset re-read complete recovery references")
                return snapshot_references(snapshot)
            patch.setattr("pal.memory.persistence.owner.snapshot_references", only_empty_recovery)
            def only_empty_unpack(capture):
                if capture.cursor[1]:
                    pytest.fail("normal reset unpacked the old recovery L1")
                return unpack_complete_history(capture)
            patch.setattr("pal.memory.runtime_state.unpack_complete_history", only_empty_unpack)
            patch.setattr("pal.memory.persistence.owner.materialize_reset_recovery", forbidden)
            patch.setattr("pal.memory.persistence.contracts.NativeResetRecovery.read", forbidden)
            with monkeypatch.context() as fail:
                if async_mode:
                    async def refuse(*args):
                        raise OSError("stage refused")
                    fail.setattr(owner.archives, "stage_prepared_async", refuse)
                else:
                    fail.setattr(owner.archives, "stage_prepared", lambda _: (_ for _ in ()).throw(OSError("stage refused")))
                with pytest.raises(OSError, match="stage refused"):
                    asyncio.run(owner.reset_async())
            with monkeypatch.context() as oracle:
                oracle.setattr("pal.memory.runtime_state.unpack_complete_history", unpack_complete_history)
                assert port.snapshot_state() == expected
            assert not outbox.inventory()
            actual_stage = owner.archives.stage_prepared
            staged = []
            def stage(prepared):
                assert not isinstance(prepared, (str, bytes, list, tuple, dict))
                actual_stage(prepared)
                name, = outbox.inventory()
                staged.append(outbox.read(name))
            if async_mode:
                actual_async_stage = owner.archives.stage_prepared_async
                async def stage_async(lane, prepared):
                    assert not isinstance(prepared, (str, bytes, list, tuple, dict))
                    await actual_async_stage(lane, prepared)
                    name, = outbox.inventory()
                    staged.append(outbox.read(name))
                patch.setattr(owner.archives, "stage_prepared_async", stage_async)
                patch.setattr(owner.archives, "stage_prepared", forbidden)
                patch.setattr(owner.archives, "set_reset_target", forbidden)
                patch.setattr(owner.archives, "pending_count", forbidden)
                patch.setattr(owner.archives, "reconcile", forbidden)
                patch.setattr(asyncio, "to_thread", forbidden)
            else:
                patch.setattr(owner.archives, "stage_prepared", stage)
            reset = coordinator.reset
            async def reset_after_receipt(reason):
                assert len(staged) == 1
                assert memory.history_root.owner_state()["incarnation"] == incarnation
                return await reset(reason)
            patch.setattr(coordinator, "reset", reset_after_receipt)
            asyncio.run(owner.reset_async())
        saved, = staged
        assert saved["kind"] == "reset" and saved["source_incarnation"] == incarnation
        operation = saved["operation_id"]
        expected_batch_rows = [{**row, "conversation_id": incarnation, "archive_op_id": operation} for row in expected_rows]
        assert saved["records"] == expected_batch_rows
        assert saved["state"] == "prepared" and saved["range_task_version"] == 1
        assert (ref,) in owned
        assert port.snapshot_state()["l1_turns"] == []
        assert port.snapshot_state()["history_root"]["incarnation"] != incarnation
        assert not outbox.inventory()
        lines = (tmp_path / "data/conversation-history/undated.jsonl").read_text().splitlines()
        assert [json.loads(line) for line in lines[1:]] == expected_batch_rows
    finally:
        journal.close()


def test_native_reset_archive_refusal_retains_same_recovery_capture(table_factory):
    memory = _memory(table_factory, malformed=True)
    memory.history_root.owner_state()
    port = MemoryRuntimeStatePort(memory)
    expected = port.snapshot_state()
    from pal.memory.persistence.journal_wire import unpack_complete_history
    payload, captured = port.snapshot_reset_archive_state("reset-fixture", "UTC")
    assert payload == {**expected, "l1_turns": []}
    assert captured is not None and captured.incarnation == expected["history_root"]["incarnation"]
    assert unpack_complete_history(captured.history.read()) == expected["l1_turns"]
    assert captured.archive.prepared is None and captured.archive.legacy_rows is None
    with pytest.raises(ValueError, match="invalid conversation reply ledger"):
        captured.archive.require_stage()


def test_native_reset_archive_legacy_comparison_is_explicit(table_factory):
    turns = tuple(L1TurnIR(f"legacy-{i}", (
        LLMMessageIR(MessageRole.USER, (TextPartIR(f"legacy {i}"),),
                     message_id=f"legacy-message-{i}", semantic_kind="user_request",
                     metadata={"conversation_timestamp": stamp}),
    ), L1TurnState.SETTLED) for i, stamp in enumerate((2, 1)))
    store = L1TurnStore(turns, table_factory=table_factory)
    result = store.capture_native_reset_archive(("reset-legacy", "incarnation", "UTC"))
    assert result is not None
    assert result.archive.require_stage() is None
    assert result.archive.legacy_rows is not None
    assert [row["timestamp"] for row in finalize_native_archive_rows(result.archive.legacy_rows)] == [1, 2]
    assert msgpack.unpackb(result.history.read().read_payload(), raw=False)["changed"]

def test_native_reset_only_materializes_recovery_on_actual_rollback(native_module, table_factory, tmp_path, monkeypatch):
    from pal.memory.persistence.native_archive_outbox import NativeArchiveOutbox
    from pal.memory.persistence.native_archive_plan import NativeArchivePlanner
    from pal.memory.persistence.native_journal import NativeMappedJournalStore
    from pal.memory.persistence.owner import ResidentHistory
    from pal.memory.persistence.journal_wire import materialize_reset_recovery, unpack_complete_history, MappedJournalError
    from dataclasses import replace

    memory = _memory(table_factory)
    memory.history_root.owner_state()
    port = MemoryRuntimeStatePort(memory)
    expected = port.snapshot_state()
    coordinator = RuntimeSnapshotCoordinator(SimpleNamespace(modules={"memory": SimpleNamespace(runtime_state_port=port)}))
    snapshots = SimpleNamespace(new_owner=object, own=lambda *_: None, release=lambda *_: None)
    context = SimpleNamespace(require_port=lambda _: memory, execution_runtime=SimpleNamespace(result_snapshots=snapshots))
    journal = NativeMappedJournalStore(tmp_path, native_module)
    outbox = NativeArchiveOutbox(tmp_path, native_module)
    owner = ResidentHistory(tmp_path, context, [], coordinator=coordinator, spec_hash=lambda: "spec",
                            journal_store=journal, archive_planner=NativeArchivePlanner(native_module), archive_outbox=outbox)
    restored = []
    try:
        async def refuse_save(snapshot, **kwargs):
            # Reset actually cleared the visible state, but no journal receipt.
            assert snapshot["modules"]["memory"]["payload"]["l1_turns"] == []
            assert memory.history_root.owner_state()["incarnation"] != expected["history_root"]["incarnation"]
            raise OSError("save refused after reset")

        def observe_recovery(shell, captured):
            assert shell["modules"]["memory"]["payload"]["l1_turns"] == []
            assert not restored
            with pytest.raises(MappedJournalError):
                materialize_reset_recovery(shell, replace(captured, incarnation="foreign"))
            value = materialize_reset_recovery(shell, captured)
            assert value["modules"]["memory"]["payload"] == expected
            assert shell["modules"]["memory"]["payload"]["l1_turns"] == []
            restored.append(value)
            return value

        def only_empty_unpack(capture):
            if capture.cursor[1]:
                pytest.fail("eager reset recovery unpack")
            return unpack_complete_history(capture)

        with monkeypatch.context() as patch:
            patch.setattr(owner, "_save_async", refuse_save)
            patch.setattr("pal.memory.runtime_state.unpack_complete_history", only_empty_unpack)
            patch.setattr("pal.memory.persistence.owner.materialize_reset_recovery", observe_recovery)
            with pytest.raises(OSError, match="save refused after reset"):
                asyncio.run(owner.reset_async())
        assert len(restored) == 1
        assert port.snapshot_state() == expected
        assert len(outbox.inventory()) == 1  # prepared; no committed reset receipt
        assert not owner.text_store.directory.exists()
    finally:
        journal.close()


def test_native_reset_uncertain_receipt_protects_old_capture_without_unpacking(
    native_module, table_factory, tmp_path, monkeypatch,
):
    from pal.memory.persistence.native_archive_outbox import NativeArchiveOutbox
    from pal.memory.persistence.native_archive_plan import NativeArchivePlanner
    from pal.memory.persistence.native_journal import NativeMappedJournalStore
    from pal.memory.persistence.owner import ResidentHistory
    from pal.memory.persistence.journal_wire import MappedJournalError, JournalCode, WriteExtent, unpack_complete_history
    from pal.shared.result_snapshot import ResultSnapshotRef

    memory = _memory(table_factory)
    ref = ResultSnapshotRef("uncertain-reference", "opaque-fixture", "digest", 1)
    memory.l1_store.turns.append(L1TurnIR("reference-turn", (
        LLMMessageIR(MessageRole.USER, (TextPartIR("visible"),), message_id="reference-message",
                     semantic_kind="user_request", metadata={"result_snapshots": [ref.to_dict()]}),
    ), L1TurnState.SETTLED))
    memory.history_root.owner_state()
    port = MemoryRuntimeStatePort(memory)
    coordinator = RuntimeSnapshotCoordinator(SimpleNamespace(modules={"memory": SimpleNamespace(runtime_state_port=port)}))
    retained = []
    snapshots = SimpleNamespace(new_owner=object, own=lambda *_: None, release=lambda *_: None,
                                extend_owner=lambda _, values: retained.append(tuple(values)))
    context = SimpleNamespace(require_port=lambda _: memory, execution_runtime=SimpleNamespace(result_snapshots=snapshots))
    journal = NativeMappedJournalStore(tmp_path, native_module)
    outbox = NativeArchiveOutbox(tmp_path, native_module)
    owner = ResidentHistory(tmp_path, context, [], coordinator=coordinator, spec_hash=lambda: "spec",
                            journal_store=journal, archive_planner=NativeArchivePlanner(native_module), archive_outbox=outbox)

    async def uncertain_save(*args, **kwargs):
        raise MappedJournalError(JournalCode.UNCERTAIN, extent=WriteExtent.UNKNOWN)

    async def unavailable_read():
        raise OSError("receipt read unavailable")

    def only_empty_unpack(capture):
        if capture.cursor[1]:
            pytest.fail("uncertain reset unpacked old recovery data")
        return unpack_complete_history(capture)

    try:
        with monkeypatch.context() as patch:
            patch.setattr(owner, "_save_async", uncertain_save)
            patch.setattr(owner, "read_async", unavailable_read)
            patch.setattr("pal.memory.runtime_state.unpack_complete_history", only_empty_unpack)
            patch.setattr("pal.memory.persistence.owner.materialize_reset_recovery",
                          lambda *_: pytest.fail("uncertain reset speculatively rolled back"))
            with pytest.raises(OSError, match="receipt read unavailable"):
                asyncio.run(owner.reset_async())
        assert owner.restore_failed
        assert (ref,) in retained
        assert port.snapshot_state()["l1_turns"] == []
        assert len(outbox.inventory()) == 1
        assert not owner.text_store.directory.exists()
    finally:
        journal.close()


def test_native_reset_recovery_pin_survives_owner_without_exporting_old_bytes(table_factory):
    from concurrent.futures import ThreadPoolExecutor
    from weakref import ref
    import gc
    from pal.memory.persistence.journal_wire import unpack_complete_history

    store = L1TurnStore((L1TurnIR("pin-turn", (
        LLMMessageIR(MessageRole.USER, (TextPartIR("detached recovery text"),),
                     message_id="pin-message", semantic_kind="user_request"),
    ), L1TurnState.SETTLED),), table_factory=table_factory)
    expected = store.capture_complete_native_history()
    assert expected is not None
    captured = store.capture_native_reset_archive(("reset-pin", "incarnation", "UTC"))
    assert captured is not None and captured.archive.require_stage() is not None
    assert not hasattr(captured.history, "payload")
    assert not hasattr(captured.history, "cursor")
    owner = ref(store._records)
    store.clear()
    del store
    gc.collect()  # The existing table adapter has a bound-method self-cycle.
    assert owner() is None
    with ThreadPoolExecutor(max_workers=1) as worker:
        read = worker.submit(captured.history.read).result()
    assert read.cursor == expected.cursor and read.references == expected.references
    assert read.read_payload() == expected.read_payload()
    assert unpack_complete_history(read)[0]["messages"][0]["message_id"] == "pin-message"
    assert captured.history.read().read_payload() == read.read_payload()
