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
