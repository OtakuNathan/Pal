"""Actual exception-disabled config transaction compared with the legacy editor."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tomllib

import pytest


def sha(text):
    return hashlib.sha256(text.encode()).hexdigest()


def driver():
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("standalone Native build not supplied")
    path = Path(build) / "native_embedding_configuration_driver"
    if not path.is_file():
        pytest.fail("embedding configuration driver not built")
    return path


def call(root, patch, before, target=None):
    raw = patch if isinstance(patch, str) else json.dumps(patch, ensure_ascii=False)
    args = [str(driver()), str(root), raw, before]
    if target is not None:
        args.append(target)
    result = subprocess.run(args, capture_output=True, text=True, timeout=15)
    row = result.stdout.strip().split(" ", 4)
    assert len(row) >= 4, (result.returncode, result.stderr, result.stdout)
    return result, tuple(map(int, row[:4])), row[4] if len(row) == 5 else ""


def oracle(source, patch):
    checkout = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not checkout:
        pytest.skip("pinned independent legacy checkout not supplied")
    checkout = Path(checkout)
    assert subprocess.check_output(["git", "-C", str(checkout), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    out = subprocess.run(
        [sys.executable, "-c", "import json,sys; from pal.memory.embedding_migration import _render_config; "
         "before, patch = json.load(sys.stdin); sys.stdout.write(_render_config(before,patch))"],
        input=json.dumps([source, patch], ensure_ascii=False), capture_output=True, text=True,
        cwd=checkout, env=dict(os.environ, PYTHONPATH=str(checkout / "src")), check=True,
    )
    return out.stdout


@pytest.mark.parametrize(("source", "patch"), [
    (None, {"model_name": "模型🌈", "model_revision": 'v2"\\n'}),
    ('# header\n[core]\nuntouched = "keep"\n[memory] # note\nembedding_ollama_model_name = "old"\n'
     'keep_recent_tool_messages = 9\n\n[llm]\nrequest_timeout_seconds = 180\n',
     {"model_name": "new", "remote_base_urls": ["http://a", "https://b/"]}),
    ('[memory]\r\nembedding_ollama_remote_base_urls = ["http://a"]\r\n# retain\r\n',
     {"remote_base_urls": [], "text_processing_version": "搜索"}),
    ('[memory]\nembedding_model_revision = "v1"\n\n[other]\narray = [1,2,3]\n',
     {"model_revision": "v2"}),
])
def test_prepare_commit_and_resume_match_legacy(tmp_path, source, patch):
    path = tmp_path / "config.toml"
    if source is not None:
        path.write_bytes(source.encode())
    normalized = path.read_text() if path.exists() else ""
    expected = oracle(normalized, patch)
    original = path.read_bytes() if path.exists() else None
    result, receipt, digest = call(tmp_path, patch, sha(normalized))
    assert result.returncode == 0 and receipt == (0, 0, 0, 0)
    assert digest == sha(expected)
    assert (path.read_bytes() if path.exists() else None) == original
    result, receipt, confirmed = call(tmp_path, patch, sha(normalized), digest)
    assert result.returncode == 0 and receipt == (0, 0, 0, 1) and confirmed == digest
    assert path.read_bytes() == expected.encode()
    assert tomllib.loads(path.read_text()) == tomllib.loads(expected)
    inode = path.stat().st_ino
    result, receipt, confirmed = call(tmp_path, patch, sha(normalized), digest)
    assert result.returncode == 0 and receipt == (0, 0, 0, 1) and confirmed == digest
    assert path.stat().st_ino == inode
    assert list(tmp_path.iterdir()) == [path]


@pytest.mark.parametrize("patch", ['{}', '{"model_name":null}', '{"unknown":"x"}', '{"model_name":"x","model_name":"y"}'])
def test_invalid_patch_cannot_write(tmp_path, patch):
    result, receipt, _ = call(tmp_path, patch, sha(""), sha("arbitrary"))
    assert result.returncode != 0 and receipt[3] == 0 and not list(tmp_path.iterdir())


def test_conflicting_or_wrong_planned_digest_refuses(tmp_path):
    path = tmp_path / "config.toml"
    source = '[memory]\nembedding_ollama_model_name = "old"\n'
    path.write_text(source)
    patch = {"model_name": "new"}
    _, receipt, target = call(tmp_path, patch, sha(source))
    assert receipt == (0, 0, 0, 0)
    for before, planned in [(sha("bad source"), target), (sha(source), sha("bad target"))]:
        result, receipt, _ = call(tmp_path, patch, before, planned)
        assert result.returncode != 0 and receipt[3] == 0
        assert path.read_text() == source
    path.write_text(source + "# manual edit\n")
    result, receipt, _ = call(tmp_path, patch, sha(source), target)
    assert result.returncode != 0 and receipt[3] == 0
    assert path.read_text() == source + "# manual edit\n"


@pytest.mark.parametrize("source", [
    '[memory]\nembedding_ollama_model_name = [\n  "old"\n]\n',
    '[memory]\n"embedding_ollama_model_name" = "old"\n',
    '[memory]\nother = """\nembedding_ollama_model_name = old\n"""\n',
    '[memory]\ninvalid =\n',
])
def test_unsafe_legacy_line_transform_refused(tmp_path, source):
    path = tmp_path / "config.toml"
    path.write_text(source)
    result, receipt, digest = call(tmp_path, {"model_name": "new"}, sha(source))
    assert result.returncode != 0 and receipt[3] == 0 and not digest
    assert path.read_text() == source


def test_symlink_is_not_followed(tmp_path):
    other = tmp_path / "elsewhere"
    other.write_text("[memory]\n")
    path = tmp_path / "config.toml"
    path.symlink_to(other)
    result, receipt, _ = call(tmp_path, {"model_name": "new"}, sha(other.read_text()))
    assert result.returncode != 0 and receipt[3] == 0
    assert path.is_symlink() and other.read_text() == "[memory]\n"
