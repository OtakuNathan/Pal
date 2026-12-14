"""Actual native resident's human-only bounded index refresh on an exact provider."""
from __future__ import annotations

import asyncio
from contextlib import closing
import fcntl
import signal
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import sqlite3
from shutil import copytree, copyfile
from threading import Event, Thread
from pathlib import Path

import pytest

from pal.control.configuration import configuration_endpoint
from pal.foundation.sidecar import SidecarRpcClient, SidecarRpcError
from pal.channel.endpoints.socket_protocol import pack_socket_message
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _command, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _language_registry, _edge_environment, _native_image_args, _installed_language_args


SEED = """
import json, sys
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
for name in ['first','second']:
    result = provider.commit(L3CommitRequest(kind='fact', title=name, summary=name, search_text=name))
    assert result.status == 'ok'
provider.close()
print(json.dumps({'seeded':True}))
"""
ORACLE = """
import json,sys
from pathlib import Path
from types import SimpleNamespace
from pal.core.runtime_config import RuntimeConfig
from pal.memory.embedding import build_ollama_embedding_provider_from_config
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
root = Path(sys.argv[1])
provider = SQLiteVecL3Plugin(service=SimpleNamespace(), repository=MemoryStorage(root).open(),
    embedding_provider=build_ollama_embedding_provider_from_config(RuntimeConfig.load(root)))
state = provider.refresh_indexes(**json.load(sys.stdin))
provider.close()
failed = bool(state.get('last_embedding_error') or state.get('read_only') or state.get('detail') == 'embedding-provider-unavailable')
print(json.dumps({'status':'error' if failed else 'ok','activation':'live','state':{'provider_id':'sqlite_vec_l3',**state}}))
"""


def _index_rows(root):
    with closing(sqlite3.connect(root / "memory/generations/initial/memory.sqlite3")) as db, db:
        return db.execute("SELECT document_id,index_status,provider_id,model_name FROM memory_embeddings ORDER BY document_id").fetchall()


def _index_payload(root):
    import sqlite_vec
    with closing(sqlite3.connect(root / "memory/generations/initial/memory.sqlite3")) as db:
        db.enable_load_extension(True)
        sqlite_vec.load(db)
        db.enable_load_extension(False)
        dimension = db.execute("SELECT dimension FROM memory_embedding_space").fetchone()
        entries = db.execute("""SELECT e.embedding_id,e.embedding_norm,e.last_error,v.vector_blob,v.dimension
             FROM memory_embeddings e LEFT JOIN memory_embedding_vec v USING (embedding_id)
             ORDER BY e.embedding_id""").fetchall()
        tables = db.execute("SELECT name FROM sqlite_master WHERE sql LIKE '%USING vec0(%' ORDER BY name").fetchall()
        vectors = [(name, db.execute(f'SELECT rowid,embedding FROM "{name}" ORDER BY rowid').fetchall())
                   for name, in tables]
        return dimension, entries, vectors


@pytest.mark.parametrize("mode", ["normal", "installed", "failed", "retry", "edited", "rollback", "frozen", "review_only", "changed_binding", "shutdown", "missing_facet", "malformed_receipt"])
def test_actual_native_index_refresh_matches_legacy(tmp_path, provider, mode):
    failed = mode == "failed"
    entered, release = Event(), Event()
    url, _ = provider
    embedding_requests = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            value = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert self.path == "/api/embed"
            embedding_requests.append(value)
            if mode == "shutdown" and len(embedding_requests) == 2:
                entered.set()
                assert release.wait(10)
            if mode == "edited" and len(embedding_requests) == 2:
                with closing(sqlite3.connect(root / "memory/generations/initial/memory.sqlite3", timeout=0)) as db, db:
                    db.execute("UPDATE memory_facts SET content_revision=content_revision+1,search_text='replaced'")
            if failed:
                response = {"error": "synthetic embedding refusal"}
                status = 503
            else:
                response = {"embeddings": [[1.0, 2.0, 3.0] for _ in value["input"]]}
                status = 200
            body = json.dumps(response).encode()
            self.send_response(status)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        root = tmp_path / "r"
        db = _seed(root, url)
        with closing(sqlite3.connect(db)) as connection, connection:
            connection.execute("DELETE FROM channel_endpoints")
            connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                               ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0,
                                0, '{}', '{}', "created", "original", None))
        with (root / "config.toml").open("a") as config:
            config.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{server.server_port}"\n')
        _legacy(root, SEED, {})
        if mode == "retry":
            with closing(sqlite3.connect(root / "memory/generations/initial/memory.sqlite3")) as db, db:
                db.execute("UPDATE memory_embeddings SET index_status='failed' WHERE embedding_id=(SELECT MIN(embedding_id) FROM memory_embeddings)")
        before = _index_rows(root)
        assert len(before) == 2
        assert sorted(row[1] for row in before) == (["failed", "pending"] if mode == "retry" else ["pending", "pending"])
        limit, retry_failed = (2, True) if mode in ("retry", "rollback") else (1, False)
        oracle = tmp_path / "oracle"
        # No SQLite handle may survive a raw filesystem copy: opening and
        # closing the same inode in this process can release POSIX locks.
        copytree(root, oracle)
        expected = _legacy(oracle, ORACLE, {"limit": limit, "retry_failed": retry_failed})
        assert len(embedding_requests) == 1
        if mode == "rollback":
            with closing(sqlite3.connect(root / "memory/generations/initial/memory.sqlite3")) as db, db:
                db.execute("""CREATE TRIGGER reject_second BEFORE INSERT ON memory_embedding_vec
                              WHEN (SELECT COUNT(*) FROM memory_embedding_vec)>0
                              BEGIN SELECT RAISE(ABORT,'reject second vector'); END""")
        initial_payload = _index_payload(root)
        registry = _language_registry(tmp_path / "language.json")
        registration = json.loads(registry.read_text())
        module = {
            "missing_facet": "tests.isolated_demo.developer.python_review_provider_fixture",
            "malformed_receipt": "tests.isolated_demo.developer.python_index_refresh_fixture",
        }.get(mode, "pal.plugins.l3.native_review_facade")
        registration.update(schema=2, providers=[], review_provider={
            "provider": "sqlite_vec_l3", "module": module, "index_refresh": mode != "review_only",
        })
        registry.write_text(json.dumps(registration))
        if mode == "installed":
            manifest = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
            manifest.parent.mkdir(parents=True, exist_ok=True)
            checkout = Path(__file__).resolve().parents[3]
            copyfile(checkout / "python/pal/plugins_builtin/sqlite_vec_l3/plugin.toml", manifest)
            args = _installed_language_args(_build(), root)
        else:
            args = _native_image_args(_build(), root, registry)
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            args = _command(_build() / "pal-native", root, "--language-adapters", str(registry), entry="dialogue-configured-socket")

        async def run():
            proc = await asyncio.create_subprocess_exec(*args, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
                                                        env=_edge_environment())
            stderr_task = asyncio.create_task(proc.stderr.read())
            writer = None
            try:
                ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
                if mode == "missing_facet":
                    assert ready["event"] == "error" and ready["stage"] == "review_provider_open", ready
                    assert await asyncio.wait_for(proc.wait(), 10) != 0
                    assert _index_rows(root) == before
                    return
                assert ready["event"] == "ready" and ready["review_provider_bound"]
                # Startup legitimately recovers an abandoned fence. Freeze after it joins.
                if mode == "frozen":
                    with closing(sqlite3.connect(root / "memory/archive.sqlite3")) as db, db:
                        db.execute("INSERT OR REPLACE INTO memory_settings(key,value) VALUES('frozen_generation','initial')")
                client = SidecarRpcClient(configuration_endpoint(root), request_timeout_seconds=5)
                for params in ({"limit": 0}, {"limit": True}, {"limit": 10001},
                               {"name": "unknown"}, {"retry_failed": 1}, {"other": True}):
                    with pytest.raises(SidecarRpcError, match="Invalid index refresh arguments"):
                        await client.request("memory.refresh-indexes", params)
                assert _index_rows(root) == before and len(embedding_requests) == 1
                if mode in ("review_only", "changed_binding", "malformed_receipt"):
                    if mode == "changed_binding":
                        with closing(sqlite3.connect(root / "memory/archive.sqlite3")) as db, db:
                            db.execute("UPDATE generation_bindings SET provider_id='other-provider' WHERE generation_id='initial'")
                    with pytest.raises(SidecarRpcError, match="Native configuration owner unavailable|provider generation changed|refresh receipt invalid") as refusal:
                        await client.request("memory.refresh-indexes", {"limit": 1})
                    if mode == "changed_binding":
                        assert refusal.value.payload["details"]["extent"] == 0
                    if mode == "malformed_receipt":
                        assert refusal.value.payload["details"]["extent"] == 2
                    assert _index_rows(root) == before and len(embedding_requests) == 1
                else:
                    retry_args = ["--retry-failed"] if retry_failed else []
                    cli = await asyncio.create_subprocess_exec(str(_build() / "pal-native"), "memory", "refresh-indexes",
                        "sqlite_vec_l3", "--limit", str(limit), "--runtime-root", str(root), "--json", *retry_args,
                        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_edge_environment())
                    if mode == "shutdown":
                        assert await asyncio.to_thread(entered.wait, 8)
                        proc.send_signal(signal.SIGTERM)
                        await asyncio.sleep(.2)
                        assert proc.returncode is None
                        with open(root / "packages/.runtime.lock", "a") as lock:
                            with pytest.raises(BlockingIOError):
                                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                        release.set()
                    out, err = await asyncio.wait_for(cli.communicate(), 15)
                    if mode == "shutdown":
                        # A lost human response is not a license to abandon the
                        # physical write or release the root/image early.
                        await asyncio.wait_for(proc.wait(), 20)
                        with open(root / "packages/.runtime.lock", "a") as lock:
                            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                        assert _index_rows(root) == _index_rows(oracle) and _index_payload(root) == _index_payload(oracle)
                        if cli.returncode == 0:
                            assert json.loads(out) == expected
                        return
                    if mode in ("rollback", "frozen"):
                        assert cli.returncode != 0, (out, err)
                        assert _index_payload(root) == initial_payload and _index_rows(root) == before
                    elif mode == "edited":
                        assert cli.returncode == 0 and json.loads(out)["state"]["refreshed"] == 0, (out, err)
                        assert _index_payload(root) == initial_payload and _index_rows(root) == before
                    else:
                        assert cli.returncode == (2 if failed else 0), (out, err)
                        assert json.loads(out) == expected
                        assert len(embedding_requests) == 2 and embedding_requests[0] == embedding_requests[1]
                        assert _index_rows(root) == _index_rows(oracle) and _index_payload(root) == _index_payload(oracle)
                reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
                writer.write(pack_socket_message({"type": "user_message", "request_id": "close", "text": "/quit"}))
                await writer.drain()
                # The resident may deliver its terminal after the quit request.
                await asyncio.wait_for(proc.wait(), 10)
                assert proc.returncode == 0, await stderr_task
            finally:
                release.set()
                if writer:
                    writer.close()
                    await writer.wait_closed()
                if proc.returncode is None:
                    proc.terminate()
                    await asyncio.wait_for(proc.wait(), 10)
                await stderr_task

        asyncio.run(run())
        assert len(embedding_requests) == (1 if mode in ("review_only", "changed_binding", "missing_facet", "malformed_receipt", "frozen") else 2)
    finally:
        release.set()
        server.shutdown()
        server.server_close()
        thread.join()
