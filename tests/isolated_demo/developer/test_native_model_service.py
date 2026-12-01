"""Real shape .so modules, one Portal contract, FF invocation and loopback I/O."""
from __future__ import annotations

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import threading

import pytest
from pal.llm.ir import LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR, GenerationPolicyIR, ThinkingLevel, WireShape, PromptRegionIR
from pal.llm.serde import request_to_payload
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext


@pytest.fixture
def native():
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model module build not supplied")
    root = Path(root).resolve()
    return (root / "native_model_service_driver", root / "pal_model_openai_completion.so", root / "pal_model_anthropic_messages.so")


def request():
    return LLMRequestIR((
        LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("System rules"),), message_id="s", prompt_region=PromptRegionIR.STABLE_SYSTEM),
        LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("Developer rules"),), message_id="d"),
        LLMMessageIR(MessageRole.USER, (TextPartIR("hello"),), message_id="u1"),
        LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("previous reply"),), message_id="a"),
        LLMMessageIR(MessageRole.USER, (TextPartIR("继续"),), message_id="u2"),
    ), (), GenerationPolicyIR(128, .2, ThinkingLevel.OFF))


@pytest.mark.parametrize("mode", ["swap", "unsupported", "error", "cancel", "advanced_response"])
def test_native_shape_module_call_and_retirement(native, mode):
    seen = []
    release = threading.Event()
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        def log_message(self, *_):
            pass
        def do_POST(self):
            assert self.headers["X-Arbitrary"] == "one"
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            if self.path == "/v1/chat/completions":
                value = {"id": "completion", "model": "offline", "choices": [{"index": 0,
                    "message": {"role": "assistant", "content": "native completion"}, "finish_reason": "stop"}],
                    "usage": {"prompt_tokens": 10, "completion_tokens": 3}}
            elif self.path == "/v1/messages":
                assert self.headers["anthropic-version"] == "2023-06-01"
                value = {"id": "message", "model": "offline", "role": "assistant", "type": "message",
                    "content": [{"type": "text", "text": "native messages"}], "stop_reason": "end_turn",
                    "usage": {"input_tokens": 11, "output_tokens": 4}}
            else:
                pytest.fail(f"unexpected route {self.path}")
            if mode == "error":
                value = {"error": {"code": "offline_limit"}}
            elif mode == "advanced_response":
                value["choices"][0]["message"]["reasoning_content"] = "unsupported semantic evidence"
            data = json.dumps(value).encode()
            self.send_response(429 if mode == "error" else 200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            if mode == "cancel":
                self.wfile.flush(); release.wait(3)
            try:
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass
    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
    req = request()
    try:
        result = subprocess.run([*(str(p) for p in native), f"http://127.0.0.1:{server.server_port}/v1", mode],
            input=json.dumps(request_to_payload(req), ensure_ascii=False), text=True, capture_output=True, timeout=15)
        assert result.returncode == 0, (result.stdout, result.stderr)
        rows = json.loads(result.stdout)
        if mode == "swap":
            assert len(rows) == 2 and len(seen) == 2
            assert [row["message"]["parts"][0]["text"] for row in rows] == ["native completion", "native messages"]
            assert [row["usage"]["input_tokens"] for row in rows] == [10, 11]
            assert [row["message"]["message_id"] for row in rows] == ["old-message", "new-message"]
            wire = dict(seen)
            for shape, path in [(WireShape.OPENAI_COMPLETION,"/v1/chat/completions"), (WireShape.ANTHROPIC_MESSAGES,"/v1/messages")]:
                expected = codec_for_shape(shape).encode(req, ShapeContext(shape,"endpoint","offline")).payload
                assert wire[path] == expected
        elif mode == "unsupported":
            assert not seen and not rows
        else:
            assert len(seen) == 1 and not rows
    finally:
        release.set(); server.shutdown(); server.server_close(); thread.join(2)
