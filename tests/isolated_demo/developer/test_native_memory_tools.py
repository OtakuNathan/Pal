"""Memory tools on the real socket, resident, FF and physical language image."""
from __future__ import annotations

from contextlib import closing
import json
import os
from pathlib import Path
from shutil import copyfile
import re
import signal
import sqlite3
import subprocess

import pytest

from pal.memory.storage import MemoryStorage

from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _read_ready_event, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED, _index_rows
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _installed_language_args


@pytest.mark.parametrize("writes,window,search", [
    (False, 32768, False), (True, 32768, False), pytest.param(True, 4096, False, id="small"),
    pytest.param(False, 32768, "lexical", id="lexical"),
    pytest.param(False, 32768, "vector", id="vector"),
    pytest.param(False, 32768, "failed-vector", id="failed-vector"),
])
def test_resident_memory_tools(tmp_path, writes, window, search):
    root = tmp_path / "runtime"
    requests = []

    refs = []

    def handle(req):
        requests.append(req)
        if writes:
            if len(requests) == 1:
                return _tool_calls_reply("mem1", [
                    ("invalid", "remember_memory", {"kind": "case", "summary": "bad", "search_text": "bad"}),
                    ("create", "remember_memory", {"kind": "fact", "summary": "fresh private fact", "search_text": "fresh"}),
                ])
            if len(requests) in (2, 3):
                last = _message_texts({"messages": [req["messages"][-1]]})
                match = re.search(r"mem_ref: (fact:fact_[a-z0-9]+)", last)
                if not match:
                    return _text_reply("fail", "Missing mutation receipt: " + last)
                refs.append(match[1])
                if len(requests) == 2:
                    return _tool_calls_reply("mem2", [
                        ("fact_star", "update_memory", {
                            "mem_ref": refs[0], "content": "do not write this",
                            "star": dict.fromkeys(("situation", "task", "action", "result"), "private fixture value"),
                        }),
                        ("bad_topics", "update_memory", {
                            "mem_ref": refs[0], "content": "do not write this", "topics": ["fixture", 42],
                        }),
                        ("replace", "update_memory", {"mem_ref": refs[0], "content": "corrected private fact"}),
                    ])
                return _tool_calls_reply("mem3", [
                    ("read", "recall_memory", {"mem_ref": refs[1]}),
                    ("old", "recall_memory", {"mem_ref": refs[0]}),
                    ("history", "call_tool", {"name": "read_memory_history", "args": {"mem_ref": refs[1]}}),
                ])
            if len(requests) == 4:
                return _tool_calls_reply("mem4", [
                    ("bad_ref", "forget_memory", {"mem_ref": False}),
                    ("erase", "forget_memory", {"mem_ref": refs[1]}),
                ])
            if len(requests) == 5:
                return _tool_calls_reply("mem5", [
                    ("after", "recall_memory", {"mem_ref": refs[1]}),
                    ("prior", "recall_memory", {"mem_ref": refs[0]}),
                    ("forgotten", "call_tool", {"name": "read_memory_history", "args": {"mem_ref": refs[1]}}),
                ])
            return _text_reply("mem6", "Recall finished.")
        if len(requests) == 1:
            return _tool_calls_reply("mem1", [
                ("bad", "recall_memory", {"limit": True}),
                ("foreign", "recall_memory", {"provider_id": "unmounted", "mem_ref": ref}),
                ("exact", "recall_memory", {"mem_ref": ref, "kind": "fact"}),
                *([("search", "recall_memory", {"queries": ["first", "清单"], "kind": "fact"})] if search else []),
            ])
        return _text_reply("mem2", "Recall finished.")

    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from threading import Thread

    embedding_calls = []

    class Ollama(BaseHTTPRequestHandler):
        def respond(self, code, payload):
            body = json.dumps(payload).encode()
            self.send_response(code)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            embedding_calls.append(self.path)
            self.respond(200, {"models": [{"name": "bge-m3:latest", "digest": "fixture"}]})

        def do_POST(self):
            embedding_calls.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            if search == "failed-vector":
                self.respond(503, {"error": "temporary refusal"})
            else:
                self.respond(200, {"embeddings": [[1.0, 0.0]]})

    embedding = None
    if search:
        embedding = ThreadingHTTPServer(("127.0.0.1", 0), Ollama)
        worker = Thread(target=embedding.serve_forever, daemon=True)
        worker.start()
    server, url = _start_model_server(handle)
    try:
        db = _seed(root, url)
        with closing(sqlite3.connect(db)) as conn, conn:
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute("UPDATE llm_endpoints SET context_window = ?", (window,))
            conn.execute(
                "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
            )
        if embedding is not None:
            with (root / "config.toml").open("a") as config:
                config.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{embedding.server_port}"\n')
        seed = SEED
        if search in ("vector", "failed-vector"):
            seed = seed.replace("provider.close()", """
from pal.memory.repository import serialize_vector
items = list(provider.repository.database.execute_sql("SELECT embedding_id FROM memory_embeddings"))
assert len(items) == 2
for (key,), vector in zip(items, [[1.,0.],[0.,1.]]):
    provider.repository.upsert_vector_blob(embedding_id=key,vector_blob=serialize_vector(vector),dimension=2,
                                            profile=provider.migration_identity)
    provider.repository.mark_embedding_ready(embedding_id=key, norm=1.0)
provider.close()
""")
        _legacy(root, seed, {})
        if search == "lexical":
            # Unbound vector space exercises lexical-only retrieval without
            # sending a request to any embedding server.
            with closing(sqlite3.connect(root / "memory/generations/initial/memory.sqlite3")) as db, db:
                db.execute("DELETE FROM memory_embedding_space")
        before = _index_rows(root)
        ref = before[0][0]
        manifest = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
        manifest.parent.mkdir(parents=True, exist_ok=True)
        copyfile(Path(__file__).resolve().parents[3] / "python/pal/plugins_builtin/sqlite_vec_l3/plugin.toml", manifest)
        (root / "config").mkdir(exist_ok=True)
        modules = ["pal.plugins_builtin.memory.native_tools", "pal.plugins_builtin.checklist.native_tools"]
        if writes:
            modules.append("pal.plugins_builtin.memory.native_mutations")
        (root / "config/native_tool_providers.json").write_text(json.dumps({"modules": modules}))
        env = _edge_environment()
        if prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX"):
            cmd = [str(Path(prefix).resolve() / "bin/pal"), "run", "--runtime-root", str(root)]
            for key in ("PYTHONPATH", "PYTHONHOME", "LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"):
                env.pop(key, None)
        else:
            cmd = _installed_language_args(_build(), root) + ["--enable-tools"]
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
        try:
            _read_ready_event(proc)
            frames = _send_socket_turn(root / "pal.sock", "Find my saved fact")
            if window == 32768:
                assert "Recall finished." in "".join(str(f.get("text", "")) for f in frames), frames
        finally:
            proc.send_signal(signal.SIGINT)
            rest, errors = proc.communicate(timeout=20)
        assert proc.returncode == 0, (rest, errors)
        if window == 4096:
            assert not requests
            failure = json.loads(frames[-1]["error_text"])[0]["failure"]
            assert "No closed history" in failure.get("diagnostic", ""), failure
            assert _index_rows(root) == before
            return
        assert len(requests) == (6 if writes else 2)
        assert all(requests[0]["tools"] == req["tools"] for req in requests[1:])
        tools = {t["function"]["name"]: t["function"] for t in requests[0]["tools"]}
        assert "mem_ref" in tools["recall_memory"]["parameters"]["properties"]
        assert "remember_memory" not in tools["recall_memory"]["description"]
        results = {m["tool_call_id"]: _message_texts({"messages": [m]}) for m in requests[-1]["messages"] if m.get("role") == "tool"}
        if writes:
            assert {"remember_memory", "update_memory", "forget_memory"} <= tools.keys()
            for call_id, message in {
                "invalid": "remember_memory: star is required when kind is case",
                "fact_star": "update_memory: star is not allowed for a fact: mem_ref; omit star",
                "bad_topics": "update_memory: topics[1] must be a string",
                "bad_ref": "forget_memory: mem_ref must be a string",
            }.items():
                assert json.loads(results[call_id]) == {
                    "ok": False, "error": {"code": "invalid_arguments", "message": message,
                                            "retry": "correct_input", "effect": "not_started"},
                }
            assert refs[0] != refs[1]
            assert "corrected private fact" in results["read"]
            assert "superseded" in results["old"] and refs[1] in results["old"]
            assert "read_memory_history" not in tools
            assert "fresh private fact" in results["history"] and refs[1] in results["history"]
            assert json.loads(results["forgotten"].removeprefix("Historical memory originals:\n")) == {"historical": True, "items": []}
            assert "deleted: True" in results["erase"]
            assert "lookup_status: deleted" in results["after"] and "lookup_status: deleted" in results["prior"]
            storage = MemoryStorage(root, read_only=True)
            assert all(storage.is_deleted(value) for value in refs)
            assert not storage.is_deleted(ref)
            return
        assert not {"remember_memory", "update_memory", "forget_memory"} & tools.keys()
        assert "invalid_arguments" in results["bad"]
        assert "unavailable" in results["foreign"] and ref not in results["foreign"]
        assert ref in results["exact"] and "lookup_status: found" in results["exact"]
        if search:
            assert "first" in results["search"], results
            assert ("second" in results["search"]) == (search == "vector"), results
            if search == "lexical":
                assert not embedding_calls
            else:
                assert embedding_calls == ["/api/tags", ("/api/embed", {
                    "input": ["first\n清单"], "keep_alive": "5m", "model": "bge-m3",
                })]
        assert _index_rows(root) == before
    finally:
        if embedding is not None:
            embedding.shutdown()
            worker.join()
            embedding.server_close()
        server.shutdown()
        server.server_close()
