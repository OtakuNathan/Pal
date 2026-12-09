"""Actual cold Native catalogue recovery and background continuation."""
from __future__ import annotations

import asyncio
import fcntl
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import signal
import sqlite3
from threading import Event, Thread

import pytest

from pal.control.configuration import configuration_endpoint
from pal.foundation.sidecar import SidecarRpcClient, SidecarRpcError
from pal.memory.storage import MemoryStorage
from pal.memory.swap_state import SwapPhase
from pal.memory.swap_store import SwapJob, SwapStore
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED, _index_rows
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _language_registry, _native_image_args


@pytest.mark.parametrize("mode", ["automatic", "wide", "paused", "ambiguous", "identity", "restart", "no_table"])
def test_actual_native_cold_recovery_owns_exact_catalogue_and_worker(tmp_path, provider, mode):
    url, _ = provider
    entered, release = Event(), Event()
    calls = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            assert self.path == "/api/embed"
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            calls.append(request)
            if len(calls) == 1:
                entered.set()
                assert release.wait(20)
            body = json.dumps({"embeddings": [[1.0, 2.0, 3.0] for _ in request["input"]]}).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        root = tmp_path / "runtime"
        db = _seed(root, url)
        with sqlite3.connect(db) as connection:
            connection.execute("DELETE FROM channel_endpoints")
            connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                               ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0,
                                0, '{}', '{}', "created", "original", None))
        config = root / "config.toml"
        with config.open("a") as stream:
            stream.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{server.server_port}"\n')
        _legacy(root, SEED.replace("['first','second']", "[str(i) for i in range(34)]"), {})
        storage = MemoryStorage(root)
        profile = storage.generation_profile("initial")
        assert profile
        chosen = SwapJob("cold_chosen", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial", phase=SwapPhase.INDEXING,
                         profile=profile, error="Migration interrupted; resume this job", paused=mode == "paused",
                         report={"wide": 2**100} if mode == "wide" else {"opaque": "cold fixture"})
        stale = SwapJob("cold_stale", "sqlite_vec_l3", "replacement", "prior", "older", phase=SwapPhase.COMMITTED,
                        paused=True, error="old pause", report={"wide": 2**100})
        foreign = SwapJob("cold_foreign", "sqlite_vec_l3", "replacement", "prior", "foreign", phase=SwapPhase.READY,
                          dreaming_run_id="foreign-run")
        unpublished = SwapJob("cold_unpublished", "sqlite_vec_l3", "replacement", "initial", "future", phase=SwapPhase.COPYING)
        paused = SwapJob("cold_other_paused", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial", phase=SwapPhase.COMMITTED,
                         profile=profile, paused=True, error="human pause")
        duplicate = SwapJob("cold_duplicate", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial", phase=SwapPhase.COMMITTED, profile=profile)
        store = None if mode == "no_table" else SwapStore(storage)
        if store is not None:
            for job in (chosen, stale, foreign, unpublished, paused):
                store.save(job)
            if mode == "ambiguous":
                store.save(duplicate)
        if mode == "identity":
            with config.open("a") as stream:
                stream.write('embedding_ollama_model_name="changed-model"\n')
        original = _index_rows(root)
        registry = _language_registry(tmp_path / "language.json")
        declaration = json.loads(registry.read_text())
        declaration.update(schema=2, providers=[], review_provider={"provider": "sqlite_vec_l3",
            "module": "pal.plugins.l3.native_review_facade", "index_refresh": True})
        registry.write_text(json.dumps(declaration))
        args = _native_image_args(_build(), root, registry)
        if log := os.environ.get("PAL_NATIVE_SWAP_RECOVERY_MEMCHECK_LOG"):
            args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--track-fds=yes", f"--log-file={log}", *args]

        async def run():
            proc = None
            err_task = None
            async def start():
                nonlocal proc, err_task
                proc = await asyncio.create_subprocess_exec(*args, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_edge_environment())
                err_task = asyncio.create_task(proc.stderr.read())
                ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
                assert ready["event"] == "ready", ready
            async def stop():
                proc.send_signal(signal.SIGTERM)
                await asyncio.wait_for(proc.wait(), 15)
                assert proc.returncode == 0, await err_task
            async def event():
                return json.loads(await asyncio.wait_for(proc.stdout.readline(), 8))
            async def settled():
                async with asyncio.timeout(10):
                    while True:
                        job = store.load(chosen.job_id)
                        if job.phase is SwapPhase.COMPLETE:
                            return job
                        await asyncio.sleep(.02)
            try:
                await start()
                if mode == "no_table":
                    with storage.connection() as connection:
                        assert connection.execute("SELECT 1 FROM sqlite_master WHERE name='memory_swap_jobs'").fetchone() is None
                    assert not calls
                    await stop()
                    return
                plan = await event()
                if mode == "ambiguous":
                    assert plan["event"] == "memory_swap_recovery_refused" and plan["sqlite"] == sqlite3.SQLITE_CONSTRAINT and plan["extent"] == 0, plan
                    assert store.load(stale.job_id) == stale and store.load(duplicate.job_id) == duplicate and store.load(chosen.job_id) == chosen
                    assert not calls and _index_rows(root) == original
                    await stop()
                    return
                assert plan["event"] == "memory_swap_recovery" and plan["extent"] == 1, plan
                assert plan["superseded"] == [stale.job_id]
                assert {item["job_id"]: item["reason"] for item in plan["deferred"]} == {
                    foreign.job_id: "foreign_prepublication_owner", unpublished.job_id: "prepublication_not_mounted"}
                assert store.load(stale.job_id).phase is SwapPhase.SUPERSEDED and store.load(stale.job_id).report == stale.report
                assert store.load(foreign.job_id) == foreign and store.load(unpublished.job_id) == unpublished and store.load(paused.job_id) == paused
                if mode == "paused":
                    assert plan["selected"] is None and store.load(chosen.job_id) == chosen and not calls and _index_rows(root) == original
                    await stop()
                    return
                assert plan["selected"] == chosen.job_id
                if mode == "identity":
                    refused = await event()
                    assert refused["event"] == "memory_swap_recovery_launch_refused" and refused["extent"] == 0
                    assert refused["error_record"]["extent"] == 1
                    durable = store.load(chosen.job_id)
                    assert "identity differs" in durable.error
                    assert durable.phase == chosen.phase and not durable.paused and durable.report == chosen.report
                    assert not calls and _index_rows(root) == original
                    await stop()
                    return
                assert await asyncio.to_thread(entered.wait, 8)
                client = SidecarRpcClient(configuration_endpoint(root), request_timeout_seconds=8)
                if mode == "wide":
                    with pytest.raises(SidecarRpcError, match="Invalid or unrepresentable"):
                        await client.request("memory.swap-status", {"job_id": chosen.job_id})
                else:
                    running = await client.request("memory.swap-status", {"job_id": chosen.job_id})
                    assert running["state"]["running"] and running["state"]["phase"] == "indexing"
                assert len(calls) == 1 and not release.is_set()
                if mode == "restart":
                    proc.send_signal(signal.SIGTERM)
                    await asyncio.sleep(.2)
                    assert proc.returncode is None
                    with open(root / "packages/.runtime.lock", "a") as lock:
                        with pytest.raises(BlockingIOError):
                            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    release.set()
                    await asyncio.wait_for(proc.wait(), 15)
                    assert proc.returncode == 0, await err_task
                    interrupted = store.load(chosen.job_id)
                    assert interrupted.phase is SwapPhase.INDEXING and not interrupted.paused and interrupted.error == "Migration interrupted; resume this job"
                    assert len(calls) == 1
                    await start()
                    restarted = await event()
                    assert restarted["event"] == "memory_swap_recovery" and restarted["selected"] == chosen.job_id and not restarted["superseded"]
                else:
                    release.set()
                complete = await settled()
                assert complete.indexes_ready and not complete.paused and not complete.error and complete.report == chosen.report
                assert storage.current() == "initial" and len(calls) == 2 and all(row[1] == "ready" for row in _index_rows(root))
                assert store.load(paused.job_id) == paused and store.load(foreign.job_id) == foreign and store.load(unpublished.job_id) == unpublished
                await stop()
            finally:
                release.set()
                if proc and proc.returncode is None:
                    proc.terminate()
                    await asyncio.wait_for(proc.wait(), 15)
                if err_task:
                    await err_task
        asyncio.run(run())
    finally:
        release.set()
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
