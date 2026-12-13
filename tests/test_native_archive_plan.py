"""Read-only reconciliation classification and isolated archive data effects."""
from __future__ import annotations

import random
import hashlib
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
        facts = tuple(planner.admit(filename(item["operation_id"]), item) for item in batches)
        assert planner.plan_admitted(incarnation, live, compact, facts) == _portable_archive_plan(
            incarnation, live, compact, batches)
        assert planner.plan_authenticated(incarnation, live, compact, tuple(
            (filename(item["operation_id"]), item) for item in batches)) == _portable_archive_plan(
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
    facts = tuple(planner.admit(filename(item["operation_id"]), item) for item in batches)
    assert planner.plan_admitted("current", {("current", "live")}, frozenset({"summary"}), facts) == (
        (2, ArchiveDisposition.PUBLISH), (4, ArchiveDisposition.OVERLAP), (5, ArchiveDisposition.PUBLISH),
        (0, ArchiveDisposition.RETIRE_COVERED), (1, ArchiveDisposition.VERIFY_PUBLISHED),
        (3, ArchiveDisposition.RETIRE_COVERED), (6, ArchiveDisposition.RETIRE_COVERED),
    )


def test_native_archive_plan_is_bound_to_actual_data_reconciliation(native_module, tmp_path, monkeypatch):
    def forbidden(*args, **kwargs):
        pytest.fail("native archive reentered portable classification")

    monkeypatch.setattr("pal.memory.persistence.archive._portable_archive_plan", forbidden)
    writer = ConversationTextJournal(tmp_path)
    planner = NativeArchivePlanner(native_module)
    store = HistoryArchiveStore(tmp_path, writer, planner=planner)
    retired = batch("reset", "old", ["a"], kind="reset", target="current")
    store.stage(batch("late", "old", ["a"]))
    store.stage(retired)
    monkeypatch.setattr(planner, "admit", forbidden)
    monkeypatch.setattr(planner, "plan_admitted", forbidden)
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
    invalid = NativeArchivePlanner(SimpleNamespace(plan_archive_reconciliation=lambda _: (0, ((0, 0), (0, 1))),
                                                  admit_archive_batch=lambda _: (0, None),
                                                  plan_authenticated_archive_reconciliation=lambda _: (0, ((0, 0), (0, 1)))))
    with pytest.raises(ValueError, match="invalid receipt"):
        invalid.plan_admitted("current", set(), frozenset(), (
            ("compact", "prepared", "a", "old", None, ()), ("compact", "prepared", "b", "old", None, ())))


def filename(operation):
    return hashlib.sha256(operation.encode("utf-8")).hexdigest() + ".json"


def test_native_admission_returns_only_authenticated_archive_facts(native_module):
    planner = NativeArchivePlanner(native_module)
    operation = "中文\0operation"
    value = batch(operation, "old", ["a", "a", "中文"], kind="reset", target="current", opaque=True)
    # An opaque body would fail ordinary serialization. Admission reads only
    # the identity fields from the already authenticated plaintext object.
    facts = planner.admit(filename(operation), value)
    assert facts == ("reset", "prepared", operation, "old", "current", ("a", "a", "中文"))
    assert planner.plan_admitted("current", set(), frozenset(), (facts,)) == (
        (0, ArchiveDisposition.PUBLISH),)
    value["target_incarnation"] = {"old": "not a string"}
    assert planner.admit(filename(operation), value)[4] is None


@pytest.mark.parametrize("changes", [
    {"kind": "bad"}, {"state": []}, {"operation_id": 1}, {"source_incarnation": None},
    {"timezone": {}}, {"records": None},
])
def test_native_archive_admission_rejects_invalid_batch(native_module, changes):
    planner = NativeArchivePlanner(native_module)
    with pytest.raises(ValueError, match="invalid history outbox batch"):
        planner.admit(filename("op"), {**batch("op", "source", []), **changes})


@pytest.mark.parametrize("row", [None, {}, {"type": "header", "message_id": "m", "conversation_id": "source"},
                                 {"type": "message", "message_id": 2, "conversation_id": "source"},
                                 {"type": "message", "message_id": "m", "conversation_id": "other"}])
def test_native_archive_admission_rejects_invalid_record(native_module, row):
    planner = NativeArchivePlanner(native_module)
    value = batch("op", "source", ["valid"])
    value["records"].append(row)
    with pytest.raises(ValueError, match="invalid history outbox record"):
        planner.admit(filename("op"), value)


def test_native_archive_admission_refuses_wrong_authenticated_filename(native_module, tmp_path, monkeypatch):
    planner = NativeArchivePlanner(native_module)
    store = HistoryArchiveStore(tmp_path, ConversationTextJournal(tmp_path), planner=planner)
    value = batch("op", "old", ["a"])
    store.stage(value)
    path = store._path("op")
    with monkeypatch.context() as patch:
        patch.setattr(store, "_path", lambda *_: pytest.fail("native read recomputed Python path digest"))
        loaded = store._read(path)
        assert loaded == value
    foreign = path.with_name(filename("other"))
    path.rename(foreign)
    snapshot = {"modules": {"memory": {"payload": {"history_root": {"incarnation": "current"}}}}}
    content = foreign.read_bytes()
    with pytest.raises(ValueError, match="invalid history outbox batch"):
        store.reconcile(snapshot, live_rows=[], compact_ids=frozenset())
    assert foreign.read_bytes() == content
    assert store.pending_count() == 1


def test_native_bulk_admission_has_no_partial_classification(native_module):
    good = batch("good", "prior", ["a"], state="committed")
    bad = batch("bad", "prior", ["b"])
    bad["records"].append({"type": "message", "message_id": "x", "conversation_id": "foreign"})
    receipt = native_module.plan_authenticated_archive_reconciliation((
        "current", (), (), ((filename("good"), good), (filename("bad"), bad))))
    assert receipt == (3, ())
