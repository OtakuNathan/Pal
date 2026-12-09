"""Actual standalone common Resident: online copy and exact maintenance lease."""
from __future__ import annotations

import asyncio
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import signal
import sqlite3
from threading import Thread

import pytest

from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message
from pal.control.configuration import configuration_endpoint
from pal.foundation.sidecar import SidecarRpcClient, SidecarRpcError
from pal.memory.storage import MemoryStorage
from pal.memory.swap_state import SwapPhase
from pal.memory.swap_store import SwapStore
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _language_registry, _native_image_args, _manifest, _external_row


@pytest.mark.parametrize("mode", ["new", "resume", "pause", "publish-failure", "external-notice", "bind-failure", "shutdown", "copy-pause", "copy-failure", "shutdown-copy", "copy-pause-shutdown", "memory-notice", "memory-notice-failure", "memory-notice-changed", "memory-notice-pause", "memory-notice-shutdown"])
def test_actual_common_generation_migration(tmp_path, provider, mode):
    url, model_calls = provider
    embedding_calls = []
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass
        def do_POST(self):
            assert self.path == "/api/embed"
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            embedding_calls.append(request)
            data = json.dumps({"embeddings": [[1.0, 2.0, 3.0] for _ in request["input"]]}).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        root = tmp_path / "runtime"
        db = _seed(root, url)
        with sqlite3.connect(db) as connection:
            connection.execute("DELETE FROM channel_endpoints")
            connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                               ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, '{}', '{}', "created", "original", None))
        live_notice = mode.startswith("memory-notice")
        if live_notice:
            _manifest(root)
            with sqlite3.connect(db) as connection:
                _external_row(connection, root, socket=True)
        with (root / "config.toml").open("a") as stream:
            stream.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{server.server_port}"\n')
        _legacy(root, SEED, {})
        storage = MemoryStorage(root)
        job = None
        if mode == "resume":
            store = SwapStore(storage)
            job = store.create("sqlite_vec_l3", "sqlite_vec_l3", storage.generation_profile("initial"), source_generation="initial")
            store.pause(job.job_id)
        if mode == "external-notice":
            (root / "channel").mkdir(exist_ok=True)
            (root / "channel/last_user_route.json").write_text(json.dumps({"endpoint_id":"other", "channel_kind":"telegram",
                "reply_target": {}, "control_scope_key":"fixture", "correlation_id":None}))
        else:
            (root / "fixture-hold-copy").touch()
            (root / "fixture-hold-final").touch()
        registry = _language_registry(tmp_path / "language.json")
        declaration = json.loads(registry.read_text())
        declaration.update(schema=2, providers=declaration["providers"] if live_notice else [], review_provider={"provider": "sqlite_vec_l3",
            "module": "tests.isolated_demo.developer.memory_generation_fixture_provider", "index_refresh": True})
        registry.write_text(json.dumps(declaration))

        async def run():
            command = _native_image_args(_build(), root, registry)
            if log := os.environ.get("PAL_NATIVE_SWAP_COMMON_GENERATION_MEMCHECK"):
                command = ["valgrind","--error-exitcode=99","--leak-check=full","--track-fds=yes",f"--log-file={log}",*command]
            proc = await asyncio.create_subprocess_exec(*command,
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_edge_environment(mode if live_notice else "normal"))
            logs = []
            async def drain():
                async for line in proc.stdout:
                    logs.append(json.loads(line))
            err_task = asyncio.create_task(proc.stderr.read())
            start = None
            chat = None
            writers = []
            try:
                ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
                assert ready["event"] == "ready", ready
                stdout_task = asyncio.create_task(drain())
                client = SidecarRpcClient(configuration_endpoint(root), request_timeout_seconds=60 if os.environ.get("PAL_NATIVE_SWAP_COMMON_GENERATION_MEMCHECK") else 20)
                async def wait_file(gate):
                    async with asyncio.timeout(60 if os.environ.get("PAL_NATIVE_SWAP_COMMON_GENERATION_MEMCHECK") else 12):
                        while not (root / f"fixture-entered-{gate}").exists():
                            assert proc.returncode is None, (logs, await err_task if err_task.done() else "")
                            await asyncio.sleep(.01)
                async def send(text, identity):
                    reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
                    writers.append(writer)
                    writer.write(pack_socket_message({"type":"user_message","request_id":identity,"text":text}))
                    await writer.drain()
                    async def joined():
                        async with asyncio.timeout(15):
                            while True:
                                frame = await read_socket_message(reader)
                                if frame.get("request_id") == identity and frame["type"] in ("done","llm_done","error"):
                                    return frame
                    return asyncio.create_task(joined())

                if live_notice:
                    async with asyncio.timeout(10):
                        while not (root / "fixture-ordinary-replied").exists():
                            await asyncio.sleep(.01)
                    assert model_calls
                method, params = ("memory.swap-resume", {"job_id":job.job_id}) if job else ("memory.swap", {"name":"sqlite_vec_l3"})
                if mode == "new":
                    async def native_start():
                        cli = await asyncio.create_subprocess_exec(str(_build()/"pal-native"),"memory","swap","sqlite_vec_l3","--runtime-root",str(root),"--json",
                            stdout=asyncio.subprocess.PIPE,stderr=asyncio.subprocess.PIPE,env=_edge_environment())
                        out,err=await cli.communicate()
                        assert cli.returncode==0,(out,err)
                        return json.loads(out)
                    start=asyncio.create_task(native_start())
                else:
                    start=asyncio.create_task(client.request(method,params))
                # The durable launch acknowledgement must precede the
                # held physical copy, not wait for it to finish.
                admitted=await asyncio.wait_for(start,10 if not os.environ.get("PAL_NATIVE_SWAP_COMMON_GENERATION_MEMCHECK") else 60)
                assert admitted["state"]["running"] and admitted["state"]["phase"]=="preparing",admitted
                assert admitted["message"] and not admitted["state"]["candidate_generation"]
                job_id=admitted["state"]["job_id"]
                store=SwapStore(storage)
                async def status():
                    return await client.request("memory.swap-status",{"job_id":job_id})
                async def settled():
                    async with asyncio.timeout(60 if os.environ.get("PAL_NATIVE_SWAP_COMMON_GENERATION_MEMCHECK") else 12):
                        while True:
                            state=await status()
                            if not state["state"]["running"]:
                                return state
                            await asyncio.sleep(.02)
                if mode != "external-notice":
                    await wait_file("copy")
                    assert storage.current()=="initial" and not storage.is_frozen("initial")
                    copying_status=await status()
                    assert copying_status["state"]["running"] and copying_status["state"]["phase"]=="copying"
                    candidate=copying_status["state"]["candidate_generation"]
                    assert candidate
                    if mode=="new":
                        with pytest.raises(SidecarRpcError, match="Memory provider lifecycle is busy"):
                            await client.request("memory.attach", {"name":"sqlite_vec_l3"})
                        duplicate=await client.request("memory.swap-resume",{"job_id":job_id})
                        assert duplicate==copying_status
                        copying=await send("ordinary dialogue while copying","copy-turn")
                        assert (await copying)["type"]!="error" and model_calls
                    elif mode in ("copy-pause","copy-pause-shutdown"):
                        cancel=asyncio.create_task(client.request("memory.swap-cancel",{"job_id":job_id}))
                        await asyncio.sleep(.15)
                        assert not cancel.done() and not store.load(job_id).paused
                        if mode=="copy-pause-shutdown":
                            proc.send_signal(signal.SIGTERM)
                            await asyncio.sleep(.15)
                            assert proc.returncode is None
                    elif mode=="shutdown-copy":
                        proc.send_signal(signal.SIGTERM)
                        await asyncio.sleep(.15)
                        assert proc.returncode is None
                    elif mode=="copy-failure":
                        (root/"fixture-fail-copy").touch()
                    (root/"fixture-release-copy").touch()
                    if mode in ("shutdown-copy","copy-pause-shutdown"):
                        await asyncio.wait_for(proc.wait(),15)
                        assert proc.returncode==0,(logs,await err_task)
                        durable=store.load(job_id)
                        assert storage.current()=="initial" and durable.phase is SwapPhase.CATCHING_UP
                        assert not (root/"fixture-entered-final").exists() and not embedding_calls
                        if mode=="copy-pause-shutdown":
                            await asyncio.gather(cancel,return_exceptions=True)
                            assert durable.paused
                        else:
                            assert not durable.paused and "Migration interrupted" in durable.error
                        return
                    if mode=="copy-pause":
                        paused=await cancel
                        assert paused["state"]["paused"] and not paused["state"]["running"],paused
                        assert not (root/"fixture-entered-final").exists()
                    elif mode=="copy-failure":
                        failed=await settled()
                        assert failed["status"]=="error" and failed["state"]["phase"]=="copying",failed
                        assert failed["state"]["candidate_generation"]==candidate and "preparation refused" in failed["state"]["error"]
                        (root/"fixture-fail-copy").unlink()
                    if mode in ("copy-pause","copy-failure"):
                        resumed=await client.request("memory.swap-resume",{"job_id":job_id})
                        assert resumed["status"]=="ok" and resumed["state"]["running"] and not resumed["state"]["paused"] and not resumed["state"]["error"],resumed
                        assert storage.current()=="initial" and not storage.is_frozen("initial")
                if live_notice:
                    await wait_file("notice")
                    assert storage.current()=="initial" and not storage.is_frozen("initial")
                    assert not (root/"fixture-entered-final").exists()
                    if mode == "memory-notice":
                        route_path = root / "channel/last_user_route.json"
                        observed = route_path.read_bytes()
                        count = len(model_calls)
                        chat = await send("new dialogue while notice pending", "notice-turn")
                        await asyncio.sleep(.15)
                        assert not chat.done() and len(model_calls) == count
                        assert route_path.read_bytes() == observed
                    if mode == "memory-notice-changed":
                        route = root / "channel/last_user_route.json"
                        raw = json.loads(route.read_text())
                        raw["control_scope_key"] = "changed-fixture"
                        route.write_text(json.dumps(raw))
                    if mode == "memory-notice-pause":
                        cancel=asyncio.create_task(client.request("memory.swap-cancel",{"job_id":job_id}))
                        await asyncio.sleep(.15)
                        assert not cancel.done() and not store.load(job_id).paused
                    if mode == "memory-notice-shutdown":
                        proc.send_signal(signal.SIGTERM)
                        await asyncio.sleep(.15)
                        assert proc.returncode is None
                    (root/"fixture-release-notice").touch()
                    if mode == "memory-notice-shutdown":
                        await asyncio.wait_for(proc.wait(),15)
                        assert proc.returncode==0,(logs,await err_task)
                        durable=store.load(job_id)
                        assert "Migration interrupted" in durable.error and not durable.paused
                        assert storage.current()=="initial" and not storage.is_frozen("initial")
                        assert not (root/"fixture-entered-final").exists() and not embedding_calls
                        return
                    if mode == "memory-notice-pause":
                        paused=await cancel
                        assert paused["state"]["paused"] and not paused["state"]["running"]
                    elif mode != "memory-notice":
                        failed=await settled()
                        assert failed["status"]=="error" and "external user route" in failed["state"]["error"], failed
                    if mode != "memory-notice":
                        assert storage.current()=="initial" and not storage.is_frozen("initial") and not embedding_calls
                        assert not (root/"fixture-entered-final").exists()
                        proc.send_signal(signal.SIGTERM)
                        await asyncio.wait_for(proc.wait(),15)
                        assert proc.returncode==0,(logs,await err_task)
                        return
                if mode == "external-notice":
                    failed=await settled()
                    assert failed["status"]=="error" and "external user route" in failed["state"]["error"]
                    assert storage.current()=="initial" and not storage.is_frozen("initial") and not embedding_calls
                else:
                    await wait_file("final")
                    candidate=store.load(job_id).candidate_generation
                    assert storage.is_frozen("initial") and storage.current()=="initial"
                    if mode=="pause":
                        cancel=asyncio.create_task(client.request("memory.swap-cancel",{"job_id":job_id}))
                        await asyncio.sleep(.15)
                        assert not cancel.done() and not store.load(job_id).paused
                    elif mode=="publish-failure":
                        with storage.connection(write=True) as con:
                            con.execute("CREATE TRIGGER refuse_publish BEFORE UPDATE ON memory_head BEGIN SELECT RAISE(ABORT,'fixture'); END")
                    elif mode=="bind-failure":
                        with sqlite3.connect(storage.path(candidate)) as con:
                            con.execute("CREATE TRIGGER refuse_bind BEFORE INSERT ON memory_embedding_configuration BEGIN SELECT RAISE(ABORT,'fixture'); END")
                    elif mode=="shutdown":
                        proc.send_signal(signal.SIGTERM)
                        await asyncio.sleep(.2)
                        assert proc.returncode is None and storage.is_frozen("initial")
                    elif mode=="new":
                        count=len(model_calls)
                        chat=await send("new dialogue during maintenance","maintenance-turn")
                        await asyncio.sleep(.15)
                        assert len(model_calls)==count
                    (root/"fixture-release-final").touch()
                    if mode=="shutdown":
                        await asyncio.wait_for(proc.wait(),15)
                        assert proc.returncode==0,(logs,await err_task)
                        durable=store.load(job_id)
                        assert storage.current()==candidate and durable.phase is SwapPhase.COMMITTED
                        assert not storage.is_frozen("initial") and not embedding_calls
                        return
                    if mode=="bind-failure":
                        await asyncio.wait_for(proc.wait(),15)
                        durable=store.load(job_id)
                        assert storage.current()==candidate and durable.phase is SwapPhase.COMMITTED and durable.error
                        assert not storage.is_frozen("initial") and not embedding_calls
                        assert any(e["event"]=="memory_swap_generation_failed" and e["extent"]==1 for e in logs),logs
                        return
                    if mode=="pause":
                        paused=await cancel
                        assert paused["state"]["paused"] and not paused["state"]["running"],paused
                        assert store.load(job_id).phase is SwapPhase.COMMITTED and storage.current()==candidate and not embedding_calls
                        await client.request("memory.swap-resume",{"job_id":job_id})
                    finished=await settled()
                    if mode=="publish-failure":
                        assert finished["status"]=="error" and finished["state"]["phase"]=="ready"
                        assert storage.current()=="initial" and not storage.is_frozen("initial") and not embedding_calls
                    else:
                        assert finished["state"]["phase"]=="complete" and finished["state"]["indexes_ready"],finished
                        assert storage.current()==candidate and embedding_calls
                        assert not storage.is_frozen("initial") and storage.is_retired("initial")
                        if chat is not None:
                            await chat
                        after=await send("ordinary dialogue after publication","after-turn")
                        assert (await after)["type"]!="error"
                proc.send_signal(signal.SIGTERM)
                await asyncio.wait_for(proc.wait(),15)
                assert proc.returncode==0,(logs,await err_task)
            finally:
                (root/"fixture-release-copy").touch()
                (root/"fixture-release-final").touch()
                (root/"fixture-release-notice").touch()
                for writer in writers:
                    writer.close()
                    await writer.wait_closed()
                if proc.returncode is None:
                    proc.terminate()
                    await asyncio.wait_for(proc.wait(),15)
                await err_task
                if start is not None and not start.done():
                    start.cancel()
        asyncio.run(run())
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)

def test_common_generation_refuses_copy_without_launch_delivery(tmp_path, provider):
    url,_=provider
    root=tmp_path/"runtime"
    db=_seed(root,url)
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("fixture-socket","socket",str(root/"pal.sock"),1,None,None,0,1,0,0,0,'{}','{}',"created","original",None))
    _legacy(root,SEED,{})
    for gate in ("admit","copy"):
        (root/f"fixture-hold-{gate}").touch()
    registry=_language_registry(tmp_path/"language.json")
    declaration=json.loads(registry.read_text())
    declaration.update(schema=2,providers=[],review_provider={"provider":"sqlite_vec_l3",
        "module":"tests.isolated_demo.developer.memory_generation_fixture_provider","index_refresh":True})
    registry.write_text(json.dumps(declaration))
    async def run():
        proc=await asyncio.create_subprocess_exec(*_native_image_args(_build(),root,registry),
            stdout=asyncio.subprocess.PIPE,stderr=asyncio.subprocess.PIPE,env=_edge_environment())
        try:
            ready=json.loads(await asyncio.wait_for(proc.stdout.readline(),60))
            assert ready["event"]=="ready",ready
            client=SidecarRpcClient(configuration_endpoint(root),request_timeout_seconds=20)
            request=asyncio.create_task(client.request("memory.swap",{"name":"sqlite_vec_l3"}))
            async with asyncio.timeout(10):
                while not (root/"fixture-entered-admit").exists():
                    await asyncio.sleep(.01)
            request.cancel()
            await asyncio.gather(request,return_exceptions=True)
            # Physical describe is joined only after the caller retired
            # its route. The exact launch reply cannot be acknowledged.
            await asyncio.sleep(.15)
            (root/"fixture-release-admit").touch()
            storage=MemoryStorage(root)
            async with asyncio.timeout(10):
                while True:
                    with storage.connection() as conn:
                        present=conn.execute("SELECT 1 FROM sqlite_master WHERE name='memory_swap_jobs'").fetchone()
                    if present:
                        jobs=SwapStore(storage).pending()
                        if jobs and jobs[0].error:
                            break
                    await asyncio.sleep(.02)
            assert len(jobs)==1 and jobs[0].phase is SwapPhase.PREPARING
            assert "notice was not delivered" in jobs[0].error or "interrupted" in jobs[0].error
            assert not (root/"fixture-entered-copy").exists() and storage.current()=="initial"
        finally:
            for gate in ("admit","copy"):
                (root/f"fixture-release-{gate}").touch()
            if proc.returncode is None:
                proc.terminate()
            await asyncio.wait_for(proc.communicate(),15)
    asyncio.run(run())
