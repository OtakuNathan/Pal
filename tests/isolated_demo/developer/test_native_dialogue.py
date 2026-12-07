"""Actual independent ordinary-dialogue owner: typed receipts and durable closure."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sqlite3
import threading

import pytest


@pytest.mark.parametrize("mode", ["json", "stream", "failures", "storage-conflict", "controls", "persisted"])
def test_native_dialogue_owner(mode, tmp_path):
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model build not supplied")
    root = Path(root).resolve()
    driver = root / "native_dialogue_driver"
    if not driver.exists():
        pytest.skip("independent dialogue owner not built")
    seen = []
    bindings = []
    authorizations = []

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            bindings.append(self.headers.get("X-Fixture-Binding"))
            authorizations.append(self.headers.get("Authorization"))
            number = len(seen)
            status = 200
            answer = ("private first answer" if number == 1 else "private second answer")
            if mode == "failures":
                answer = {3: "cancelled answer", 4: "private first answer", 5: "private second answer"}.get(number, "")
            if mode == "controls":
                answer = {1: "private first answer", 2: "private second answer", 3: "private third answer"}[number]
            if mode == "failures" and number == 1:
                status = 429
                data = json.dumps({"error": {"code": "fixture_limit", "message": "fixture refusal"}}).encode()
            elif mode == "failures" and number == 2:
                # An unsolicited, inert call is not an operation. The
                # ordinary dialogue owner has no execution/tool surface.
                data = json.dumps({"id": "provider-2", "model": "offline", "choices": [{
                    "index": 0, "message": {"role": "assistant", "content": None, "tool_calls": [{
                        "id": "fixture", "type": "function", "function": {"name": "fixture_noop", "arguments": "{}"}}]},
                    "finish_reason": "tool_calls"}]}).encode()
            elif mode == "stream":
                frames = [
                    {"id": f"provider-{number}", "model": "offline", "choices": [
                        {"index": 0, "delta": {"role": "assistant", "content": None}}]},
                    {"choices": [{"index": 0, "delta": {"content": answer}}]},
                    {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
                    {"choices": [], "usage": {"prompt_tokens": 20, "completion_tokens": 4}},
                ]
                data = b"".join(f"data: {json.dumps(frame)}\n\n".encode() for frame in frames) + b"data: [DONE]\n\n"
            else:
                data = json.dumps({"id": f"provider-{number}", "model": body["model"], "choices": [
                    {"index": 0, "message": {"role": "assistant", "content": answer}, "finish_reason": "stop"}],
                    "usage": {"prompt_tokens": 20, "completion_tokens": 4}}).encode()
            self.send_response(status)
            self.send_header("Content-Type", "text/event-stream" if mode == "stream" else "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        command = [str(driver), str(root / "pal_model_openai_completion.so"),
                   f"http://127.0.0.1:{server.server_port}/v1", mode]
        if mode == "persisted":
            db = tmp_path / "fixture.sqlite"
            # Private schema identical to the typed endpoint row and settings
            # storage contracts. No credential material is persisted.
            with sqlite3.connect(db) as connection:
                connection.executescript("""
                    CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);
                    INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','fixture-offline','initial');
                    INSERT INTO pal_runtime_settings VALUES('think_level:fixture-offline','off','initial');
                    CREATE TABLE llm_endpoints(
                        endpoint_id TEXT PRIMARY KEY,provider TEXT,model_id TEXT,display_name TEXT,wire_shape TEXT,transport TEXT,
                        base_url TEXT,auth_kind TEXT,credential_ref TEXT,context_window INTEGER,max_output_tokens INTEGER,
                        thinking_levels_blob TEXT,default_thinking_level TEXT,supports_tools INTEGER,supports_streaming INTEGER,
                        supports_vision INTEGER,input_modalities_blob TEXT,output_modalities_blob TEXT,priority INTEGER,enabled INTEGER,
                        capabilities_blob TEXT,notes TEXT);
                """)
                connection.execute("INSERT INTO llm_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                    ("fixture-offline","fixture","offline",None,"openai_completion","http",
                     f"http://127.0.0.1:{server.server_port}/v1","api_key_ref","PAL_SYNTHETIC_HOST_KEY",4096,64,
                     '["off","low","high"]',"off",0,1,0,'["text"]','["text"]',0,1,'{}',None))
                connection.execute("INSERT INTO llm_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                    ("mirror-offline","mirror","offline",None,"openai_completion","http",
                     f"http://127.0.0.1:{server.server_port}/v1","api_key_ref","PAL_SYNTHETIC_HOST_KEY",4096,64,
                     '["off","low","high"]',"off",0,1,0,'["text"]','["text"]',1,1,'{}',None))
            command.append(str(db))
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
        result = subprocess.run(command, capture_output=True, text=True, timeout=60, stdin=subprocess.DEVNULL,
                                env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python",
                                     "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key"})
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert "native dialogue lifecycle passed" in result.stdout
        assert len(seen) == (5 if mode == "failures" else 1 if mode == "storage-conflict" else 3 if mode == "controls" else 2)
        assert all(path == "/v1/chat/completions" and body["model"] == ("offline-b" if mode == "controls" else "offline") and not body.get("tools")
                   for path, body in seen)

        def rows(body):
            def text(message):
                raw = message["content"]
                return raw if isinstance(raw, str) else "".join(part["text"] for part in raw if part["type"] == "text")
            return [(message["role"], text(message)) for message in body["messages"]]

        if mode == "controls":
            assert bindings == ["first", "second", "second"]
            assert [body.get("reasoning_effort") for _, body in seen] == ["high", "low", "low"]
            first, second, third = [rows(body) for _, body in seen]
            assert first == [("system", "<identity>\nnative fixed prompt\n</identity>"), ("user", "first question")]
            assert second[:len(first)] == first
            assert second[len(first)] == ("assistant", "private first answer")
            assert all(text in second[-1][1] for text in ("wrong route", "second question"))
            assert "wrong options" not in str(second)
            assert third[:len(second)] == second
            assert third[len(second):] == [("assistant", "private second answer"), ("user", "third question")]
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        if mode == "storage-conflict":
            assert rows(seen[0][1]) == [("system", "<identity>\nnative fixed prompt\n</identity>"), ("user", "first question")]
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        if mode == "persisted":
            assert authorizations == ["Bearer private-fixture-key", "Bearer private-fixture-key"]
            assert [body.get("reasoning_effort") for _, body in seen] == ["high", "low"]
            with sqlite3.connect(db) as connection:
                assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("mirror-offline",)
            first, second = [rows(body) for _, body in seen]
            assert first == [("system", "<identity>\nnative fixed prompt\n</identity>"), ("user", "first question")]
            assert second[:len(first)] == first
            assert second[len(first):] == [("assistant", "private first answer"), ("user", "second question")]
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        before, after = [rows(body) for _, body in seen[-2:]]
        assert before[0] == ("system", "<identity>\nnative fixed prompt\n</identity>")
        assert "first question" in "".join(text for _, text in before)
        assert "private clarification" in "".join(text for _, text in before)
        assert after[:len(before)] == before
        assert after[len(before):] == [("assistant", "private first answer"), ("user", "second question")]
        assert "fixture_noop" not in json.dumps(after) and "cancelled answer" not in json.dumps(after)
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            print(result.stderr)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)
