"""Actual common Resident owns a committed migration's background slot and joins."""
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

from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message
from pal.control.configuration import configuration_endpoint
from pal.foundation.sidecar import SidecarRpcClient, SidecarRpcError
from pal.memory.storage import MemoryStorage
from pal.memory.swap_state import SwapPhase
from pal.memory.swap_store import SwapJob, SwapStore
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED, _index_rows
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _language_registry, _native_image_args


@pytest.mark.parametrize("mode", ["complete", "pause", "cancel_terminal", "pause_shutdown", "shutdown", "failure", "failure-fast-status", "no_provider", "precommit"])
def test_actual_common_memory_swap_background(tmp_path, provider, mode):
    url, model_calls = provider
    entered, release = Event(), Event()
    calls = []
    failure = mode in ("failure", "failure-fast-status")
    broken = failure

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
        db = _seed(root, url)
        with sqlite3.connect(db) as connection:
            connection.execute("DELETE FROM channel_endpoints")
            connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                               ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0,
                                0, '{}', '{}', "created", "original", None))
        with (root / "config.toml").open("a") as stream:
            stream.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{server.server_port}"\n')
        _legacy(root, SEED if mode == "cancel_terminal" else SEED.replace("['first','second']", "[str(i) for i in range(34)]"), {})
        storage = MemoryStorage(root)
        store = SwapStore(storage)
        profile = storage.generation_profile("initial")
        assert profile
        job = SwapJob("background_job", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial",
                      phase=SwapPhase.COMMITTED, profile=profile, paused=True, error="paused fixture")
        if mode == "precommit":
            job.source_generation = "initial"
            job.candidate_generation = "future"
            job.target_provider = "unmounted-backend"
            job.phase = SwapPhase.COPYING
        store.save(job)
        other = SwapJob("other_job", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial",
                        phase=SwapPhase.COMMITTED, profile=profile, paused=True, error="other fixture")
        store.save(other)
        before = _index_rows(root)
        registry = _language_registry(tmp_path / "language.json")
        declaration = json.loads(registry.read_text())
        declaration.update(schema=2, providers=[], review_provider={"provider": "sqlite_vec_l3",
            "module": "pal.plugins.l3.native_review_facade", "index_refresh": mode != "no_provider"})
        registry.write_text(json.dumps(declaration))
        args = _native_image_args(_build(), root, registry)
        if os.environ.get("PAL_NATIVE_SWAP_BACKGROUND_MEMCHECK"):
            args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--track-fds=yes",
                    f"--log-file={os.environ['PAL_NATIVE_SWAP_BACKGROUND_MEMCHECK']}", *args]

        async def run():
            nonlocal broken
            proc = await asyncio.create_subprocess_exec(*args, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
                                                       env=_edge_environment())
            err_task = asyncio.create_task(proc.stderr.read())
            writer = None
            try:
                ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
                assert ready["event"] == "ready", ready
                client = SidecarRpcClient(configuration_endpoint(root), request_timeout_seconds=8)
                async def status():
                    return await client.request("memory.swap-status", {"job_id": job.job_id})
                async def settled():
                    async with asyncio.timeout(10):
                        while True:
                            try:
                                state = await status()
                            except SidecarRpcError as exc:
                                pytest.fail(f"status receipt: {exc.payload}")
                            if not state["state"]["running"]:
                                return state
                            await asyncio.sleep(0 if mode == "failure-fast-status" else .02)
                for invalid in ({}, {"job_id": True}, {"job_id": job.job_id, "extra": 1}):
                    with pytest.raises(SidecarRpcError, match="job_id"):
                        await client.request("memory.swap-resume", invalid)
                if mode in ("no_provider", "precommit"):
                    with pytest.raises(SidecarRpcError, match="Native committed migration provider unavailable"):
                        await client.request("memory.swap-resume", {"job_id": job.job_id})
                    assert store.load(job.job_id) == job and before == _index_rows(root) and not calls
                else:
                    cli = await asyncio.create_subprocess_exec(str(_build() / "pal-native"), "memory", "swap-resume", job.job_id,
                        "--runtime-root", str(root), "--json", stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_edge_environment())
                    out, err = await asyncio.wait_for(cli.communicate(), 8)
                    assert cli.returncode == 0, (out, err)
                    admitted = json.loads(out)
                    assert admitted["state"]["running"] and admitted["state"]["phase"] == "indexing" and not admitted["state"]["paused"]
                    assert await asyncio.to_thread(entered.wait, 8)
                    observed = await status()
                    assert observed == admitted
                    duplicate = await client.request("memory.swap-resume", {"job_id": job.job_id})
                    assert duplicate == observed
                    with pytest.raises(SidecarRpcError, match="busy"):
                        await client.request("memory.swap-resume", {"job_id": other.job_id})
                    with pytest.raises(SidecarRpcError, match="unavailable|busy"):
                        await client.request("memory.refresh-indexes", {"limit": 1})
                    assert store.load(other.job_id) == other and len(calls) == 1 and _index_rows(root) == before
                    # The ordinary user turn is independently live while a
                    # physically blocked background batch holds its receipt.
                    if mode not in ("pause", "cancel_terminal", "pause_shutdown"):
                        reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
                        writer.write(pack_socket_message({"type": "user_message", "request_id": "while-indexing", "text": "ordinary dialogue while indexing"}))
                        await writer.drain()
                        async with asyncio.timeout(8):
                            while True:
                                frame = await read_socket_message(reader)
                                if frame.get("request_id") != "while-indexing":
                                    continue
                                assert frame["type"] != "error", frame
                                if frame["type"] in ("done", "llm_done"):
                                    break
                        assert model_calls and not release.is_set()
                    if mode == "shutdown":
                        proc.send_signal(signal.SIGTERM)
                        await asyncio.sleep(.2)
                        assert proc.returncode is None
                        with open(root / "packages/.runtime.lock", "a") as lock:
                            with pytest.raises(BlockingIOError):
                                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                        release.set()
                        await asyncio.wait_for(proc.wait(), 20)
                        assert proc.returncode == 0, await err_task
                        durable = store.load(job.job_id)
                        assert durable.phase is SwapPhase.INDEXING and durable.error == "Migration interrupted; resume this job" and not durable.paused
                        assert len(calls) == 1
                        with open(root / "packages/.runtime.lock", "a") as lock:
                            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                        return
                    if mode in ("pause", "cancel_terminal", "pause_shutdown"):
                        cancel = asyncio.create_task(client.request("memory.swap-cancel", {"job_id": job.job_id}))
                        await asyncio.sleep(.1)
                        assert not cancel.done() and not store.load(job.job_id).paused
                        if mode == "pause_shutdown":
                            proc.send_signal(signal.SIGTERM)
                            await asyncio.sleep(.2)
                            assert proc.returncode is None and not cancel.done()
                            with open(root / "packages/.runtime.lock", "a") as lock:
                                with pytest.raises(BlockingIOError):
                                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                            release.set()
                            await asyncio.wait_for(proc.wait(), 20)
                            assert proc.returncode == 0, await err_task
                            # The reply route may retire during shutdown, but
                            # the exact requested pause wins over interrupt.
                            await asyncio.gather(cancel, return_exceptions=True)
                            assert store.load(job.job_id).paused and len(calls) == 1
                            return
                        release.set()
                        paused = await cancel
                        if mode == "cancel_terminal":
                            assert paused["status"] == "ok" and not paused["state"]["paused"]
                            assert paused["state"]["phase"] == "complete" and not paused["state"]["running"]
                            assert store.load(job.job_id).phase is SwapPhase.COMPLETE and len(calls) == 1
                        else:
                            assert paused["status"] == "error" and paused["state"]["paused"] and not paused["state"]["running"]
                            assert paused["state"]["phase"] == "indexing" and len(calls) == 1
                            assert store.load(job.job_id).paused
                            await client.request("memory.swap-resume", {"job_id": job.job_id})
                    else:
                        release.set()
                    if failure:
                        failed = await settled()
                        assert failed["status"] == "error" and failed["state"]["phase"] == "indexing" and failed["state"]["error"]
                        assert len(calls) == 1
                        broken = False
                        await client.request("memory.swap-resume", {"job_id": job.job_id})
                    finished = await settled()
                    assert finished["state"]["phase"] == "complete" and finished["state"]["indexes_ready"] and not finished["state"]["running"]
                    assert all(row[1] == "ready" for row in _index_rows(root))
                    assert storage.current() == "initial"
                    assert len(calls) == (3 if failure else 1 if mode == "cancel_terminal" else 2)
                proc.send_signal(signal.SIGTERM)
                await asyncio.wait_for(proc.wait(), 15)
                assert proc.returncode == 0, await err_task
            finally:
                release.set()
                if writer:
                    writer.close()
                    await writer.wait_closed()
                if proc.returncode is None:
                    proc.terminate()
                    await asyncio.wait_for(proc.wait(), 15)
                await err_task
        asyncio.run(run())
    finally:
        release.set()
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
