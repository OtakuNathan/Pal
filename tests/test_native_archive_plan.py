"""Read-only reconciliation classification and isolated archive data effects."""
from __future__ import annotations

import random
from types import SimpleNamespace

import pytest

from pal.memory.persistence.archive import HistoryArchiveStore, _portable_archive_plan
from pal.memory.persistence.conversation import ConversationTextJournal
from pal.memory.persistence.native_archive_plan import ArchiveDisposition, NativeArchivePlanner
from tests.test_native_live_bridge import native_module


def batch(operation, source, ids, *, kind="compact", state="prepared", target=None, opaque=False):
    return {"operation_id": operation, "kind": kind, "state": state,
            "source_incarnation": source, "target_incarnation": target, "timezone": "UTC",
            "records": [{"conversation_id": source, "message_id": key, "type": "message",
                         "turn_id": "turn", "timestamp": "2000-01-01T12:00:00+00:00",
                         "role": "user", "origin": "user", "archive_op_id": operation,
                         "redacted": False, "text": object() if opaque else "visible archive"}
                        for key in ids]}


def test_native_archive_plan_matches_original_set_semantics(native_module):
    planner = NativeArchivePlanner(native_module)
    rng = random.Random(626)
    for _ in range(300):
        incarnation = "current"
        sources = ("current", "prior", "older")
        ids = ("a", "b", "c", "中文\0")
        live = {(source, key) for source in sources for key in ids if rng.randrange(3) == 0}
        batches = [
            batch(str(i), rng.choice(sources), rng.choices(ids, k=rng.randrange(5)),
                  kind=rng.choice(("compact", "reset")), state=rng.choice(("prepared", "committed")),
                  target=rng.choice((*sources, None)), opaque=True)
            for i in range(rng.randrange(12))
        ]
        compact = frozenset(str(i) for i in range(len(batches)) if rng.randrange(2) == 0)
        assert planner.plan(incarnation, live, compact, batches) == _portable_archive_plan(
            incarnation, live, compact, batches)


def test_native_archive_plan_preserves_committed_order_and_coverage(native_module):
    planner = NativeArchivePlanner(native_module)
    batches = [
        batch("late", "old", ["a"]),
        batch("uncertain", "old", ["b"]),
        batch("reset", "old", ["a"], kind="reset", target="current"),
        batch("visible", "current", ["live"]),
        batch("conflict", "current", ["live"], state="committed"),
        batch("summary", "current", ["retired"]),
        batch("empty", "other", []),
    ]
    assert planner.plan("current", {("current", "live")}, frozenset({"summary"}), batches) == (
        (2, ArchiveDisposition.PUBLISH), (4, ArchiveDisposition.OVERLAP), (5, ArchiveDisposition.PUBLISH),
        (0, ArchiveDisposition.RETIRE_COVERED), (1, ArchiveDisposition.VERIFY_PUBLISHED),
        (3, ArchiveDisposition.RETIRE_COVERED), (6, ArchiveDisposition.RETIRE_COVERED),
    )


def test_native_archive_plan_is_bound_to_actual_data_reconciliation(native_module, tmp_path, monkeypatch):
    def forbidden(*args, **kwargs):
        pytest.fail("native archive reentered portable classification")

    monkeypatch.setattr("pal.memory.persistence.archive._portable_archive_plan", forbidden)
    writer = ConversationTextJournal(tmp_path)
    store = HistoryArchiveStore(tmp_path, writer, planner=NativeArchivePlanner(native_module))
    retired = batch("reset", "old", ["a"], kind="reset", target="current")
    store.stage(batch("late", "old", ["a"]))
    store.stage(retired)
    snapshot = {"modules": {"memory": {"payload": {"history_root": {"incarnation": "current"},
                                                  "l1_turns": object()}}}}
    store.reconcile(snapshot, live_rows=[], compact_ids=frozenset())
    assert store.pending_count() == 0
    assert writer.contains_rows(retired["records"])
    unknown = batch("unknown", "older", ["missing"])
    store.stage(unknown)
    with pytest.raises(ValueError, match="ownership cannot be established"):
        store.reconcile(snapshot, live_rows=[], compact_ids=frozenset())
    assert store.pending_count() == 1


def test_native_archive_overlap_preserves_staged_record(native_module, tmp_path):
    writer = ConversationTextJournal(tmp_path)
    store = HistoryArchiveStore(tmp_path, writer, planner=NativeArchivePlanner(native_module))
    store.stage(batch("summary", "current", ["a"]))
    snapshot = {"modules": {"memory": {"payload": {"history_root": {"incarnation": "current"}}}}}
    with pytest.raises(ValueError, match="overlaps working dialogue"):
        store.reconcile(snapshot, live_rows=[{"message_id": "a"}], compact_ids=frozenset({"summary"}))
    assert store.pending_count() == 1
    assert not writer.directory.exists()


def test_native_archive_plan_rejects_missing_or_invalid_contract():
    with pytest.raises(RuntimeError, match="contract unavailable"):
        NativeArchivePlanner(object())
    invalid = NativeArchivePlanner(SimpleNamespace(plan_archive_reconciliation=lambda _: (0, ((0, 0), (0, 1)))))
    with pytest.raises(ValueError, match="invalid receipt"):
        invalid.plan("current", set(), frozenset(), [batch("a", "old", []), batch("b", "old", [])])
