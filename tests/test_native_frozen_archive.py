"""Archive the actual frozen native L pin, without materializing message IR."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import json

import pytest

from pal.execution.result_snapshots import snapshot_hint_variants
from pal.llm.ir import LLMMessageIR, MessageRole, ReasoningPartIR, TextPartIR
from pal.memory.native_submission import NativeFrozenSource
from pal.memory.persistence.conversation import (
    ConversationHistoryReference,
    ConversationTextJournal,
    conversation_records,
    history_records,
    finalize_native_archive_rows,
)
from pal.memory.turn_ir import L1TurnIR, L1TurnState
from pal.shared.result_snapshot import ResultSnapshotRef
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

from tests.test_native_frozen_span import native_root
from tests.test_native_live_bridge import native_module

STAMP = "2000-01-01T12:00:00+00:00"


def msg(role, ident, text, *, semantic_kind="", metadata=None):
    return LLMMessageIR(role, (TextPartIR(text),), message_id=ident,
                        semantic_kind=semantic_kind, metadata=metadata or {})


@pytest.mark.parametrize("legacy_hint", [False, True])
def test_frozen_archive_projects_only_visible_records_and_keeps_masking(
    native_root, native_module, monkeypatch, tmp_path, legacy_hint,
):
    assert native_module.HISTORY_FROZEN_ARCHIVE_ENABLED == 2
    root = native_root()
    ref = ResultSnapshotRef("snapshot", "/private/synthetic/output", "d" * 64,
                            12, "c", "preview")
    hint = snapshot_hint_variants(ref)[0 if legacy_hint else 1]
    preview = "preview\n" + hint + "\ninterleaved text\n" + hint
    tracked = L1TurnIR(
        "tracked",
        (
            msg(MessageRole.USER, "u", "原话\nAuthorization: Bearer secret-value",
                semantic_kind="user_request",
                metadata={"conversation_timestamp": STAMP, "conversation_origin": "user"}),
            LLMMessageIR(MessageRole.ASSISTANT,
                         (ReasoningPartIR("PRIVATE REASONING"), ToolCallIR("c", "fixture", {"raw": "PRIVATE ARGUMENT"})),
                         message_id="call"),
            LLMMessageIR(MessageRole.TOOL,
                         (ToolResultIR("c", "fixture", preview, snapshot_refs=(ref,),
                                       replay_result_ref="PRIVATE HANDLE", structured={"raw": "PRIVATE STRUCTURED"}),),
                         message_id="result", metadata={"conversation_timestamp": STAMP}),
            msg(MessageRole.USER, "context", "PRIVATE CONTEXT", semantic_kind="pal_prompt_context"),
            msg(MessageRole.ASSISTANT, "answer", "UNDELIVERED MODEL TEXT"),
            msg(MessageRole.USER, "combined", "COMBINED TEXT", semantic_kind="user_interjection",
                metadata={"interjection_sources": [
                    {"message_id": "s1", "metadata": {"conversation_timestamp": STAMP}, "conversation_text": "甲"},
                    {"message_id": "s2", "metadata": {"conversation_timestamp": STAMP}, "conversation_text": "乙"},
                ]}),
            msg(MessageRole.USER, "proactive", "PRIVATE PROACTIVE", semantic_kind="user_request",
                metadata={"conversation_origin": "proactive"}),
        ),
        state=L1TurnState.SETTLED,
        metadata={"conversation_tracking": True, "conversation_replies": [
            {"message_id": "visible", "source_message_id": "answer", "timestamp": STAMP, "partial": False, "text": "可见回复"},
            {"message_id": "not-in-cut", "source_message_id": "future", "timestamp": STAMP, "text": "PRIVATE FUTURE"},
        ]},
    )
    old = L1TurnIR("legacy", (
        msg(MessageRole.USER, "old-user", "old input", semantic_kind="user_request"),
        msg(MessageRole.ASSISTANT, "old-answer", "old output"),
        msg(MessageRole.USER, "sum", "PRIVATE SUMMARY", semantic_kind="runtime_context_summary"),
    ), state=L1TurnState.SETTLED)
    root.store.append(tracked)
    root.store.append(old)
    root.promote()
    root.begin_right_turn("right", user_message=msg(MessageRole.USER, "r", "PRIVATE RIGHT", semantic_kind="user_request"))
    full = root.store.capture_native_archive()
    assert full is not None
    raw_rows = full.archive.require_rows()
    assert "secret-value" not in repr(raw_rows)
    assert next(row for row in raw_rows if row["message_id"] == "u")["redacted"] is True
    raw_preview = next(row for row in raw_rows if row["role"] == "tool")
    assert "_preview_refs" not in raw_preview
    assert raw_preview["preview_only"] is True
    assert raw_preview["text"] == (
        "preview\n[External snapshot omitted; archived preview only.]"
        "\ninterleaved text\n[External snapshot omitted; archived preview only.]"
    )
    index = root.store.capture_native_archive(full.history.cursor, identities_only=True)
    assert index is not None and index.archive.rows is None
    assert index.archive.require_live_ids() == frozenset(
        row["message_id"] for row in finalize_native_archive_rows(full.archive.require_rows()))
    assert "PRIVATE" not in repr(index.archive.identity_rows)
    snapshot = root.begin_compact("archive", reason="test")
    assert snapshot.native_source is not None and snapshot.native_source.read_archive_rows is not None
    expected = conversation_records((tracked, old))
    frozen_rows = snapshot.native_source.read_archive_rows()
    assert next(row for row in frozen_rows if row["role"] == "tool") == raw_preview
    assert snapshot.native_source._turns is None
    monkeypatch.setattr(NativeFrozenSource, "materialize", lambda *_: pytest.fail("archive re-materialized native L"))
    monkeypatch.setattr("pal.memory.persistence.conversation._archive_preview",
                        lambda *_: pytest.fail("native archive re-materialized preview references"))
    monkeypatch.setattr("pal.memory.persistence.conversation.redact_conversation_text",
                        lambda *_: pytest.fail("native archive re-ran portable credential masking"))
    root.reset()
    del root
    # This pin remains an immutable archive input after the resident table
    # changes and on the archive worker, just like the old detached reader.
    with ThreadPoolExecutor(max_workers=1) as worker:
        records = worker.submit(history_records, snapshot).result()
    assert records == expected
    assert snapshot.native_source._turns is None
    body = json.dumps(records, ensure_ascii=False)
    for private in ("PRIVATE ", "UNDELIVERED MODEL TEXT", "COMBINED TEXT",
                    "secret-value", ref.path, "_preview_refs"):
        assert private not in body
    assert "可见回复" in body and "甲" in body and "乙" in body and "old output" in body
    assert "External snapshot omitted" in body
    archive = ConversationHistoryReference.prepare(ConversationTextJournal(tmp_path), snapshot, "incarnation", lambda _: None)
    assert archive.header["record_count"] == len(expected)
    assert snapshot.native_source._turns is None


def test_frozen_archive_combined_legacy_interjection_without_source_text(native_root, native_module):
    assert native_module.HISTORY_FROZEN_ARCHIVE_ENABLED == 2
    root = native_root()
    turn = L1TurnIR("t", (
        msg(MessageRole.USER, "m", "merged fallback", semantic_kind="user_interjection",
            metadata={"interjection_sources": [{"message_id": "old", "metadata": {}}]}),
    ), state=L1TurnState.SETTLED)
    root.store.append(turn)
    root.promote()
    snapshot = root.begin_compact("archive", reason="test")
    assert history_records(snapshot) == conversation_records((turn,))
    assert snapshot.native_source is not None and snapshot.native_source._turns is None


@pytest.mark.parametrize("calendar_mode", [False, True])
def test_native_archive_reference_stages_opaque_batch_with_exact_portable_parity(
    native_root, native_module, monkeypatch, tmp_path, calendar_mode,
):
    from types import SimpleNamespace
    from pal.memory.persistence.archive import HistoryArchiveStore
    from pal.memory.persistence.native_archive_outbox import NativeArchiveOutbox
    from pal.memory.persistence.native_archive_plan import NativeArchivePlanner
    from pal.memory.persistence.native_archive_range import NativeArchiveBatchWriter
    from pal.memory.persistence.owner import ResidentHistory

    root = native_root()
    stamps = ("2000-01-01T02:00:00+00:00", "1999-12-31T21:00:00-05:00",
              "2000-01-01T12:00:00+00:00", None, "invalid date",
              "2000-01-02T08:30:00+00:00")
    for i, stamp in enumerate(stamps):
        root.store.append(L1TurnIR(f"turn-{i}", (
            msg(MessageRole.USER, f"user-{i}", f"visible {i}\npassword=fixture",
                semantic_kind="user_request", metadata={
                    "conversation_timestamp": stamp,
                    "conversation_origin": {"negative_zero": -0.0, "large": 1e16, "small": 1e-5} if i == 0 else "user"}),
        ), state=L1TurnState.SETTLED))
    root.promote()
    snapshot = root.begin_compact("reference", reason="test")
    source = snapshot.native_source
    assert source is not None and source.prepare_archive_reference is not None
    incarnation = root.owner_state()["incarnation"]
    writer = ConversationTextJournal(tmp_path, "America/New_York")
    oracle_batches = []
    portable = ConversationHistoryReference.prepare(writer, snapshot, incarnation, oracle_batches.append)
    portable.stage()
    expected_batch, = oracle_batches
    outbox = NativeArchiveOutbox(tmp_path, native_module)
    if calendar_mode:
        from pal.memory.persistence.checkpoint import atomic_json
        atomic_json(tmp_path / "data/core/history-layout.json", {"schema_version": 1, "phase": "done"})
    archive_store = HistoryArchiveStore(tmp_path, writer, planner=NativeArchivePlanner(native_module),
                                        range_writer=NativeArchiveBatchWriter(tmp_path, native_module), outbox=outbox)
    # Use the actual resident façade's selected preparation branch.
    owner = SimpleNamespace(
        context=SimpleNamespace(require_port=lambda _: SimpleNamespace(history_root=root)),
        text_store=writer, archives=archive_store,
    )

    def forbidden(*args, **kwargs):
        pytest.fail("native archive preparation materialized or recomputed portable body/calendar")

    with monkeypatch.context() as patch:
        patch.setattr("pal.memory.persistence.conversation.history_records", forbidden)
        patch.setattr(writer, "record_path", forbidden)
        patch.setattr(archive_store, "stage", forbidden)
        patch.setattr(outbox, "stage", forbidden)
        patch.setattr(NativeFrozenSource, "materialize", forbidden)
        native = ResidentHistory.prepare_history_reference(owner, snapshot)
        assert not hasattr(native, "records") and native.prepared is not None
        assert not isinstance(native.prepared, (bytes, bytearray, str, list, tuple, dict))
        assert native.history_reference() == portable.history_reference()
        assert source._turns is None
        assert not outbox.inventory()
        # The immutable preparation is independent of subsequent history.
        root.reset()
        if calendar_mode:
            from pal.memory.persistence.native_archive_outbox import OutboxExtent
            outbox._bind(write=True)
            blocked = archive_store._path(snapshot.run_id)
            blocked.mkdir(parents=True)
            with pytest.raises((ValueError, OSError)) as failed:
                native.stage()
            assert failed.value.extent is OutboxExtent.NOT_APPLIED
            assert blocked.is_dir()
            blocked.rmdir()
        # The failed effect did not consume the immutable authored batch.
        native.stage()
        name, = outbox.inventory()
        path = archive_store.directory / name
        before = path.read_bytes()
        native.stage()
        assert path.read_bytes() == before
    stored = outbox.read(name)
    stage_fields = {"range_version": 1, "range_task_version": 1} if calendar_mode else {}
    assert stored == {**expected_batch, "state": "prepared", **stage_fields}
    # The existing portable canonical authored codec rejoins the exact
    # operation, including finite-number spelling in legacy annotations.
    archive_store.stage(expected_batch)
    assert path.read_bytes() == before
    assert "fixture" not in repr(stored)
    assert [path.name for path in native.paths] == ["1999-12-31.jsonl", "2000-01-01.jsonl", "2000-01-02.jsonl", "undated.jsonl"]
    if calendar_mode:
        with monkeypatch.context() as patch:
            patch.setattr(writer, "record_path", forbidden)
            archive_store.reconcile({"modules": {"memory": {"payload": {}}}},
                                    live_ids=frozenset(), compact_ids=frozenset({snapshot.run_id}),
                                    native_incarnation=incarnation)
        assert not outbox.inventory()
        for day_path in native.paths:
            records = [json.loads(line) for line in day_path.read_text().splitlines()]
            assert records[0]["type"] == "header"
            assert records[1:] == [row for row in expected_batch["records"] if writer.record_path(row) == day_path]


def test_native_archive_reference_explicit_legacy_comparison_and_stale_stamp(native_root, native_module, tmp_path):
    root = native_root()
    for i, stamp in enumerate((2, 1)):
        root.store.append(L1TurnIR(f"turn-{i}", (
            msg(MessageRole.USER, f"user-{i}", f"legacy {i}", semantic_kind="user_request",
                metadata={"conversation_timestamp": stamp}),
        ), state=L1TurnState.SETTLED))
    root.promote()
    snapshot = root.begin_compact("legacy-reference", reason="test")
    writer = ConversationTextJournal(tmp_path)
    source = snapshot.native_source
    assert source is not None and source.prepare_archive_reference is not None
    assert source.prepare_archive_reference((snapshot.run_id, "incarnation", snapshot.stamp, "UTC", str(writer.directory))) is None
    staged = []
    value = ConversationHistoryReference.prepare_native(writer, snapshot, "incarnation", staged.append,
                                                        lambda _: pytest.fail("legacy comparison received a native stage"))
    assert isinstance(value, ConversationHistoryReference) and not hasattr(value, "prepared")
    assert [row["timestamp"] for row in value.records] == [1, 2]
    value.stage()
    assert len(staged) == 1
    with pytest.raises(Exception, match="archive source stamp changed"):
        source.prepare_archive_reference((snapshot.run_id, "incarnation", "wrong", "UTC", str(writer.directory)))
