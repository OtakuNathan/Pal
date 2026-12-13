"""Actual standalone cold prepublication recovery, including abandoned physical fence."""
from __future__ import annotations

import asyncio
import fcntl
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import signal
import sqlite3
from threading import Thread

import pytest

from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message
from pal.control.configuration import configuration_endpoint
from pal.foundation.sidecar import SidecarRpcClient
from pal.memory.storage import MemoryStorage
from pal.memory.swap_state import SwapPhase
from pal.memory.swap_store import SwapJob, SwapStore
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _language_registry, _native_image_args

ABANDON = """
import sys,os,json
from pathlib import Path
from pal.memory.storage import MemoryStorage
repo=MemoryStorage(Path(sys.argv[1])).open()
repo.freeze()
print(json.dumps({'frozen':repo.owns_write_fence}),flush=True)
os._exit(0)
"""


@pytest.mark.parametrize("mode", ["complete", "wide", "abandoned", "paused", "notice", "route-during-copy", "route-during-describe",
                                  "identity", "ambiguous", "restart", "fence-refusal", "fence-no-index"])
def test_actual_cold_prepublication_generation(tmp_path, provider, mode):
    url, model_calls = provider
    embedding_calls=[]
    class Handler(BaseHTTPRequestHandler):
        def log_message(self,*args): pass
        def do_POST(self):
            request=json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert self.path=="/api/embed"
            embedding_calls.append(request)
            data=json.dumps({"embeddings":[[1.,2.,3.] for _ in request["input"]]}).encode()
            self.send_response(200)
            self.send_header("Content-Length",str(len(data)))
            self.end_headers()
            self.wfile.write(data)
    server=ThreadingHTTPServer(("127.0.0.1",0),Handler)
    thread=Thread(target=server.serve_forever,daemon=True)
    thread.start()
    writer_lock=None
    try:
        root=tmp_path/"runtime"
        db=_seed(root,url)
        with sqlite3.connect(db) as con:
            con.execute("DELETE FROM channel_endpoints")
            con.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                        ("fixture-socket","socket",str(root/"pal.sock"),1,None,None,0,1,0,0,0,'{}','{}',"created","original",None))
        config=root/"config.toml"
        with config.open("a") as stream:
            stream.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{server.server_port}"\n')
        _legacy(root,SEED,{})
        storage=MemoryStorage(root)
        store=SwapStore(storage)
        job=store.create("sqlite_vec_l3","sqlite_vec_l3",storage.generation_profile("initial"),source_generation="initial")
        job.report={"wide":2**100} if mode=="wide" else {"fixture":"cold prepublication"}
        if mode=="paused":
            job.paused=True
            job.error="human pause"
        if mode in ("abandoned","fence-refusal","fence-no-index"):
            job.phase=SwapPhase.CATCHING_UP
            job.candidate_generation="abandoned"
        store.save(job)
        if mode=="notice":
            (root/"channel").mkdir(exist_ok=True)
            (root/"channel/last_user_route.json").write_text(json.dumps({"endpoint_id":"fixture","channel_kind":"telegram",
                "reply_target":{},"control_scope_key":"fixture","correlation_id":None}))
        if mode in ("abandoned","fence-refusal","fence-no-index"):
            assert _legacy(root,ABANDON,{})=={"frozen":True}
            assert storage.is_frozen("initial")
            if mode=="fence-refusal":
                writer_lock=(storage.path("initial").parent/"writer.lock").open("a+b")
                fcntl.flock(writer_lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        if mode=="identity":
            with config.open("a") as stream:
                stream.write('embedding_ollama_model_name="changed-model"\n')
        if mode=="ambiguous":
            other=SwapJob("committed-other","sqlite_vec_l3","sqlite_vec_l3","prior","initial",phase=SwapPhase.COMMITTED,
                         profile=job.profile)
            stale=SwapJob("stale-other","sqlite_vec_l3","replacement","prior","retired",phase=SwapPhase.COMMITTED,paused=True)
            store.save(other)
            store.save(stale)
        if mode in ("route-during-copy","restart","route-during-describe"):
            gate = "admit" if mode=="route-during-describe" else "copy"
            (root/f"fixture-hold-{gate}").touch()
        registry=_language_registry(tmp_path/"language.json")
        declaration=json.loads(registry.read_text())
        declaration.update(schema=2,providers=[],review_provider={"provider":"sqlite_vec_l3",
            "module":"tests.isolated_demo.developer.memory_generation_fixture_provider","index_refresh":mode!="fence-no-index"})
        registry.write_text(json.dumps(declaration))

        async def run():
            proc=None
            err_task=None
            logs=[]
            drain_task=None
            async def start():
                nonlocal proc,err_task,drain_task
                proc=await asyncio.create_subprocess_exec(*_native_image_args(_build(),root,registry),
                    stdout=asyncio.subprocess.PIPE,stderr=asyncio.subprocess.PIPE,env=_edge_environment())
                err_task=asyncio.create_task(proc.stderr.read())
                first=json.loads(await asyncio.wait_for(proc.stdout.readline(),60))
                return first
            async def stop():
                proc.send_signal(signal.SIGTERM)
                await asyncio.wait_for(proc.wait(),15)
                assert proc.returncode==0,(logs,await err_task)
            async def event():
                return json.loads(await asyncio.wait_for(proc.stdout.readline(),10))
            async def wait(predicate):
                async with asyncio.timeout(15):
                    while True:
                        value=store.load(job.job_id)
                        if predicate(value): return value
                        await asyncio.sleep(.02)
            try:
                ready=await start()
                if mode=="fence-refusal":
                    assert ready["event"]=="error" and ready["stage"]=="memory_fence_recovery",ready
                    assert storage.is_frozen("initial") and store.load(job.job_id)==job
                    await asyncio.wait_for(proc.wait(),15)
                    assert proc.returncode!=0
                    return
                assert ready["event"]=="ready",ready
                if mode in ("paused","fence-no-index"):
                    assert not storage.is_frozen("initial")
                    client=SidecarRpcClient(configuration_endpoint(root),request_timeout_seconds=5)
                    status=await client.request("memory.swap-status",{"job_id":job.job_id})
                    assert not status["state"]["running"] and store.load(job.job_id)==job
                    await stop()
                    return
                plan=await event()
                if mode=="ambiguous":
                    assert plan["event"]=="memory_swap_recovery_refused" and plan["sqlite"]==sqlite3.SQLITE_CONSTRAINT,plan
                    assert store.load(job.job_id)==job and store.load(other.job_id)==other and store.load(stale.job_id)==stale
                    await stop()
                    return
                assert plan["event"]=="memory_swap_recovery",plan
                if mode=="notice":
                    assert plan["selected"] is None and plan["deferred"]==[{"job_id":job.job_id,"reason":"prepublication_notice_required"}],plan
                    assert store.load(job.job_id)==job and not embedding_calls
                    await stop()
                    return
                assert plan["selected"]==job.job_id,plan
                if mode=="identity":
                    refusal=await event()
                    assert refusal["event"]=="memory_swap_recovery_launch_refused" and refusal["error_record"]["extent"]==1,refusal
                    durable=store.load(job.job_id)
                    assert "identity differs" in durable.error and durable.phase is SwapPhase.PREPARING and durable.report==job.report
                    assert storage.current()=="initial" and not embedding_calls
                    await stop()
                    return
                if mode in ("route-during-copy","restart","route-during-describe"):
                    async with asyncio.timeout(10):
                        while not (root/f"fixture-entered-{gate}").exists():
                            await asyncio.sleep(.01)
                    assert storage.current()=="initial" and not storage.is_frozen("initial")
                    if mode in ("route-during-copy","route-during-describe"):
                        reader,writer=await asyncio.open_unix_connection(root/"pal.sock")
                        try:
                            writer.write(pack_socket_message({"type":"user_message","request_id":"while-copy","text":"ordinary turn during cold copy"}))
                            await writer.drain()
                            async with asyncio.timeout(10):
                                while True:
                                    frame=await read_socket_message(reader)
                                    if frame.get("request_id")=="while-copy" and frame["type"] in ("done","llm_done","error"):
                                        assert frame["type"]!="error"
                                        break
                        finally:
                            writer.close()
                            await writer.wait_closed()
                        assert model_calls
                        (root/f"fixture-release-{gate}").touch()
                        failed=await wait(lambda value: bool(value.error))
                        assert "actual sleep notice route" in failed.error
                        assert failed.phase is (SwapPhase.PREPARING if gate=="admit" else SwapPhase.CATCHING_UP)
                        if gate=="admit":
                            assert not failed.candidate_generation and not (root/"fixture-entered-copy").exists()
                        assert storage.current()=="initial" and not storage.is_frozen("initial") and not embedding_calls
                        await stop()
                        return
                    proc.send_signal(signal.SIGTERM)
                    await asyncio.sleep(.2)
                    assert proc.returncode is None
                    (root/"fixture-release-copy").touch()
                    await asyncio.wait_for(proc.wait(),15)
                    assert proc.returncode==0,await err_task
                    interrupted=store.load(job.job_id)
                    assert "Migration interrupted" in interrupted.error and interrupted.phase is SwapPhase.CATCHING_UP
                    assert storage.current()=="initial"
                    ready=await start()
                    assert ready["event"]=="ready",ready
                    assert (await event())["selected"]==job.job_id
                durable=await wait(lambda value: value.phase is SwapPhase.COMPLETE)
                assert durable.report==job.report and durable.indexes_ready and not durable.paused
                assert storage.current()==durable.candidate_generation and storage.current()!="initial"
                assert storage.is_retired("initial") and not storage.is_frozen("initial") and embedding_calls
                if mode=="restart":
                    assert durable.candidate_generation!=interrupted.candidate_generation
                await stop()
            finally:
                (root/"fixture-release-admit").touch()
                (root/"fixture-release-copy").touch()
                if proc and proc.returncode is None:
                    proc.terminate()
                    await asyncio.wait_for(proc.wait(),15)
                if err_task: await err_task
        asyncio.run(run())
    finally:
        if writer_lock: writer_lock.close()
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
