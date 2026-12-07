"""Exact range receipts on the real native archive storage path."""
from __future__ import annotations

import errno
import hashlib
import json
from types import SimpleNamespace

import pytest

from pal.memory.persistence.archive import HistoryArchiveStore
from pal.memory.persistence.conversation import ConversationTextJournal
from pal.memory.persistence.native_archive_plan import NativeArchivePlanner
from pal.memory.persistence.native_archive_range import ArchiveRangeError, BatchStage, NativeArchiveBatchWriter, RangeCode, RangeExtent
from tests.test_native_archive_plan import batch
from tests.test_native_live_bridge import native_module  # noqa: F401


def snapshot():
    return {"modules": {"memory": {"payload": {"history_root": {"incarnation": "current"}}}}}


def store(root, native_module):
    writer = ConversationTextJournal(root)
    ranges = NativeArchiveBatchWriter(root, native_module)
    return HistoryArchiveStore(root, writer, planner=NativeArchivePlanner(native_module), range_writer=ranges)


def reconcile(owner, *ids):
    owner.reconcile(snapshot(), live_rows=[], compact_ids=frozenset(ids))


def messages(path):
    return [row for line in path.read_bytes().splitlines() if (row := json.loads(line))["type"] == "message"]


def forbidden(*args, **kwargs):
    pytest.fail("native archive range reentered historical message deduplication")


def ready(root, module):
    owner = store(root, module)
    # Exact pre-range migration and legacy receipt are still supported.
    owner.stage(batch("import", "current", ["old"]))
    assert "range_version" not in owner._read(owner._path("import"))
    reconcile(owner, "import")
    assert owner.pending_count() == 0 and owner._range_writer.layout_ready()
    return owner


def test_range_publication_adopts_old_day_once_and_never_reindexes_warm_day(tmp_path, native_module, monkeypatch):
    owner = ready(tmp_path, native_module)
    monkeypatch.setattr(ConversationTextJournal, "_load", forbidden)
    monkeypatch.setattr(ConversationTextJournal, "sync_rows", forbidden)
    owner.stage(batch("second", "current", ["new"]))
    assert owner._read(owner._path("second"))["range_version"] == 1
    reconcile(owner, "second")
    day = owner.writer.path
    prefix = day.read_bytes()
    assert [row["message_id"] for row in messages(day)] == ["old", "new"]
    # Reopen: persistent small day cursor, not a process-local message table.
    owner = store(tmp_path, native_module)
    monkeypatch.setattr(NativeArchiveBatchWriter, "_validate_existing", forbidden)
    owner.stage(batch("third", "current", ["later"]))
    reconcile(owner, "third")
    assert owner.writer.path == day and day.read_bytes().startswith(prefix)
    assert [row["message_id"] for row in messages(day)] == ["old", "new", "later"]
    assert owner.pending_count() == 0 and owner.writer.last_bytes > 0


def test_range_receipt_survives_failure_retiring_outbox(tmp_path, native_module, monkeypatch):
    owner = ready(tmp_path, native_module)
    authored = batch("pending", "current", ["new"])
    owner.stage(authored)
    with monkeypatch.context() as patch:
        def fail_retire(*args):
            raise OSError("synthetic retirement failure")
        patch.setattr(owner, "_retire", fail_retire)
        with pytest.raises(OSError, match="retirement failure"):
            reconcile(owner, "pending")
    pending = owner._read(owner._path("pending"))
    assert pending["state"] == "committed" and pending["range_plan"]["ranges"]
    owner.stage(authored)  # same authored operation, receipt stays immutable
    assert owner._read(owner._path("pending")) == pending
    day = owner.writer.path
    before = day.read_bytes()
    owner = store(tmp_path, native_module)
    monkeypatch.setattr(NativeArchiveBatchWriter, "prepare", forbidden)
    monkeypatch.setattr(ConversationTextJournal, "sync_rows", forbidden)
    reconcile(owner, "pending")
    assert day.read_bytes() == before and owner.writer.last_bytes == 0 and owner.pending_count() == 0


def test_partial_multiday_receipt_finishes_original_ranges_after_restart(tmp_path, native_module, monkeypatch):
    owner = ready(tmp_path, native_module)
    data = batch("multi", "current", ["today", "tomorrow"])
    data["records"][1]["timestamp"] = "2000-01-02T12:00:00+00:00"
    owner.stage(data)
    real = owner._range_writer._native
    captured = {}
    def injected(value):
        root, parts = value
        assert len(parts) == 2
        persisted = owner._read(owner._path("multi"))["range_plan"]
        for day, base, digest, content in parts:
            assert next(item for item in persisted["ranges"] if item["day"] == day)["digest"] == digest
            captured[day] = (base, content)
        first = real.publish_archive_batch((root, (parts[0],)))
        assert first[0] == BatchStage.COMPLETE and len(first[4]) == 1
        day, base, digest, content = parts[1]
        assert day == "2000-01-02" and hashlib.sha256(content).hexdigest() == digest and base[0] is None
        file = owner.writer.directory / (day + ".jsonl")
        file.write_bytes(content[:71])  # exact partial receipt, no re-generation
        return (BatchStage.RANGE, 1, (2, 2, errno.EIO, 71, (None, "", False)), 0, first[4])
    monkeypatch.setattr(owner._range_writer, "_native", SimpleNamespace(
        probe_archive_range=real.probe_archive_range, probe_archive_cursor=real.probe_archive_cursor,
        publish_archive_batch=injected))
    with pytest.raises(ArchiveRangeError) as error:
        reconcile(owner, "multi")
    assert error.value.code is RangeCode.IO and owner.pending_count() == 1
    first = owner.writer.directory / "2000-01-01.jsonl"
    second = owner.writer.directory / "2000-01-02.jsonl"
    first_complete = first.read_bytes()
    assert first_complete.endswith(captured["2000-01-01"][1])
    assert second.read_bytes() == captured["2000-01-02"][1][:71]
    owner = store(tmp_path, native_module)
    monkeypatch.setattr(NativeArchiveBatchWriter, "prepare", forbidden)
    monkeypatch.setattr(ConversationTextJournal, "sync_rows", forbidden)
    reconcile(owner, "multi")
    assert first.read_bytes() == first_complete
    assert second.read_bytes() == captured["2000-01-02"][1]
    assert owner.writer.last_bytes == len(captured["2000-01-02"][1]) - 71
    assert owner.pending_count() == 0


def test_plan_must_be_durable_before_any_range_write_and_conflict_preserves_evidence(tmp_path, native_module, monkeypatch):
    owner = ready(tmp_path, native_module)
    authored = batch("pending", "current", ["new"])
    owner.stage(authored)
    write = owner._write
    original = owner.writer.path.read_bytes()
    with monkeypatch.context() as patch:
        def failed_plan(value):
            if "range_plan" in value:
                raise OSError("plan not durable")
            write(value)
        patch.setattr(owner, "_write", failed_plan)
        with pytest.raises(OSError, match="plan not durable"):
            reconcile(owner, "pending")
    assert owner.writer.path.read_bytes() == original
    assert "range_plan" not in owner._read(owner._path("pending"))
    with monkeypatch.context() as patch:
        def fail_publish(*args):
            raise OSError("publication unavailable")
        patch.setattr(owner._range_writer, "publish", fail_publish)
        with pytest.raises(OSError, match="publication unavailable"):
            reconcile(owner, "pending")
    assert "range_plan" in owner._read(owner._path("pending"))
    with owner.writer.path.open("ab") as stream:
        stream.write(b"unrelated")
    evidence = owner.writer.path.read_bytes()
    owner = store(tmp_path, native_module)
    with pytest.raises(ArchiveRangeError) as error:
        reconcile(owner, "pending")
    assert error.value.code is RangeCode.CONFLICT and owner.pending_count() == 1
    assert (owner.writer.directory / "2000-01-01.jsonl").read_bytes() == evidence


def test_changed_day_cursor_requires_cold_format_validation(tmp_path, native_module):
    owner = ready(tmp_path, native_module)
    owner.stage(batch("second", "current", ["new"]))
    reconcile(owner, "second")
    day = owner.writer.path
    with day.open("ab") as stream:
        stream.write(b'{"broken":}\n')
    evidence = day.read_bytes()
    owner.stage(batch("third", "current", ["later"]))
    with pytest.raises(ValueError):
        reconcile(owner, "third")
    assert day.read_bytes() == evidence and owner.pending_count() == 1


def test_resurrected_completed_task_does_not_touch_later_range_or_cursor(tmp_path, native_module, monkeypatch):
    owner = ready(tmp_path, native_module)
    owner.stage(batch("older", "current", ["one"]))
    with monkeypatch.context() as patch:
        patch.setattr(owner, "_retire", lambda *_: (_ for _ in ()).throw(OSError("retire interrupted")))
        with pytest.raises(OSError, match="retire interrupted"):
            reconcile(owner, "older")
    earlier = owner._read(owner._path("older"))
    owner._retire(owner._path("older"))
    owner.stage(batch("later", "current", ["two"]))
    reconcile(owner, "later")
    day = owner.writer.path
    cursor = owner._range_writer._cursor(day.stem)
    before = day.read_bytes(), cursor.read_bytes()
    # Model an old unlink whose durable outcome was uncertain, not a new
    # compact or new publication authority.
    owner._write(earlier)
    monkeypatch.setattr(NativeArchiveBatchWriter, "prepare", forbidden)
    reconcile(owner, "older", "later")
    assert (day.read_bytes(), cursor.read_bytes()) == before
    assert owner.writer.last_bytes == 0 and owner.pending_count() == 0


def test_plan_directory_receipt_failure_never_appends(tmp_path, native_module, monkeypatch):
    owner = ready(tmp_path, native_module)
    owner.stage(batch("pending", "current", ["new"]))
    # The valid history checkpoint has already committed this operation.
    pending = owner._read(owner._path("pending"))
    pending["state"] = "committed"
    owner._write(pending)
    day = owner.writer.path
    original = day.read_bytes()
    with monkeypatch.context() as patch:
        def fail_sync(path):
            raise OSError("outbox directory not synchronized")
        patch.setattr("pal.memory.persistence.archive._sync_directory", fail_sync)
        with pytest.raises(OSError, match="not synchronized"):
            reconcile(owner, "pending")
    assert day.read_bytes() == original
    assert "range_plan" in owner._read(owner._path("pending"))
    monkeypatch.setattr(NativeArchiveBatchWriter, "prepare", forbidden)
    reconcile(owner, "pending")
    assert [row["message_id"] for row in messages(day)] == ["old", "new"]
    assert owner.pending_count() == 0


def test_cursor_failure_keeps_the_task_until_exact_receipt_is_rejoined(tmp_path, native_module, monkeypatch):
    owner = ready(tmp_path, native_module)
    owner.stage(batch("pending", "current", ["new"]))
    with monkeypatch.context() as patch:
        def interrupt(*args):
            raise OSError("before native publication")
        patch.setattr(owner._range_writer, "publish", interrupt)
        with pytest.raises(OSError, match="before native publication"):
            reconcile(owner, "pending")
    cursor = owner._range_writer._cursor("2000-01-01")
    cursor.mkdir(parents=True)
    with pytest.raises(ArchiveRangeError) as error:
        reconcile(owner, "pending")
    assert error.value.stage is BatchStage.CURSOR and error.value.extent is RangeExtent.COMMITTED
    day = owner.writer.directory / "2000-01-01.jsonl"
    original = day.read_bytes()
    cursor.rmdir()
    assert [row["message_id"] for row in messages(day)] == ["old", "new"]
    assert owner.pending_count() == 1
    owner = store(tmp_path, native_module)
    monkeypatch.setattr(NativeArchiveBatchWriter, "prepare", forbidden)
    reconcile(owner, "pending")
    assert day.read_bytes() == original and owner.writer.last_bytes == 0 and owner.pending_count() == 0


def test_native_batch_rejects_later_invalid_digest_before_first_file(tmp_path, native_module):
    first = native_module.probe_archive_range((str(tmp_path), "2000-01-01"))[4]
    second = native_module.probe_archive_range((str(tmp_path), "2000-01-02"))[4]
    content = b"synthetic\n"
    digest = hashlib.sha256(content).hexdigest()
    result = native_module.publish_archive_batch((str(tmp_path), (
        ("2000-01-01", first, digest, content), ("2000-01-02", second, "0" * 64, content),
    )))
    assert result[0] == BatchStage.VALIDATION and result[1] == 1 and result[2][0] == RangeCode.INVALID and not result[4]
    assert not (tmp_path / "data" / "conversation-history").exists()


def test_archive_batch_contract_is_required_for_new_resident(tmp_path):
    previous = SimpleNamespace(ARCHIVE_RANGE_ENABLED=1, probe_archive_range=lambda _: None,
                               publish_archive_range=lambda _: None)
    with pytest.raises(RuntimeError, match="native archive range contract unavailable"):
        NativeArchiveBatchWriter(tmp_path, previous)


def test_multiday_archive_joins_one_native_batch_receipt(tmp_path, native_module, monkeypatch):
    owner = ready(tmp_path, native_module)
    data = batch("both-days", "current", ["today", "tomorrow"])
    data["records"][1]["timestamp"] = "2000-01-02T12:00:00+00:00"
    owner.stage(data)
    calls = []
    real = owner._range_writer._native
    def observed(value):
        calls.append(tuple(part[0] for part in value[1]))
        return real.publish_archive_batch(value)
    monkeypatch.setattr(owner._range_writer, "_native", SimpleNamespace(
        probe_archive_range=real.probe_archive_range, probe_archive_cursor=real.probe_archive_cursor,
        publish_archive_batch=observed))
    reconcile(owner, "both-days")
    assert calls == [("2000-01-01", "2000-01-02")]
    assert owner.pending_count() == 0
    for day in calls[0]:
        assert native_module.probe_archive_cursor((str(tmp_path), day))[1] is True


def test_native_cursor_consumes_previous_python_schema(tmp_path, native_module):
    owner = ready(tmp_path, native_module)
    day = owner.writer.path.stem
    boundary = native_module.probe_archive_range((str(tmp_path), day))[4]
    cursor = owner._range_writer._cursor(day)
    cursor.parent.mkdir(parents=True)
    cursor.write_text(json.dumps({"schema_version": 1, "boundary": boundary}), encoding="utf-8")
    actual, known = native_module.probe_archive_cursor((str(tmp_path), day))
    assert known is True and actual[4] == boundary
