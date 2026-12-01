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


@pytest.mark.parametrize("mode", ["swap", "unsupported", "error", "cancel", "advanced_response", "bad_json", "bad_error_json"])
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
                value["choices"][0]["message"]["reasoning_details"] = [{"opaque": "unsupported semantic evidence"}]
            data = b"not-json" if mode in {"bad_json", "bad_error_json"} else json.dumps(value).encode()
            self.send_response(429 if mode in {"error", "bad_error_json"} else 200)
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


def stream_frames(anthropic):
    """Two text fragments plus partial usage snapshots, with no SDK objects."""
    if anthropic:
        values = [
            {"type": "message_start", "message": {"id": "streamed", "model": "offline", "role": "assistant",
             "content": [], "usage": {"input_tokens": 10, "cache_read_input_tokens": 4, "cache_creation_input_tokens": 2,
                                      "output_tokens": 0}}},
            {"type": "content_block_start", "index": 0, "content_block": {"type": "text", "text": ""}},
            {"type": "content_block_delta", "index": 0, "delta": {"type": "text_delta", "text": "native "}},
            {"type": "content_block_stop", "index": 0},
            {"type": "content_block_start", "index": 1, "content_block": {"type": "text", "text": ""}},
            {"type": "content_block_delta", "index": 1, "delta": {"type": "text_delta", "text": "继续"}},
            {"type": "content_block_stop", "index": 1},
            {"type": "message_delta", "delta": {"stop_reason": "end_turn"}, "usage": {"output_tokens": 3}},
            {"type": "message_stop"},
        ]
        return [f"event: {v['type']}\ndata: {json.dumps(v, ensure_ascii=False)}\n\n".encode() for v in values]
    values = [
        {"id": "streamed", "model": "offline", "choices": [{"index": 0, "delta": {"role": "assistant", "content": None}}]},
        {"choices": [{"index": 0, "delta": {"content": "native ", "reasoning_content": None}}]},
        {"choices": [{"index": 0, "delta": {"content": "继续"}}]},
        {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
        {"choices": [], "usage": {"prompt_tokens": 10, "prompt_tokens_details": {"cached_tokens": 4}}},
        {"choices": [], "usage": {"completion_tokens": 3, "completion_tokens_details": {"reasoning_tokens": 0}}},
    ]
    return [f"data: {json.dumps(v, ensure_ascii=False)}\n\n".encode() for v in values] + [b"data: [DONE]\n\n"]


@pytest.mark.parametrize("shape", ["completion", "anthropic"])
@pytest.mark.parametrize("case", ["success", "cancel", "marker_cancel", "error", "malformed", "truncated", "json"])
def test_stream_observations_and_join(native, shape, case):
    anthropic = shape == "anthropic"
    seen = []
    release = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            assert self.path == ("/v1/messages" if anthropic else "/v1/chat/completions")
            if not body.get("stream") or case == "json":
                if anthropic:
                    value = {"role": "assistant", "content": [{"type": "text", "text": "native 继续"}], "stop_reason": "end_turn"}
                else:
                    value = {"choices": [{"message": {"role": "assistant", "content": "native 继续"}, "finish_reason": "stop"}]}
                data = json.dumps(value).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            assert self.headers["Accept"] == "text/event-stream"
            frames = stream_frames(anthropic)
            hold = case in {"success", "cancel", "marker_cancel", "error", "malformed"}
            if case == "cancel":
                frames = frames[:3 if anthropic else 2]
            elif case == "error":
                error = {"type": "error", "error": {"code": "offline_limit"}}
                frames = frames[:3 if anthropic else 2] + [f"data: {json.dumps(error)}\n\n".encode()]
            elif case == "malformed":
                frames = frames[:3 if anthropic else 2] + [b"data: not-json\n\n"]
            elif case == "truncated":
                # No semantic finish, but a clean physical EOF.
                frames = frames[:3 if anthropic else 2]
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream; charset=utf-8")
            if hold:
                # Do not send a physical EOF until the client has already
                # joined. A semantic terminal must close its unread tail.
                self.send_header("Transfer-Encoding", "chunked")
            else:
                self.send_header("Content-Length", str(sum(map(len, frames))))
            self.end_headers()
            try:
                for frame in frames:
                    # Fragment wire framing and split multibyte UTF-8.
                    for i in range(0, len(frame), 7):
                        part = frame[i:i+7]
                        self.wfile.write(f"{len(part):x}\r\n".encode() + part + b"\r\n" if hold else part)
                    self.wfile.flush()
                if hold:
                    release.wait(12)
                    self.wfile.write(b"0\r\n\r\n")
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    req = request()
    try:
        result = subprocess.run([*(str(p) for p in native), f"http://127.0.0.1:{server.server_port}/v1",
                                 f"stream_{shape}_{case}"], input=json.dumps(request_to_payload(req)), text=True,
                                capture_output=True, timeout=15)
        assert result.returncode == 0, (result.stdout, result.stderr)
        rows = json.loads(result.stdout)
        wire_shape = WireShape.ANTHROPIC_MESSAGES if anthropic else WireShape.OPENAI_COMPLETION
        expected = codec_for_shape(wire_shape).encode(req, ShapeContext(wire_shape, "endpoint", "offline")).payload
        expected["stream"] = True
        if not anthropic:
            expected["stream_options"] = {"include_usage": True}
        assert seen[0] == expected
        if case not in {"success", "json"}:
            assert len(seen) == 1 and not rows
            return
        assert len(rows) == 1 and len(seen) == 2
        response = rows[0]["response"]
        assert response["message"]["parts"][0]["text"] == "native 继续"
        assert response["finish_reason"] == "stop"
        replay = response["message"]["replay"]["payload"]
        assert seen[1]["messages"][-1] == ({"role": "assistant", "content": replay["content"]} if anthropic else replay["message"])
        if case == "json":
            assert not rows[0]["observations"]
            return
        assert response["provider_generation_id"] == "streamed"
        assert response["usage"]["input_tokens"] == (16 if anthropic else 10)
        assert response["usage"]["uncached_input_tokens"] == (10 if anthropic else 6)
        assert response["usage"]["cached_input_tokens"] == 4
        assert response["usage"]["output_tokens"] == 3
        expected_observations = [{"text": "native "}, {"text": "继续"}]
        if anthropic:
            expected_observations.insert(1, {"item_id": "stream-message:0"})
            expected_observations.append({"item_id": "stream-message:1"})
            assert replay["content"] == [{"type": "text", "text": "native "}, {"type": "text", "text": "继续"}]
            assert response["message"]["metadata"]["committed_items"] == [
                {"item_id": f"stream-message:{i}", "item_kind": "message"} for i in range(2)]
        else:
            assert replay["message"]["reasoning_content"] is None
        assert rows[0]["observations"] == expected_observations
    finally:
        release.set()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_stream_generation_survives_shape_replacement(native):
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            data = b"".join(stream_frames(self.path == "/v1/messages"))
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        result = subprocess.run([*(str(p) for p in native), f"http://127.0.0.1:{server.server_port}/v1", "stream_swap"],
                                input=json.dumps(request_to_payload(request())), text=True, capture_output=True, timeout=15)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert len(seen) == 2 and all(body["stream"] for body in seen)
        rows = json.loads(result.stdout)
        assert [r["message"]["message_id"] for r in rows] == ["old-message", "new-message"]
        assert [r["message"]["parts"][0]["text"] for r in rows] == ["native 继续", "native 继续"]
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)
