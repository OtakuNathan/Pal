"""Memory tools on the real socket, resident, FF and physical language image."""
from __future__ import annotations

from contextlib import closing
import json
from pathlib import Path
from shutil import copyfile
import signal
import sqlite3
import subprocess

from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _read_ready_event, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED, _index_rows
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _installed_language_args


def test_resident_recall_memory(tmp_path):
    root = tmp_path / "runtime"
    requests = []

    def handle(req):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("mem1", [
                ("bad", "recall_memory", {"limit": True}),
                ("foreign", "recall_memory", {"provider_id": "unmounted", "mem_ref": ref}),
                ("exact", "recall_memory", {"mem_ref": ref, "kind": "fact"}),
            ])
        return _text_reply("mem2", "Recall finished.")

    server, url = _start_model_server(handle)
    try:
        db = _seed(root, url)
        with closing(sqlite3.connect(db)) as conn, conn:
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute(
                "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
            )
        _legacy(root, SEED, {})
        before = _index_rows(root)
        ref = before[0][0]
        manifest = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
        manifest.parent.mkdir(parents=True, exist_ok=True)
        copyfile(Path(__file__).resolve().parents[3] / "src/pal/plugins_builtin/sqlite_vec_l3/plugin.toml", manifest)
        (root / "config").mkdir(exist_ok=True)
        (root / "config/native_tool_providers.json").write_text(json.dumps({
            "modules": ["pal.plugins_builtin.memory.native_tools", "pal.plugins_builtin.checklist.native_tools"],
        }))
        cmd = _installed_language_args(_build(), root) + ["--enable-tools"]
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=_edge_environment())
        try:
            _read_ready_event(proc)
            frames = _send_socket_turn(root / "pal.sock", "Find my saved fact")
            assert "Recall finished." in "".join(str(f.get("text", "")) for f in frames), frames
        finally:
            proc.send_signal(signal.SIGINT)
            rest, errors = proc.communicate(timeout=20)
        assert proc.returncode == 0, (rest, errors)
        assert len(requests) == 2
        assert requests[0]["tools"] == requests[1]["tools"]
        tools = {t["function"]["name"]: t["function"] for t in requests[0]["tools"]}
        assert "mem_ref" in tools["recall_memory"]["parameters"]["properties"]
        assert "remember_memory" not in tools["recall_memory"]["description"]
        results = {m["tool_call_id"]: _message_texts({"messages": [m]}) for m in requests[1]["messages"] if m.get("role") == "tool"}
        assert "invalid_arguments" in results["bad"]
        assert "unavailable" in results["foreign"] and ref not in results["foreign"]
        assert ref in results["exact"] and "lookup_status: found" in results["exact"]
        assert _index_rows(root) == before
    finally:
        server.shutdown()
        server.server_close()
