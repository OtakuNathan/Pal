"""Actual cross-provider migration under the common native Resident."""
from __future__ import annotations

import asyncio
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import signal
import sqlite3
from threading import Thread

import pytest

from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message
from pal.control.configuration import configuration_endpoint
from pal.foundation.sidecar import SidecarRpcClient, SidecarRpcError
from pal.memory.storage import MemoryStorage
from pal.memory.swap_store import SwapStore, SwapPhase, SwapJob
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _language_registry, _native_image_args

SOURCE, TARGET = "sqlite_vec_l3", "fixture-cross"


@pytest.mark.parametrize("mode", ["roundtrip", "failure-resume", "paused-resume", "cold-resume", "cold-without-source-index", "cold-notice", "cold-paused", "cold-missing-target", "cold-no-facet", "cold-ambiguous", "bind-failure"])
def test_actual_cross_provider_generation(tmp_path, provider, mode):
    url, model_calls = provider
    embedding_calls = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert self.path == "/api/embed"
            embedding_calls.append(request)
            answer = json.dumps({"embeddings": [[1., 2., 3.] for _ in request["input"]]}).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(answer)))
            self.end_headers()
            self.wfile.write(answer)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        root = tmp_path / "runtime"
        db = _seed(root, url)
        with closing(sqlite3.connect(db)) as con, con:
            con.execute("DELETE FROM channel_endpoints")
            con.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                        ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                         '{}', '{}', "created", "original", None))
        with (root / "config.toml").open("a") as stream:
            stream.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{server.server_port}"\n')
        _legacy(root, SEED, {})
        storage = MemoryStorage(root)
        store = SwapStore(storage)
        registry = _language_registry(tmp_path / "language.json")
        declaration = json.loads(registry.read_text())
        declaration.update(schema=3, providers=[], review_providers=[
            {"provider": SOURCE, "module": "pal.plugins.l3.native_review_facade", "index_refresh": mode != "cold-without-source-index"},
            {"provider": TARGET, "module": "tests.isolated_demo.developer.memory_cross_generation_fixture_provider", "index_refresh": True},
        ])
        registry.write_text(json.dumps(declaration))
        if mode in ("roundtrip", "paused-resume") or mode.startswith("cold-"):
            (root / "cross-hold-copy").touch()
        if mode == "failure-resume":
            (root / "cross-refuse-copy").touch()
        if mode == "bind-failure":
            (root / "cross-refuse-bind").touch()

        def facts(generation):
            with closing(sqlite3.connect(storage.path(generation).as_uri() + "?mode=ro", uri=True)) as con:
                return con.execute("SELECT fact_id,title,summary,search_text FROM memory_facts ORDER BY fact_id").fetchall()

        def ready_indexes(generation):
            with closing(sqlite3.connect(storage.path(generation).as_uri() + "?mode=ro", uri=True)) as con:
                return con.execute("SELECT index_status FROM memory_embeddings ORDER BY embedding_id").fetchall()

        original = facts("initial")
        assert len(original) == 2

        async def run():
            proc, stderr, drain = None, None, None
            logs = []

            async def start():
                nonlocal proc, stderr, drain
                proc = await asyncio.create_subprocess_exec(*_native_image_args(_build(), root, registry),
                    stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_edge_environment())
                stderr = asyncio.create_task(proc.stderr.read())
                first = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
                assert first["event"] == "ready" and first["review_provider_bound"], first
                async def consume():
                    async for line in proc.stdout:
                        logs.append(json.loads(line))
                drain = asyncio.create_task(consume())
                return SidecarRpcClient(configuration_endpoint(root), request_timeout_seconds=15)

            async def stop():
                proc.send_signal(signal.SIGTERM)
                assert await asyncio.wait_for(proc.wait(), 15) == 0, (logs, await stderr)
                await drain

            async def settled(client, job_id):
                async with asyncio.timeout(15):
                    while True:
                        result = await client.request("memory.swap-status", {"job_id": job_id})
                        if not result["state"]["running"]:
                            return result
                        await asyncio.sleep(.01)

            async def roster(client, selected, inactive_mounted):
                state = (await client.request("memory.providers", {}))["state"]
                assert state["active_provider_id"] == state["committed_provider_id"] == selected, state
                assert {item["provider_id"]:item["mounted"] for item in state["items"]} == {
                    SOURCE: selected == SOURCE or inactive_mounted, TARGET: selected == TARGET or inactive_mounted}

            async def finished(client, id, expected_provider, previous):
                result = await settled(client, id)
                assert result["state"]["phase"] == "complete" and result["state"]["indexes_ready"], result
                assert result["state"]["active_provider_id"] == expected_provider
                new = result["state"]["candidate_generation"]
                assert new != previous and storage.committed_binding() == (new, expected_provider)
                assert storage.is_retired(previous) and not storage.is_frozen(previous)
                assert facts(new) == original and ready_indexes(new) == [("ready",), ("ready",)]
                return new

            try:
                client = await start()
                await roster(client, SOURCE, False)
                with pytest.raises(SidecarRpcError, match="target provider unavailable"):
                    await client.request("memory.swap", {"name": TARGET})
                assert not store.pending()
                await client.request("memory.attach", {"name": TARGET})
                await roster(client, SOURCE, True)
                started = await client.request("memory.swap", {"name": TARGET})
                state = started["state"]
                assert state["running"] and state["phase"] == "preparing"
                assert state["source_provider"] == SOURCE and state["target_provider"] == TARGET
                job_id = state["job_id"]
                if mode in ("roundtrip", "paused-resume") or mode.startswith("cold-"):
                    async with asyncio.timeout(10):
                        while not (root / "cross-entered-copy").exists():
                            await asyncio.sleep(.01)
                    assert storage.committed_binding() == ("initial", SOURCE) and not storage.is_frozen("initial")
                    with pytest.raises(SidecarRpcError, match="provider lifecycle is busy"):
                        await client.request("memory.detach", {"name": TARGET})
                    if mode == "roundtrip":
                        reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
                        try:
                            writer.write(pack_socket_message({"type":"user_message", "request_id":"cross-copy-turn",
                                                              "text":"ordinary dialogue while copying to a new provider"}))
                            await writer.drain()
                            async with asyncio.timeout(10):
                                while True:
                                    frame = await read_socket_message(reader)
                                    if frame.get("request_id") == "cross-copy-turn" and frame["type"] in ("done", "llm_done", "error"):
                                        assert frame["type"] != "error", frame
                                        break
                        finally:
                            writer.close()
                            await writer.wait_closed()
                        assert model_calls and storage.committed_binding() == ("initial", SOURCE)
                if mode in ("paused-resume", "cold-paused"):
                    pause = asyncio.create_task(client.request("memory.swap-cancel", {"job_id": job_id}))
                    await asyncio.sleep(.1)
                    assert not pause.done()
                    (root / "cross-release-copy").touch()
                    assert (await pause)["state"]["paused"]
                    assert storage.committed_binding() == ("initial", SOURCE)
                    if mode == "cold-paused":
                        paused = store.load(job_id)
                        await stop()
                        client = await start()
                        await roster(client, SOURCE, False)
                        assert store.load(job_id) == paused and paused.paused
                        await client.request("memory.attach", {"name": TARGET})
                    await client.request("memory.swap-resume", {"job_id": job_id})
                elif mode.startswith("cold-"):
                    proc.send_signal(signal.SIGTERM)
                    await asyncio.sleep(.1)
                    assert proc.returncode is None
                    (root / "cross-release-copy").touch()
                    assert await asyncio.wait_for(proc.wait(), 15) == 0, (logs, await stderr)
                    await drain
                    interrupted = store.load(job_id)
                    assert interrupted.phase == SwapPhase.CATCHING_UP and "interrupted" in interrupted.error
                    if mode == "cold-notice":
                        (root / "channel").mkdir(exist_ok=True)
                        (root / "channel/last_user_route.json").write_text(json.dumps({"endpoint_id":"fixture-socket", "channel_kind":"socket",
                            "reply_target":{}, "control_scope_key":"fixture", "correlation_id":None}))
                    elif mode in ("cold-missing-target", "cold-no-facet"):
                        declaration["review_providers"][1]["module"] = ("missing_cross_fixture" if mode == "cold-missing-target" else
                            "tests.isolated_demo.developer.memory_cross_index_only_fixture")
                        registry.write_text(json.dumps(declaration))
                    elif mode == "cold-ambiguous":
                        other = SwapJob("ambiguous-other", SOURCE, SOURCE, "initial", "", phase=SwapPhase.PREPARING,
                                        profile=storage.generation_profile("initial"))
                        store.save(other)
                    client = await start()
                    if mode == "cold-notice":
                        await roster(client, SOURCE, False)
                        assert store.load(job_id) == interrupted
                        assert any(e["event"] == "memory_swap_recovery" and e["selected"] is None and
                                   e["deferred"] == [{"job_id":job_id, "reason":"prepublication_notice_required"}] for e in logs), logs
                        with pytest.raises(SidecarRpcError, match="target not mounted"):
                            await client.request("memory.swap-resume", {"job_id": job_id})
                        await client.request("memory.attach", {"name": TARGET})
                        await client.request("memory.swap-resume", {"job_id": job_id})
                    elif mode in ("cold-missing-target", "cold-no-facet"):
                        failed = await settled(client, job_id)
                        assert failed["status"] == "error" and failed["state"]["phase"] == "catching_up", failed
                        expected = "declaration open refused" if mode == "cold-missing-target" else "generation/index capability unavailable"
                        assert expected in failed["state"]["error"], failed
                        assert store.load(job_id).candidate_generation == interrupted.candidate_generation
                        assert storage.committed_binding() == ("initial", SOURCE) and not embedding_calls
                        await roster(client, SOURCE, False)
                        await stop()
                        return
                    elif mode == "cold-ambiguous":
                        await roster(client, SOURCE, False)
                        assert store.load(job_id) == interrupted and store.load(other.job_id) == other
                        assert any(e["event"] == "memory_swap_recovery_refused" and e["sqlite"] == sqlite3.SQLITE_CONSTRAINT for e in logs), logs
                        await stop()
                        return
                    # Otherwise the exact durable job authorizes cold
                    # restoration of its one target; no human resume.
                elif mode == "failure-resume":
                    failure = await settled(client, job_id)
                    assert failure["status"] == "error" and failure["state"]["phase"] == "copying", failure
                    assert storage.committed_binding() == ("initial", SOURCE)
                    await roster(client, SOURCE, True)
                    (root / "cross-refuse-copy").unlink()
                    await client.request("memory.swap-resume", {"job_id": job_id})
                elif mode == "roundtrip":
                    (root / "cross-release-copy").touch()
                if mode == "bind-failure":
                    assert await asyncio.wait_for(proc.wait(), 15) == 0, (logs, await stderr)
                    await drain
                    durable = store.load(job_id)
                    assert durable.phase == SwapPhase.COMMITTED and durable.error
                    assert storage.committed_binding() == (durable.candidate_generation, TARGET)
                    assert not storage.is_frozen("initial") and not embedding_calls
                    assert any(row["event"] == "memory_swap_generation_failed" for row in logs)
                    # A new resident binds the already committed target
                    # and recovers only indexing. Never republish it.
                    (root / "cross-refuse-bind").unlink()
                    client = await start()
                    assert await finished(client, job_id, TARGET, "initial") == durable.candidate_generation
                    await roster(client, TARGET, False)
                    await stop()
                    return
                new = await finished(client, job_id, TARGET, "initial")
                await roster(client, TARGET, True)
                # Only the newly bound target can mint physical index operations.
                with pytest.raises(SidecarRpcError):
                    await client.request("memory.refresh-indexes", {"name": SOURCE})
                refresh = await client.request("memory.refresh-indexes", {"name": TARGET})
                assert refresh["state"]["provider_id"] == TARGET
                with pytest.raises(SidecarRpcError, match="managed memory swap"):
                    await client.request("memory.detach", {"name": TARGET})
                await client.request("memory.detach", {"name": SOURCE})
                await roster(client, TARGET, False)
                if mode == "roundtrip":
                    await client.request("memory.attach", {"name": SOURCE})
                    back = await client.request("memory.swap", {"name": SOURCE})
                    assert back["state"]["source_provider"] == TARGET
                    await finished(client, back["state"]["job_id"], SOURCE, new)
                    await roster(client, SOURCE, True)
                    await client.request("memory.detach", {"name": TARGET})
                    await roster(client, SOURCE, False)
                await stop()
            finally:
                (root / "cross-release-copy").touch()
                if proc and proc.returncode is None:
                    proc.terminate()
                    await asyncio.wait_for(proc.wait(), 15)
                if stderr:
                    await stderr
                if drain:
                    await drain
        asyncio.run(run())
        assert bool(model_calls) == (mode == "roundtrip")
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
