"""Native encrypted archive ledger and portable-format interoperability."""
from __future__ import annotations

import hashlib
import json

import pytest

from pal.foundation.encryption import EncryptedJsonEnvelopeCodec
from pal.memory.persistence.archive import HistoryArchiveStore
from pal.memory.persistence.checkpoint import atomic_json
from pal.memory.persistence.conversation import ConversationTextJournal
from pal.memory.persistence.native_archive_outbox import NativeArchiveOutbox, OutboxCode, OutboxDataError, OutboxExtent, OutboxIOError
from pal.memory.persistence.native_archive_plan import NativeArchivePlanner
from pal.memory.persistence.native_archive_range import NativeArchiveBatchWriter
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
    owner.stage(batch("new", "current", ["new"]))
    with monkeypatch.context() as patch:
        def fail_retire(*args):
            raise OSError("retirement unavailable")
        patch.setattr(owner, "_retire", fail_retire)
        with pytest.raises(OSError, match="retirement unavailable"):
            reconcile(owner, "new")
    plan = owner._read(owner._path("new"))
    assert plan["range_plan"]["ranges"] and plan["state"] == "committed"
    path = owner.writer.path
    before = path.read_bytes()
    reopened = store(tmp_path, native_module)
    reconcile(reopened, "new")
    assert reopened.pending_count() == 0 and reopened.writer.last_bytes == 0 and path.read_bytes() == before


def test_repeated_native_stage_rejoins_even_pre_range_task(tmp_path, native_module, monkeypatch):
    owner = store(tmp_path, native_module)
    authored = batch("first", "current", ["a"])
    owner.stage(authored)
    assert "range_version" not in owner._read(owner._path("first"))
    calls = []
    original = owner._outbox.synchronize
    def joined():
        calls.append(True)
        original()
    monkeypatch.setattr(owner._outbox, "synchronize", joined)
    owner.stage(authored)
    assert calls == [True]
    assert owner.pending_count() == 1
