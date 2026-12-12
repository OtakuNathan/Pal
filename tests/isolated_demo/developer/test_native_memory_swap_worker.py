"""Actual FF native postpublication migration worker and physical plugin receipts."""
from __future__ import annotations

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import subprocess
from threading import Thread

import pytest

from pal.memory.storage import MemoryStorage
from pal.memory.swap_state import SwapPhase
from pal.memory.swap_store import SwapJob, SwapStore
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED, _index_rows
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment


@pytest.mark.parametrize("mode", ["success", "recover", "pause", "interrupt", "failure", "mismatch", "precommit", "terminal"])
def test_real_native_swap_worker_owns_postpublication_receipts(tmp_path, provider, mode):
    model_url, _ = provider
    calls = []
    broken = mode == "failure"

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            assert self.path == "/api/embed"
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            calls.append(request)
            response = {"error": "synthetic embedding refusal"} if broken else {
                "embeddings": [[1.0, 2.0, 3.0] for _ in request["input"]]}
            body = json.dumps(response).encode()
            self.send_response(503 if broken else 200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        root = tmp_path / "runtime"
        _seed(root, model_url)
        config = root / "config.toml"
        with config.open("a") as stream:
            stream.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{server.server_port}"\n')
        seed = SEED.replace("['first','second']", "[str(i) for i in range(34)]") if mode == "success" else SEED
        _legacy(root, seed, {})
        storage = MemoryStorage(root)
        store = SwapStore(storage)
        profile = storage.generation_profile("initial")
        assert profile
        job = SwapJob("swap_worker", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial",
                      phase=SwapPhase.READY if mode == "recover" else SwapPhase.COMPLETE if mode == "terminal" else SwapPhase.COMMITTED,
                      profile=profile, paused=mode != "terminal", error="paused fixture" if mode != "terminal" else "",
                      report={"source": "opaque fixture"})
        if mode == "precommit":
            job.source_generation = "initial"
            job.candidate_generation = "future"
            job.phase = SwapPhase.COPYING
        store.save(job)
        if mode == "mismatch":
            with config.open("a") as stream:
                stream.write('embedding_ollama_model_name="changed-model"\n')
        before = _index_rows(root)
        driver = _build() / "native_python_channel_driver"
        if not driver.is_file():
            pytest.skip("actual native language worker build not supplied")

        def run(action):
            command = [str(driver), "--swap-worker", str(root), job.job_id, action]
            if os.environ.get("PAL_NATIVE_SWAP_WORKER_MEMCHECK") == "1":
                command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--track-fds=yes", *command]
                if log := os.environ.get("PAL_NATIVE_SWAP_WORKER_MEMCHECK_LOG"):
                    command.insert(1, f"--log-file={log}")
            result = subprocess.run(command, env=_edge_environment(), text=True, capture_output=True, timeout=90)
            assert result.returncode == 0, (result.stdout, result.stderr)
            return [json.loads(line) for line in result.stdout.splitlines()]

        receipts = run(mode)
        final = receipts[-1]
        durable = store.load(job.job_id)
        assert durable.report == job.report
        assert storage.current() == "initial"
        if mode in ("success", "recover"):
            assert receipts[0]["code"] == 0 and json.loads(receipts[0]["job"])["phase"] == "indexing"
            assert final["code"] == 1 and final["batches"] == (2 if mode == "success" else 1), receipts
            assert durable.phase is SwapPhase.COMPLETE and durable.indexes_ready and not durable.paused
            assert all(row[1] == "ready" for row in _index_rows(root))
            assert len(calls) == final["batches"]
        elif mode == "failure":
            assert final["code"] == 3 and durable.phase is SwapPhase.INDEXING and not durable.indexes_ready
            assert durable.error and len(calls) >= 1
            broken = False
            resumed = run("success")[-1]
            assert resumed["code"] == 1 and store.load(job.job_id).phase is SwapPhase.COMPLETE
        elif mode == "pause":
            assert receipts[1]["event"] == "paused" and durable.paused and durable.phase is SwapPhase.INDEXING
            assert not calls and before == _index_rows(root)
        elif mode == "interrupt":
            assert final["code"] == 3 and durable.phase is SwapPhase.INDEXING and not durable.paused
            assert durable.error == "Migration interrupted; resume this job" and not calls
        else:
            assert final["code"] == (1 if mode == "terminal" else 2), receipts
            assert durable == job and not calls and before == _index_rows(root)
    finally:
        server.shutdown()
        thread.join(timeout=5)
        server.server_close()


RECALL_ORACLE = """
import json, sys
from pathlib import Path
from types import SimpleNamespace
from pal.memory.capabilities import MemoryIntrospectionProvider
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
from pal.shared import IntrospectionCall

repo = MemoryStorage(Path(sys.argv[1]), read_only=True).open("initial", read_only=True)
provider = SQLiteVecL3Plugin(service=SimpleNamespace(project_l3_entries=lambda *a, **k: None),
    repository=repo, read_only=True, use_default_embedding=False)
try:
    selector = SimpleNamespace(active_provider_id="sqlite_vec_l3", resolver=lambda _: provider)
    result = MemoryIntrospectionProvider(SimpleNamespace(l3_selector=selector), None).recall(
        IntrospectionCall("recall_memory", {"mem_ref": json.load(sys.stdin), "kind": "fact"}))
    print(json.dumps({"text": result.llm_text, "structured": result.structured}))
finally:
    provider.close()
"""


def test_recall_published_legacy_fact_through_native_provider(tmp_path, provider):
    url, _ = provider
    root = tmp_path / "runtime"
    _seed(root, url)
    _legacy(root, SEED, {})
    refs = _index_rows(root)
    assert refs
    driver = _build() / "native_python_channel_driver"
    if not driver.is_file():
        pytest.skip("actual native language worker build not supplied")
    for ref, count in [(refs[0][0], 1), ("fact:missing", 0)]:
        result = subprocess.run(
            [str(driver), "--swap-worker", str(root), ref, "recall"],
            env=_edge_environment(), text=True, capture_output=True, timeout=30,
        )
        assert result.returncode == 0, (result.stdout, result.stderr)
        reply = json.loads(result.stdout)
        assert reply["code"] == 0, reply
        payload = json.loads(reply["structured"])
        assert {"structured": payload, "text": reply["text"]} == _legacy(root, RECALL_ORACLE, ref)
        assert payload["hit_count"] == count
        assert payload["metadata"]["lookup_status"] == ("found" if count else "not_found")
        if count:
            assert ref in reply["text"]
    assert _index_rows(root) == refs
