"""Native encrypted archive ledger and portable-format interoperability."""
from __future__ import annotations

import hashlib
import json

import pytest

from pal.foundation.encryption import EncryptedJsonEnvelopeCodec
from pal.memory.persistence.archive import HistoryArchiveStore
from pal.memory.persistence.checkpoint import atomic_json
from pal.memory.persistence.conversation import ConversationTextJournal
from pal.memory.persistence.native_archive_outbox import NativeArchiveOutbox, OutboxCode, OutboxDataError, OutboxExtent, OutboxIOError, OutboxState, OutboxMode
from pal.memory.persistence.native_archive_plan import ArchiveDisposition, NativeArchivePlanner
from pal.memory.persistence.native_archive_range import NativeArchiveBatchWriter, ArchiveRangeError, BatchStage, RangeCode
from tests.test_native_archive_plan import batch
from tests.test_native_live_bridge import native_module  # noqa: F401


PURPOSE = "pal_resident_history_outbox_v1"


def filename(operation):
    return hashlib.sha256(operation.encode("utf-8")).hexdigest() + ".json"


def directory(root):
    return root / "data" / "core" / "history-outbox"


def key_path(root):
    return root / "data" / "security" / "runtime_state.key"


def test_empty_native_inventory_does_not_provision_key_or_directory(tmp_path, native_module):
    owner = NativeArchiveOutbox(tmp_path, native_module)
    assert owner.inventory() == () and owner.read_all() == []
    assert not owner.exists(filename("absent"))
    with pytest.raises(FileNotFoundError):
        owner.read(filename("absent"))
    assert not key_path(tmp_path).exists() and not directory(tmp_path).exists()


def test_native_and_portable_outbox_roundtrip_same_envelope_and_json(tmp_path, native_module):
    portable = EncryptedJsonEnvelopeCodec(tmp_path, PURPOSE)
    old = batch("old", "current", ["中文"])
    old["opaque"] = {"integer": 2**100, "null": None, "value": [True, "🙂"]}
    path = directory(tmp_path) / filename("old")
    atomic_json(path, {"schema_version": 1, "ciphertext": portable.encrypt(old)})
    owner = NativeArchiveOutbox(tmp_path, native_module)
    assert owner.read(filename("old")) == old
    assert owner.read_all() == [(filename("old"), old)]
    new = {**old, "operation_id": "new", "state": "committed"}
    owner.write(new)
    raw = json.loads((directory(tmp_path) / filename("new")).read_bytes())
    assert set(raw) == {"schema_version", "ciphertext"} and raw["schema_version"] == 1
    assert portable.decrypt(raw["ciphertext"]) == new
    assert owner.inventory() == tuple(sorted((filename("old"), filename("new"))))
    owner.synchronize()
    owner.retire(filename("old"))
    assert not path.exists() and owner.read_all() == [(filename("new"), new)]


def test_native_outbox_does_not_inherit_secret_store_16mib_limit(tmp_path, native_module):
    owner = NativeArchiveOutbox(tmp_path, native_module)
    authored = {"operation_id": "large", "data": "x" * (16 * 1024 * 1024 + 1)}
    name = filename("large")
    owner.write(authored)
    try:
        assert owner.read(name) == authored
        outer = json.loads((directory(tmp_path) / name).read_bytes())
        assert EncryptedJsonEnvelopeCodec(tmp_path, PURPOSE).decrypt(outer["ciphertext"]) == authored
    finally:
        owner.retire(name)


def test_corrupt_inventory_authentication_is_atomic_and_missing_key_is_not_recreated(tmp_path, native_module):
    owner = NativeArchiveOutbox(tmp_path, native_module)
    owner.write(batch("one", "current", ["a"]))
    owner.write(batch("two", "current", ["b"]))
    path = directory(tmp_path) / filename("two")
    outer = json.loads(path.read_bytes())
    token = outer["ciphertext"]
    outer["ciphertext"] = token[:35] + ("A" if token[35] != "A" else "B") + token[36:]
    atomic_json(path, outer)
    evidence = path.read_bytes()
    with pytest.raises(OutboxDataError) as error:
        owner.read_all()
    assert error.value.code is OutboxCode.AUTHENTICATION
    assert path.read_bytes() == evidence
    key_path(tmp_path).unlink()
    reopened = NativeArchiveOutbox(tmp_path, native_module)
    with pytest.raises(ValueError, match="master key"):
        reopened.write(batch("new", "current", ["c"]))
    assert not key_path(tmp_path).exists() and path.read_bytes() == evidence
    assert len(reopened.inventory()) == 2


def test_native_outbox_refuses_invalid_name_and_reports_rename_failure(tmp_path, native_module):
    owner = NativeArchiveOutbox(tmp_path, native_module)
    with pytest.raises(OutboxDataError):
        owner.exists("../foreign.json")
    target = directory(tmp_path) / filename("obstructed")
    # First provision the existing deployment key, then obstruct rename in
    # the private fixture. No unrelated file operation is involved.
    owner.write(batch("initial", "current", []))
    target.mkdir()
    with pytest.raises(OutboxIOError) as error:
        owner.write(batch("obstructed", "current", []))
    assert error.value.extent is OutboxExtent.NOT_APPLIED
    assert target.is_dir() and not list(directory(tmp_path).glob("*.tmp"))


def store(root, module):
    return HistoryArchiveStore(root, ConversationTextJournal(root), planner=NativeArchivePlanner(module),
                               range_writer=NativeArchiveBatchWriter(root, module), outbox=NativeArchiveOutbox(root, module))


def reconcile(owner, *ids):
    snapshot = {"modules": {"memory": {"payload": {"history_root": {"incarnation": "current"}}}}}
    owner.reconcile(snapshot, live_rows=[], compact_ids=frozenset(ids))


def test_native_outbox_is_the_actual_archive_task_storage_after_cut(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["old"]))
    reconcile(owner, "initial")
    assert owner.pending_count() == 0 and owner.codec is None
    def forbidden(*args, **kwargs):
        pytest.fail("native archive task reentered portable outbox crypto or atomic JSON")
    monkeypatch.setattr(EncryptedJsonEnvelopeCodec, "encrypt", forbidden)
    monkeypatch.setattr(EncryptedJsonEnvelopeCodec, "decrypt", forbidden)
    monkeypatch.setattr("pal.memory.persistence.archive.atomic_json", forbidden)
    monkeypatch.setattr("pal.memory.persistence.archive._sync_directory", forbidden)
    authored = batch("new", "current", ["new"])
    authored["records"][0]["timestamp"] = "2000-01-02T12:00:00+00:00"
    authored["opaque"] = {"huge": 2**100, "text": 'escaped " quote'}
    owner.stage(authored)
    monkeypatch.setattr(owner._range_writer, "prepare", forbidden)
    monkeypatch.setattr(owner._range_writer, "commands", forbidden)
    assert owner._read(owner._path("new"))["range_task_version"] == 1
    cursor = owner._range_writer._cursor("2000-01-02")
    cursor.unlink(missing_ok=True)
    # The complete native reconciliation now owns promotion and the calendar
    # task in one call. Inject the same physical cursor failure before it.
    cursor.mkdir(parents=True)
    with monkeypatch.context() as patch:
        patch.setattr(owner, "_write", forbidden)
        patch.setattr(owner._outbox, "_decode", forbidden)
        patch.setattr(owner._outbox, "read_inventory", forbidden)
        patch.setattr(owner._planner, "plan_authenticated", forbidden)
        patch.setattr(owner, "_retire", forbidden)
        with pytest.raises(OSError, match="archive batch cursor"):
            reconcile(owner, "new")
    plan = owner._read(owner._path("new"))
    assert plan["range_plan"]["ranges"] and plan["state"] == "committed"
    assert plan["opaque"] == authored["opaque"]
    cursor.rmdir()
    # An existing immutable plan must not probe this invalid old cursor.
    cursor.write_bytes(b"invalid previous cursor")
    path = owner.writer.directory / "2000-01-02.jsonl"
    before = path.read_bytes()
    reopened = store(tmp_path, native_module)
    monkeypatch.setattr(reopened, "_write", forbidden)
    monkeypatch.setattr(reopened._outbox, "_decode", forbidden)
    monkeypatch.setattr(reopened._outbox, "read_inventory", forbidden)
    monkeypatch.setattr(reopened._planner, "plan_authenticated", forbidden)
    monkeypatch.setattr(reopened, "_retire", forbidden)
    monkeypatch.setattr(reopened._range_writer, "prepare", forbidden)
    monkeypatch.setattr(reopened._range_writer, "commands", forbidden)
    monkeypatch.setattr(reopened._range_writer, "_prepare_boundary", forbidden)
    reconcile(reopened, "new")
    assert reopened.pending_count() == 0 and reopened.writer.last_bytes == 0 and path.read_bytes() == before


def test_repeated_native_stage_rejoins_even_pre_range_task(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    authored = batch("first", "current", ["a"])
    owner.stage(authored)
    assert "range_version" not in owner._read(owner._path("first"))
    ciphertext = owner._path("first").read_bytes()

    def forbidden(*args, **kwargs):
        pytest.fail("native repeated stage reentered Python read/write/sync")

    monkeypatch.setattr(owner._outbox, "read", forbidden)
    monkeypatch.setattr(owner._outbox, "write", forbidden)
    monkeypatch.setattr(owner._outbox, "synchronize", forbidden)
    monkeypatch.setattr(owner._range_writer, "layout_ready", forbidden)
    owner.stage(authored)
    assert owner._path("first").read_bytes() == ciphertext
    assert owner.pending_count() == 1
    with pytest.raises(OutboxDataError) as conflict:
        owner.stage(batch("first", "current", ["different"]))
    assert conflict.value.code is OutboxCode.CONFLICT
    assert owner._path("first").read_bytes() == ciphertext


def test_existing_range_task_without_new_marker_keeps_explicit_legacy_path(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["first"]))
    reconcile(owner, "initial")
    legacy = batch("legacy-range", "current", ["second"], state="committed")
    legacy["range_version"] = 1
    legacy["range_plan"] = owner._range_writer.prepare(owner.writer, legacy)
    owner._outbox.write(legacy)

    def forbidden(*args):
        pytest.fail("legacy range task was reinterpreted as a native task")

    monkeypatch.setattr(owner._outbox, "complete_calendar", forbidden)
    reconcile(owner, "legacy-range")
    assert owner.pending_count() == 0
    assert owner.writer.contains_rows(legacy["records"])



def test_native_calendar_plan_writes_portable_header_and_opaque_rows_without_reencoding(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["first"]))
    reconcile(owner, "initial")
    authored = batch("multiday", "current", ["one", "two", "three", "four"])
    for row, stamp in zip(authored["records"], ("2000-01-02T12:00:00+00:00",
                                                "2000-01-03T12:00:00+00:00", None,
                                                "2000-01-02T13:00:00+00:00"), strict=True):
        row["timestamp"] = stamp
        row["opaque"] = {"integer": 2**100, "unicode": "中文🙂", "escaped": 'braces {[}] " \n'}
    owner.stage(authored)
    from pal.memory.persistence import native_archive_range
    def forbidden(*args):
        pytest.fail("native task reentered Python plan, header or digest authoring")
    cursor = owner._range_writer._cursor("2000-01-03")
    cursor.mkdir(parents=True)
    with monkeypatch.context() as patch:
        patch.setattr(native_archive_range, "_encode", forbidden)
        patch.setattr(native_archive_range, "_digest", forbidden)
        patch.setattr(owner._range_writer, "_content", forbidden)
        with pytest.raises(OSError, match="archive batch cursor"):
            reconcile(owner, "multiday")
    task = owner._read(owner._path("multiday"))
    plan = task["range_plan"]
    partitions = owner._range_writer._partitions(owner.writer, task)
    expected = {}
    for partition in plan["ranges"]:
        day = partition["day"]
        base = native_archive_range._boundary(partition["base"])
        content = owner._range_writer._content(owner.writer, day, partitions[day], base, plan["recorded_at"])
        assert partition["digest"] == hashlib.sha256(content).hexdigest() and partition["size"] == len(content)
        expected[day] = content
    cursor.rmdir()
    reopened = store(tmp_path, native_module)
    with monkeypatch.context() as patch:
        patch.setattr(reopened._range_writer, "_prepare_boundary", forbidden)
        patch.setattr(reopened._range_writer, "_content", forbidden)
        patch.setattr(native_archive_range, "_digest", forbidden)
        patch.setattr(native_archive_range, "_encode", forbidden)
        reconcile(reopened, "multiday")
    assert reopened.pending_count() == 0
    for day, content in expected.items():
        assert (reopened.writer.directory / (day + ".jsonl")).read_bytes() == content



@pytest.mark.parametrize("damage", [False, True])
def test_rejoin_prior_native_header_and_plan_order(tmp_path, native_module, damage):
    """An interrupted v1 ordered-JSON writer may already have published a prefix."""
    import time
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["first"]))
    reconcile(owner, "initial")
    task = batch("old-native", "current", ["second"], state="committed")
    task.update(range_version=1, range_task_version=1)
    day = "2000-01-02"
    task["records"][0]["timestamp"] = day + "T12:00:00+00:00"
    plan = owner._range_writer.prepare(owner.writer, task)
    part, = plan["ranges"]
    header = dict(type="header", schema_version=2, kind="daily_dialogue", date=day, timezone="UTC",
                  recorded_at=plan["recorded_at"], redaction="recognizable_credentials")
    head = json.dumps(header, separators=(",", ":")).encode() + b"\n"
    row = json.dumps(task["records"][0], sort_keys=True, separators=(",", ":")).encode() + b"\n"
    digest = hashlib.sha256(head + row).hexdigest()
    old = dict(day=day, base=part["base"], size=len(head + row), digest="0" * 64 if damage else digest)
    raw = json.dumps(task, sort_keys=True, separators=(",", ":"))[:-1] + ',"range_plan":' + json.dumps(
        dict(recorded_at=plan["recorded_at"], ranges=[old]), separators=(",", ":")) + "}"
    outbox = owner._outbox
    outbox._check(outbox._bind(write=True).write(("old-native", raw.encode(), int(time.time()))), committed=True)
    path = owner.writer.directory / (day + ".jsonl")
    path.write_bytes(head[:19])
    reopened = store(tmp_path, native_module)
    if damage:
        with pytest.raises(OutboxDataError):
            reconcile(reopened, "old-native")
        assert reopened.pending_count() == 1 and path.read_bytes() == head[:19]
    else:
        reconcile(reopened, "old-native")
        assert reopened.pending_count() == 0 and path.read_bytes() == head + row


def test_native_calendar_rejoins_preexisting_versioned_plan(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["first"]))
    reconcile(owner, "initial")
    prior = batch("versioned", "current", ["second"], state="committed")
    prior["range_version"] = 1
    prior["range_task_version"] = 1
    prior["range_plan"] = owner._range_writer.prepare(owner.writer, prior)
    owner._outbox.write(prior)
    from pal.memory.persistence import native_archive_range

    def forbidden(*args):
        pytest.fail("versioned task rematerialized canonical archive rows")

    monkeypatch.setattr(native_archive_range, "_encode", forbidden)
    monkeypatch.setattr(owner._range_writer, "_prepare_boundary", forbidden)
    reconcile(owner, "versioned")
    assert owner.pending_count() == 0
    assert owner.writer.contains_rows(prior["records"])



def test_native_promotion_durably_binds_checkpoint_before_calendar_and_rejoins_without_summary(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["first"]))
    reconcile(owner, "initial")
    authored = batch("promotion", "current", ["second"])
    authored["records"][0]["opaque"] = {"huge": 2**10000, "escaped": "a\nb", "float": float("inf")}
    owner.stage(authored)
    expected = owner._outbox.read_inventory()[0][2]
    checkpoint = owner._outbox.checkpoint("current", set(), frozenset({"promotion"}))
    (entry,) = owner._outbox.classify(checkpoint)
    assert entry.mode is OutboxMode.CALENDAR and entry.state is OutboxState.PREPARED
    assert entry.disposition is ArchiveDisposition.PUBLISH and entry.cold_payload is None
    assert entry.digest == hashlib.sha256(expected).hexdigest()
    with pytest.raises(OutboxDataError):
        owner._outbox.promote(entry.name, entry.digest, ("current", (), ()))
    with pytest.raises(OutboxDataError):
        owner._outbox.promote(entry.name, entry.digest, ("current", (("current", "second"),), ("promotion",)))
    assert owner._outbox.read_inventory()[0][2] == expected

    # Actual native boundary refusal after promotion: a missing layout
    # authority cannot be repaired implicitly by the calendar task.
    layout = tmp_path / "data" / "core" / "history-layout.json"
    layout_bytes = layout.read_bytes()
    layout.unlink()
    try:
        with pytest.raises(OutboxDataError):
            reconcile(owner, "promotion")
    finally:
        layout.write_bytes(layout_bytes)
    raw = owner._outbox.read_inventory()[0][2]
    assert raw == expected.replace(b'"state":"prepared"', b'"state":"committed"', 1)
    with pytest.raises(OutboxIOError) as stale:
        owner._outbox.retire_expected(entry.name, entry.digest)
    assert stale.value.code is OutboxCode.STALE
    reopened = store(tmp_path, native_module)
    # The original checkpoint may have lost the compact summary in a
    # subsequent compaction. The durable committed task remains authoritative.
    reconcile(reopened)
    assert reopened.pending_count() == 0
    records = [json.loads(line) for line in (reopened.writer.directory / "2000-01-01.jsonl").read_bytes().splitlines()]
    assert records[-1]["opaque"] == authored["records"][0]["opaque"]


def test_authenticated_native_inventory_returns_only_cold_exception_bodies(tmp_path, native_module):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["first"]))
    reconcile(owner, "initial")
    for operation, source, state, ids in (
        ("active", "current", "prepared", ["live"]),
        ("archive", "current", "prepared", ["old"]),
        ("orphan", "previous", "prepared", ["late"]),
        ("overlap", "current", "committed", ["bad"]),
    ):
        value = batch(operation, source, ids, state=state)
        value["range_version"] = 1
        value["range_task_version"] = 1
        owner._outbox.write(value)
    checkpoint = owner._outbox.checkpoint("current", {("current", "live"), ("current", "bad")}, frozenset({"archive"}))
    entries = {entry.operation: entry for entry in owner._outbox.classify(checkpoint)}
    assert entries["active"].disposition is ArchiveDisposition.RETIRE_COVERED
    assert entries["archive"].disposition is ArchiveDisposition.PUBLISH
    assert entries["overlap"].disposition is ArchiveDisposition.OVERLAP
    assert entries["orphan"].disposition is ArchiveDisposition.VERIFY_PUBLISHED
    assert entries["orphan"].cold_payload["records"][0]["message_id"] == "late"
    assert all(entry.cold_payload is None for name, entry in entries.items() if name != "orphan")



def test_native_stage_and_reset_target_own_durable_fields(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("layout", "current", ["old"]))
    reconcile(owner, "layout")
    authored = batch("reset", "current", ["row"], kind="reset")
    authored["records"][0]["opaque"] = {"huge": 2**10000, "nested": ["\n", '"']}
    original_read = owner._outbox.read_inventory

    def forbidden(*args, **kwargs):
        pytest.fail("native stage or reset target reentered old Python authority")

    with monkeypatch.context() as patch:
        patch.setattr(owner, "_write", forbidden)
        patch.setattr(owner, "_read", forbidden)
        patch.setattr(owner._range_writer, "layout_ready", forbidden)
        owner.stage(authored)
        raw = original_read()[0][2]
        assert b'"range_task_version":1' in raw and b'"state":"prepared"' in raw
        owner.stage(authored)
        assert original_read()[0][2] == raw
        owner.set_reset_target("reset", "new")
        revised = original_read()[0][2]
        assert revised == raw.replace(b'"target_incarnation":null', b'"target_incarnation":"new"', 1)
        owner.set_reset_target("reset", "new")
        assert original_read()[0][2] == revised
        with pytest.raises(OutboxDataError):
            owner.set_reset_target("reset", "current")
        with pytest.raises(OutboxDataError):
            owner.stage({**authored, "range_version": 1})
    checkpoint = owner._outbox.checkpoint("new", set(), frozenset())
    (entry,) = owner._outbox.classify(checkpoint)
    assert entry.disposition is ArchiveDisposition.PUBLISH
    owner._outbox.promote(entry.name, entry.digest, checkpoint)
    with pytest.raises(OutboxDataError) as conflict:
        owner.set_reset_target("reset", "another")
    assert conflict.value.code is OutboxCode.CONFLICT
    owner.set_reset_target("reset", "new")



def test_native_calendar_owns_cold_boundary_without_python_history_scan(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["old"]))
    reconcile(owner, "initial")
    day = owner.writer.directory / "2000-01-01.jsonl"

    def forbidden(*args, **kwargs):
        pytest.fail("native calendar reentered Python file boundary or validation")

    monkeypatch.setattr(ConversationTextJournal, "record_path", forbidden)
    monkeypatch.setattr(owner._range_writer, "_prepare_boundary", forbidden)
    monkeypatch.setattr(owner._range_writer, "_validate_existing", forbidden)
    monkeypatch.setattr(owner._range_writer, "_probe", forbidden)
    monkeypatch.setattr(owner._range_writer, "layout_ready", forbidden)
    owner.stage(batch("adopt", "current", ["new"]))
    reconcile(owner, "adopt")
    previous = day.read_bytes()
    with day.open("ab") as stream:
        stream.write(b'{"type":"message","conversation_id":[],"message_id":"bad"}\n')
    external = day.read_bytes()
    owner.stage(batch("changed", "current", ["later"]))
    with pytest.raises(ArchiveRangeError) as error:
        reconcile(owner, "changed")
    assert error.value.stage is BatchStage.BOUNDARY and error.value.code is RangeCode.INVALID
    pending = owner._read(owner._path("changed"))
    assert pending["state"] == "committed" and "range_plan" not in pending
    assert day.read_bytes() == external
    day.write_bytes(previous)  # private fixture repairs the external change
    reconcile(owner)
    assert owner.pending_count() == 0
    assert day.read_bytes().startswith(previous)
    records = [json.loads(line) for line in day.read_bytes().splitlines()]
    assert [record["message_id"] for record in records if record["type"] == "message"] == ["old", "new", "later"]



def test_native_archive_uses_authenticated_timezone_and_exact_day_without_python(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["old"]))
    reconcile(owner, "initial")
    authored = batch("timezone", "current", ["a", "b", "c"])
    authored["timezone"] = "America/New_York"
    for row, stamp in zip(authored["records"], ("2024-07-01T03:59:59Z", "2024-07-01T04:00:00Z", "ambiguous"), strict=True):
        row["timestamp"] = stamp
    owner.stage(authored)

    def forbidden(*args, **kwargs):
        pytest.fail("native archive reentered Python date/timezone conversion")

    monkeypatch.setattr(ConversationTextJournal, "record_path", forbidden)
    monkeypatch.setattr("pal.memory.persistence.conversation.ZoneInfo", forbidden)
    reconcile(owner, "timezone")
    assert owner.pending_count() == 0
    for day, identity in (("2024-06-30", "a"), ("2024-07-01", "b"), ("undated", "c")):
        records = [json.loads(line) for line in (owner.writer.directory / (day + ".jsonl")).read_bytes().splitlines()]
        assert records[0]["timezone"] == "America/New_York"
        assert records[1]["message_id"] == identity
    bad = batch("bad-zone", "current", ["bad"])
    bad["timezone"] = "No/Such/Zone"
    owner.stage(bad)
    with pytest.raises(OutboxDataError) as error:
        reconcile(owner, "bad-zone")
    assert error.value.code is OutboxCode.INVALID_TIMEZONE
    pending = owner._read(owner._path("bad-zone"))
    assert pending["state"] == "committed" and "range_plan" not in pending


def test_native_late_archive_proof_does_not_materialize_daily_history(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["old", "中文"]))
    reconcile(owner, "initial")
    path = owner.writer.directory / "2000-01-01.jsonl"
    original = path.read_bytes()
    owner.stage(batch("late", "current", ["old", "中文"]))
    next_snapshot = {"modules": {"memory": {"payload": {"history_root": {"incarnation": "next"}}}}}

    def forbidden(*args, **kwargs):
        pytest.fail("native delayed archive proof reentered Python daily row reader")

    monkeypatch.setattr(ConversationTextJournal, "_load", forbidden)
    monkeypatch.setattr(ConversationTextJournal, "contains_rows", forbidden)
    monkeypatch.setattr(ConversationTextJournal, "record_path", forbidden)
    monkeypatch.setattr(owner._outbox, "contains_published", forbidden)
    monkeypatch.setattr(owner._outbox, "retire_expected", forbidden)
    owner.reconcile(next_snapshot, live_rows=[], compact_ids=frozenset())
    assert owner.pending_count() == 0
    assert path.read_bytes() == original

    owner.stage(batch("unknown", "current", ["not-published"]))
    with pytest.raises(ValueError, match="ownership cannot be established"):
        owner.reconcile(next_snapshot, live_rows=[], compact_ids=frozenset())
    assert owner.pending_count() == 1
    assert path.read_bytes() == original


def test_native_membership_refuses_corruption_and_never_counts_torn_tail(tmp_path, native_module):
    owner = store(tmp_path, native_module)
    assert owner._outbox.contains_published(owner.writer, ())
    assert not owner._outbox.contains_published(owner.writer, batch("a", "current", ["missing"])["records"])
    assert not owner.writer.directory.exists()
    owner.stage(batch("initial", "current", ["中文"]))
    reconcile(owner, "initial")
    path = owner.writer.directory / "2000-01-01.jsonl"
    original = path.read_bytes()
    extra = json.dumps({"type": "message", "conversation_id": "current", "message_id": "tail"}).encode()
    path.write_bytes(original + extra)
    known = batch("later", "current", ["中文"])["records"]
    torn = batch("later", "current", ["tail"])["records"]
    assert owner._outbox.contains_published(owner.writer, known)
    assert not owner._outbox.contains_published(owner.writer, torn)
    path.write_bytes(original + extra + b"\nnot-json\n")
    with pytest.raises(ValueError, match="daily conversation"):
        owner._outbox.contains_published(owner.writer, known)
    assert path.read_bytes() == original + extra + b"\nnot-json\n"


def test_native_membership_matches_portable_selected_days_and_respects_writer_fence(tmp_path, native_module):
    import fcntl
    import os

    owner = store(tmp_path, native_module)
    authored = batch("initial", "current", ['中文"quote', "two", "undated"])
    for row, stamp in zip(authored["records"], ("2024-01-01T00:00:00Z", "2024-01-02T00:00:00Z", ""), strict=True):
        row["timestamp"] = stamp
    authored["records"][0]["text"] = "x" * 70_000  # exercise complete lines crossing read chunks
    owner.stage(authored)
    reconcile(owner, "initial")
    rows = authored["records"]
    for values in (rows, rows[::-1], [rows[0], rows[0]], [*rows, {**rows[0], "message_id": "absent"}]):
        assert owner._outbox.contains_published(owner.writer, values) == owner.writer.contains_rows(values)
    fd = os.open(owner.writer.directory, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        with pytest.raises(ArchiveRangeError) as error:
            owner._outbox.contains_published(owner.writer, rows)
        assert error.value.code is RangeCode.BUSY
    finally:
        os.close(fd)


def test_current_inventory_is_reconciled_in_one_native_call(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["first"]))
    reconcile(owner, "initial")
    for op, identity in (("one", "record-one"), ("two", "record-two")):
        owner.stage(batch(op, "current", [identity]))
    before = owner._outbox.reconcile_current
    calls = []

    def joined(*args, **kwargs):
        calls.append(1)
        return before(*args, **kwargs)

    def forbidden(*args, **kwargs):
        pytest.fail("current archive reconciliation reentered a Python task decision or body converter")

    monkeypatch.setattr(owner._outbox, "reconcile_current", joined)
    for method in ("classify", "promote", "complete_calendar", "contains_published", "retire_expected", "_decode"):
        monkeypatch.setattr(owner._outbox, method, forbidden)
    monkeypatch.setattr(owner, "_reconcile_legacy_entry", forbidden)
    reconcile(owner, "one", "two")
    assert calls == [1]
    assert owner.pending_count() == 0
    assert owner.writer.contains_rows(batch("fixture", "current", ["record-one", "record-two"])["records"])


def test_current_reconciliation_preserves_order_of_existing_legacy_plan(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["first"]))
    reconcile(owner, "initial")
    legacy = batch("legacy", "current", ["second"], state="committed")
    legacy["range_version"] = 1
    legacy["range_plan"] = owner._range_writer.prepare(owner.writer, legacy)
    owner._outbox.write(legacy)
    owner.stage(batch("current", "current", ["third"]))
    original = owner._reconcile_legacy_entry
    seen = []

    def legacy_only(entry, *args):
        seen.append(entry.operation)
        assert entry.mode is OutboxMode.RANGES
        return original(entry, *args)

    monkeypatch.setattr(owner, "_reconcile_legacy_entry", legacy_only)
    reconcile(owner, "current")
    assert seen == ["legacy"]
    assert owner.pending_count() == 0
    path = owner.writer.directory / "2000-01-01.jsonl"
    records = [json.loads(line) for line in path.read_bytes().splitlines()]
    assert [row["message_id"] for row in records if row["type"] == "message"] == ["first", "second", "third"]


def test_current_inventory_refuses_invalid_record_before_any_promotion(tmp_path, native_module):
    owner = store(tmp_path, native_module)
    owner.stage(batch("initial", "current", ["first"]))
    reconcile(owner, "initial")
    owner.stage(batch("valid", "current", ["second"]))
    before = owner._path("valid").read_bytes()
    path = owner.writer.directory / "2000-01-01.jsonl"
    old_rows = path.read_bytes()
    invalid = directory(tmp_path) / filename("invalid")
    invalid.write_bytes(b"invalid encrypted record")
    with pytest.raises(OutboxDataError):
        reconcile(owner, "valid")
    assert owner._path("valid").read_bytes() == before
    assert path.read_bytes() == old_rows
    assert invalid.read_bytes() == b"invalid encrypted record"
