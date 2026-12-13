"""The optional wheel builder must fail before compiling unverified inputs."""
import hashlib
import io
import tarfile

import pytest

from tests.isolated_demo.developer import build_private_core as recipe


def test_archive_digest_checked_before_extraction(tmp_path):
    path = tmp_path / "input.crate"
    with tarfile.open(path, "w") as archive:
        entry = tarfile.TarInfo("checked")
        entry.size = 2
        archive.addfile(entry, io.BytesIO(b"ok"))
    with pytest.raises(ValueError, match="archive hash"):
        recipe.unpack(path, "0" * 64, tmp_path)
    assert not (tmp_path / "checked").exists()
    recipe.unpack(path, hashlib.sha256(path.read_bytes()).hexdigest(), tmp_path)
    assert (tmp_path / "checked").read_bytes() == b"ok"


@pytest.mark.parametrize("source", ["changed", "original original"])
def test_require_one_patch_site(tmp_path, source):
    path = tmp_path / "source"
    path.write_text(source)
    with pytest.raises(ValueError, match="Unexpected source"):
        recipe.replace(path, "original", "patched")
    assert path.read_text() == source


def test_reject_untested_architecture_before_creating_workspace(monkeypatch, tmp_path):
    monkeypatch.setattr(recipe.platform, "machine", lambda: "aarch64")
    root = tmp_path / "build"
    with pytest.raises(RuntimeError, match="Requires"):
        recipe.build(tmp_path / "missing", tmp_path, root)
    assert not root.exists()
