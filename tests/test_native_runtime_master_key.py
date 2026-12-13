"""Native resident storage owns the shared master without a Python byte handoff."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import stat
from threading import Barrier

import pytest

from pal.foundation import encryption
from pal.memory.persistence.journal_wire import JournalCode, MappedJournalError
from pal.memory.persistence.mapped_journal import MappedJournalStore
from pal.memory.persistence.native_journal import NativeMappedJournalStore
from pal.memory.persistence.native_archive_outbox import NativeArchiveOutbox, OutboxCode, OutboxDataError, OutboxIOError
from tests.test_mapped_resident_journal import snapshot
from tests.test_native_archive_plan import batch
from tests.test_native_archive_outbox import directory, filename, key_path, PURPOSE
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("async_mode", [False, True])
def test_native_archive_and_journal_bind_existing_master_without_python_key_access(tmp_path, native_module, monkeypatch, async_mode):
    root = tmp_path / "native"
    value = batch("native", "current", ["row"])

    def forbidden(*args, **kwargs):
        pytest.fail("native persistence crossed Python's master-key helper")

    with monkeypatch.context() as patch:
        patch.setattr(encryption, "_load_or_create_runtime_master_key", forbidden)
        patch.setattr(encryption, "_read_runtime_master_key", forbidden)
        # Creating the native journal owns the shared deployment key.
        journal = NativeMappedJournalStore(root, native_module, async_mode=async_mode)
        journal.close()
        archive = NativeArchiveOutbox(root, native_module)
        archive.write(value)
        assert archive.read(filename("native")) == value
    assert stat.S_IMODE(key_path(root).stat().st_mode) == 0o600
    assert stat.S_IMODE(key_path(root).parent.stat().st_mode) == 0o700
    before = key_path(root).read_bytes()
    assert len(encryption._read_runtime_master_key(key_path(root))) == 32
    outer = json.loads((directory(root) / filename("native")).read_bytes())
    assert encryption.EncryptedJsonEnvelopeCodec(root, PURPOSE).decrypt(outer["ciphertext"]) == value
    native = NativeMappedJournalStore(root, native_module)
    assert native.save(snapshot())
    native.close()
    assert MappedJournalStore(root).read() == snapshot()
    assert key_path(root).read_bytes() == before


def test_missing_shared_master_refuses_rekey_across_resident_domains(tmp_path, native_module):
    journal_root = tmp_path / "journal"
    journal = NativeMappedJournalStore(journal_root, native_module)
    assert journal.save(snapshot())
    journal.close()
    head = journal_root / "data/core/resident_state.v2.head"
    durable = head.read_bytes()
    key_path(journal_root).unlink()  # deliberately damaged private fixture
    archive = NativeArchiveOutbox(journal_root, native_module)
    with pytest.raises(OutboxDataError) as refused:
        archive.write(batch("new", "current", ["row"]))
    assert refused.value.code is OutboxCode.MASTER_KEY
    assert not key_path(journal_root).exists() and head.read_bytes() == durable

    archive_root = tmp_path / "archive"
    archive = NativeArchiveOutbox(archive_root, native_module)
    archive.write(batch("existing", "current", ["row"]))
    record = directory(archive_root) / filename("existing")
    evidence = record.read_bytes()
    key_path(archive_root).unlink()
    with pytest.raises(MappedJournalError) as missing:
        NativeMappedJournalStore(archive_root, native_module)
    assert missing.value.code is JournalCode.AUTHENTICATION
    assert not key_path(archive_root).exists() and record.read_bytes() == evidence


def test_portable_and_native_first_use_race_reads_one_key(tmp_path, native_module):
    root = tmp_path / "race"
    start = Barrier(2)
    value = batch("race", "current", ["row"])

    def native():
        start.wait(timeout=5)
        NativeArchiveOutbox(root, native_module).write(value)

    def portable():
        start.wait(timeout=5)
        encryption._load_or_create_runtime_master_key(root)

    with ThreadPoolExecutor(max_workers=2) as workers:
        a, b = workers.submit(native), workers.submit(portable)
        a.result(timeout=10)
        b.result(timeout=10)
    outer = json.loads((directory(root) / filename("race")).read_bytes())
    assert encryption.EncryptedJsonEnvelopeCodec(root, PURPOSE).decrypt(outer["ciphertext"]) == value
    assert tuple(p.name for p in key_path(root).parent.iterdir()) == ("runtime_state.key",)


def test_native_master_does_not_replace_invalid_or_indirect_key(tmp_path, native_module):
    root = tmp_path / "malformed"
    path = key_path(root)
    path.parent.mkdir(parents=True)
    path.write_bytes(b"not a deployment key")
    with pytest.raises(OutboxDataError) as malformed:
        NativeArchiveOutbox(root, native_module).write(batch("new", "current", ["row"]))
    assert malformed.value.code is OutboxCode.MASTER_KEY and path.read_bytes() == b"not a deployment key"
    path.unlink()
    target = root / "private-fixture"
    target.write_bytes(b"synthetic unrelated bytes")
    path.symlink_to(target)
    with pytest.raises(OutboxIOError):
        NativeArchiveOutbox(root, native_module).write(batch("new", "current", ["row"]))
    assert path.is_symlink() and target.read_bytes() == b"synthetic unrelated bytes"
