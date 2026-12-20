"""The actual executable owns offline embedding publication and recovery."""
from __future__ import annotations

import fcntl
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from shutil import copytree
from threading import Event, Thread
from concurrent.futures import ThreadPoolExecutor

import pytest

from pal.memory.storage import MemoryStorage
from tests.isolated_demo.developer.test_native_bundle_deployment import _build
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy


SEED = """
import json,sys
from pathlib import Path
from types import SimpleNamespace
from pal.core.runtime_config import RuntimeConfig
from pal.memory.embedding import build_ollama_embedding_provider_from_config
from pal.memory.contracts import L3CommitRequest
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
root = Path(sys.argv[1])
storage = MemoryStorage(root)
storage.create_initial()
provider = SQLiteVecL3Plugin(service=SimpleNamespace(project_mutation=lambda _:None), repository=storage.open(),
    embedding_provider=build_ollama_embedding_provider_from_config(RuntimeConfig.load(root)))
for name in ['alpha','beta']:
    result = provider.commit(L3CommitRequest(kind='fact', title=name, summary=name, search_text=name))
    assert result.status == 'ok'
result = provider.refresh_indexes(limit=2)
assert result['refreshed'] == 2, result
provider.close()
storage.pin('old-workflow')
print(json.dumps({'generation':storage.current()}))
"""

ORACLE = """
import argparse,json,sys
from pathlib import Path
from pal.memory.embedding_migration import run_embedding_command
from pal.memory.storage import MemoryStorage
root = Path(sys.argv[1])
result = run_embedding_command(root, argparse.Namespace(embedding_command='migrate', patch_file=root/'patch.json', batch_size=1))
print(json.dumps(result))
"""


def _cli(root, action, *, patch=None, invalid_language=False, expected=0, timeout=45):
    build = _build()
    if not list(build.glob("libpal_native_python_channel_image.*")):
        pytest.skip("optional physical embedding language image not supplied")
    from tests.isolated_demo.developer.portal_candidate import runtime_python
    package = str(Path(__file__).resolve().parents[3] / "python")
    interpreter = str(runtime_python(build, root))
    if invalid_language:
        package = "/not-a-pal-package-fixture"
        interpreter = "/not-a-pal-interpreter-fixture"
    args = [str(build / "pal-native"), "memory", "embedding", action, "--runtime-root", str(root),
            "--batch-size", "1", "--python-executable", interpreter, "--python-import-root", package, "--json"]
    if patch is not None:
        args.extend(["--patch-file", str(patch)])
    if os.environ.get("PAL_NATIVE_EMBEDDING_CLI_MEMCHECK") == "1":
        args = ["valgrind", "--leak-check=full", "--show-leak-kinds=all", "--track-fds=yes",
                "--errors-for-leak-kinds=definite,indirect,possible", "--error-exitcode=99", *args]
    env = {**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python",
           "NO_PROXY": "127.0.0.1,localhost"}
    result = subprocess.run(args, env=env, text=True, capture_output=True, timeout=timeout)
    assert result.returncode == expected, (result.stdout, result.stderr)
    return json.loads(result.stdout)


def _rows(root, generation):
    with sqlite3.connect(root / "memory/generations" / generation / "memory.sqlite3") as db:
        return {
            "facts": db.execute("SELECT fact_id,title,summary,search_text FROM memory_facts ORDER BY fact_id").fetchall(),
            "embeddings": db.execute("SELECT document_id,model_name,index_status FROM memory_embeddings ORDER BY document_id").fetchall(),
        }


@pytest.fixture
def embedding_server():
    calls = []
    control = {"fail": False, "digest": "sha256:" + "2" * 64}

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def respond(self, value, status=200):
            body = json.dumps(value).encode()
            self.send_response(status)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            assert self.path == "/api/tags"
            self.respond({"models": [{"name": "old", "digest": "sha256:" + "1" * 64},
                                     {"name": "new", "digest": control["digest"]}]})

        def do_POST(self):
            value = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert self.path == "/api/embed"
            calls.append(value)
            if value["model"] == "new" and control.get("pause"):
                control["entered"].set()
                assert control["release"].wait(15)
            if value["model"] == "new" and control["fail"]:
                self.respond({"error": "synthetic embedding failure"}, 503)
            else:
                vector = [1., 0., 0.] if value["model"] == "old" else [0., 1., 0.]
                self.respond({"embeddings": [vector for _ in value["input"]]})

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield f"http://127.0.0.1:{server.server_port}", calls, control
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


def _seed(root, url):
    root.mkdir()
    (root / "pal.sqlite3").touch()
    (root / "config.toml").write_text(f'[core]\nuntouched="keep"\n[memory]\nembedding_ollama_model_name="old"\nembedding_ollama_local_base_url="{url}"\n')
    patch = root / "patch.json"
    patch.write_text(json.dumps({"model_name": "new", "model_revision": "v2"}))
    source = _legacy(root, SEED, {})["generation"]
    assert len(_rows(root, source)["facts"]) == 2
    return patch, source


@pytest.mark.parametrize("failure", [False, True])
def test_actual_native_embedding_cli_migrates_and_recovers(tmp_path, embedding_server, failure):
    url, calls, control = embedding_server
    root = tmp_path / "native"
    patch, source = _seed(root, url)
    original = _rows(root, source)
    before = (root / "config.toml").read_text()
    oracle = tmp_path / "oracle"
    copytree(root, oracle)
    expected = _legacy(oracle, ORACLE, {})
    assert expected["status"] == "ok"
    storage = MemoryStorage(root)
    control["fail"] = failure
    result = _cli(root, "migrate", patch=patch, expected=2 if failure else 0)
    if failure:
        assert result["status"] == "error" and result["state"]["model_digest"] == control["digest"]
        candidate = result["state"]["candidate_generation"]
        assert storage.current() == source and (root / "config.toml").read_text() == before
        # Resume must not silently accept a different model of identical shape.
        control["fail"] = False
        original_digest = control["digest"]
        control["digest"] = "sha256:" + "3" * 64
        wrong = _cli(root, "resume", expected=2)
        assert wrong["status"] == "error" and wrong["state"]["candidate_generation"] == candidate
        assert storage.current() == source and (root / "config.toml").read_text() == before
        control["digest"] = original_digest
        result = _cli(root, "resume")
        assert result["state"]["candidate_generation"] == candidate
    assert result["status"] == "ok" and result["activation"] == "on_start"
    state = result["state"]
    assert state["stage"] == "completed" and storage.current() == state["candidate_generation"]
    assert storage.pin("old-workflow") == source
    assert _rows(root, source) == original
    actual = _rows(root, state["candidate_generation"])
    assert actual == _rows(oracle, expected["state"]["candidate_generation"])
    assert actual["facts"] == original["facts"] and all(row[1:] == ("new", "ready") for row in actual["embeddings"])
    for key in ("stage", "source_generation", "target_identity", "inventory", "verification", "model_digest", "remote_only"):
        assert state.get(key) == expected["state"].get(key), key
    assert (root / "config.toml").read_text() == (oracle / "config.toml").read_text()
    count = len(calls)
    repeated = _cli(root, "resume", invalid_language=True)
    assert repeated == result and len(calls) == count


def test_published_recovery_never_initializes_physical_language(tmp_path):
    from tests.isolated_demo.developer.test_native_embedding_resume import seed
    (tmp_path / "pal.sqlite3").touch()
    storage, state, _, target = seed(tmp_path)
    result = _cli(tmp_path, "resume", invalid_language=True)
    assert result["status"] == "ok" and result["state"]["stage"] == "completed"
    assert storage.current() == state["candidate_generation"]
    assert (tmp_path / "config.toml").read_text() == target


def test_native_embedding_cli_refuses_held_runtime_lease(tmp_path, embedding_server):
    url, calls, _ = embedding_server
    root = tmp_path / "r"
    patch, source = _seed(root, url)
    before = (root / "config.toml").read_bytes()
    count = len(calls)
    (root / "packages").mkdir(exist_ok=True)
    with (root / "packages/.runtime.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        result = _cli(root, "migrate", patch=patch, expected=2)
    assert result["stage"] == "root_lock" and result["outcome"] == "not_applied"
    assert MemoryStorage(root).current() == source
    assert not (root / "memory/embedding-migration.json").exists()
    assert (root / "config.toml").read_bytes() == before and len(calls) == count

def test_native_embedding_cli_holds_root_during_actual_provider(tmp_path, embedding_server):
    url, calls, control = embedding_server
    root = tmp_path / "r"
    patch, source = _seed(root, url)
    entered, release = Event(), Event()
    control.update(pause=True, entered=entered, release=release)
    try:
        with ThreadPoolExecutor(max_workers=1) as worker:
            pending = worker.submit(_cli, root, "migrate", patch=patch)
            try:
                assert entered.wait(12)
                before = len(calls)
                with (root / "packages/.runtime.lock").open("a") as lock:
                    with pytest.raises(BlockingIOError):
                        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                assert _cli(root, "resume", invalid_language=True, expected=2)["stage"] == "root_lock"
                assert len(calls) == before and MemoryStorage(root).current() == source
            finally:
                release.set()
            result = pending.result(timeout=30)
        assert result["status"] == "ok"
        with (root / "packages/.runtime.lock").open("a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    finally:
        release.set()


def test_native_embedding_cli_validates_patch_before_loading_language(tmp_path, embedding_server):
    url, calls, _ = embedding_server
    root = tmp_path / "r"
    patch, source = _seed(root, url)
    patch.write_text('{"model_name":"new","model_name":"other"}')
    count = len(calls)
    result = _cli(root, "migrate", patch=patch, invalid_language=True, expected=2)
    assert result["native_receipt"]["stage"] == 1
    assert not (root / "memory/embedding-migration.json").exists()
    assert len(calls) == count and MemoryStorage(root).current() == source


def test_native_embedding_cli_missing_language_is_not_a_portable_fallback(tmp_path, embedding_server):
    url, calls, _ = embedding_server
    root = tmp_path / "r"
    patch, source = _seed(root, url)
    before = (root / "config.toml").read_bytes()
    count = len(calls)
    result = _cli(root, "migrate", patch=patch, invalid_language=True, expected=2)
    assert result["status"] == "error" and "Native embedding tokenizer unavailable" in result["error"]
    assert MemoryStorage(root).current() == source
    assert (root / "config.toml").read_bytes() == before and len(calls) == count
    assert not (root / "memory/embedding-migration.json").exists()
    assert _cli(root, "migrate", patch=patch)["status"] == "ok"


def test_physical_embedding_scope_refuses_missing_candidate(tmp_path, embedding_server, monkeypatch):
    from pal.memory.native_embedding_resume import Action
    from pal.memory.service import MemoryService
    from pal.plugins.l3.embedding_migration_facet import (
        open_embedding_facet, invoke_embedding_facet, close_embedding_facet,
    )

    def forbidden(*args, **kwargs):
        pytest.fail("physical embedding facet instantiated Python MemoryService")

    monkeypatch.setattr(MemoryService, "__init__", forbidden)
    url, calls, _ = embedding_server
    root = tmp_path / "r"
    _, _ = _seed(root, url)
    count = len(calls)
    assert open_embedding_facet(str(root)) == 0
    try:
        assert open_embedding_facet(str(root)) != 0
        configuration = ("new", "v2", "search_text_v1", url, (), "5m", 3., 3., 0.)
        receipt = invoke_embedding_facet(str(root), (int(Action.OPEN), "missing", "{}", "", "", "", 0, 0, 1, configuration))
        assert receipt[0] is False
        assert not MemoryStorage(root).path("missing").exists() and len(calls) == count
    finally:
        assert close_embedding_facet(str(root)) == 0
    assert close_embedding_facet(str(root)) == 0
