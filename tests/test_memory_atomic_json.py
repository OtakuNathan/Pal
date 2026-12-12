"""Durability and temporary-file custody for small Memory and Dreaming records."""
from types import SimpleNamespace

import pytest

from pal.memory.persistence import atomic_json as storage


def test_exclusive_create_failure_leaves_foreign_temporary_intact(tmp_path, monkeypatch):
    monkeypatch.setattr(storage, "uuid4", lambda: SimpleNamespace(hex="collision"))
    target = tmp_path / "report.json"
    foreign = tmp_path / ".report.json.collision.tmp"
    foreign.write_bytes(b"another writer")
    with pytest.raises(FileExistsError):
        storage.atomic_json(target, {"status": "done"})
    assert foreign.read_bytes() == b"another writer"
    assert not target.exists()


def test_encoding_failure_preserves_original_and_retires_own_temporary(tmp_path):
    target = tmp_path / "reports" / "report.json"
    storage.atomic_json(target, {"status": "pending"})
    before = target.read_bytes()
    with pytest.raises(TypeError):
        storage.atomic_json(target, {"status": object()})
    assert target.read_bytes() == before
    assert list(target.parent.iterdir()) == [target]


def test_directory_open_failure_cannot_acknowledge_replaced_report(tmp_path, monkeypatch):
    target = tmp_path / "report.json"
    open_file = storage.os.open

    def refuse_directory(path, flags, *args, **kwargs):
        if path == tmp_path:
            raise PermissionError("directory unavailable")
        return open_file(path, flags, *args, **kwargs)

    monkeypatch.setattr(storage.os, "open", refuse_directory)
    with pytest.raises(PermissionError, match="directory unavailable"):
        storage.atomic_json(target, {"status": "done"})
    assert target.read_bytes() == b'{"status":"done"}'
