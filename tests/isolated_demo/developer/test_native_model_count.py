"""Offline native count operations: shape-owned projection and joined lifetime."""
from __future__ import annotations

from dataclasses import replace

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import threading

import pytest

from pal.llm.context_budget import count_payload
from pal.llm.ir import ReasoningPartIR, ReplayEnvelope, TextPartIR, WireShape
from pal.llm.serde import request_to_payload
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext
from tests.isolated_demo.developer.test_native_model_service import request
from tests.isolated_demo.developer.test_native_tool_model_service import tool_request


SHAPES = (WireShape.OPENAI_RESPONSE, WireShape.ANTHROPIC_MESSAGES, WireShape.GEMINI_INTERACTIONS)


@pytest.fixture
def build():
    value = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not value:
        pytest.skip("native model module build not supplied")
    return Path(value).resolve()


@pytest.mark.parametrize("shape,case", [
    (shape, case) for shape in SHAPES
    for case in ("success", "tools", "zero", "error", "json_error", "bad_json", "bad_error_json", "invalid", "missing", "timeout", "disabled", "disabled_explicit", "bad_option")
] + [
    (WireShape.OPENAI_RESPONSE, "retire"),
    (WireShape.ANTHROPIC_MESSAGES, "capacity"),
    (WireShape.GEMINI_INTERACTIONS, "unprojectable"),
    (WireShape.GEMINI_INTERACTIONS, "thought_summary"),
    (WireShape.GEMINI_INTERACTIONS, "thought_signature"),
    (WireShape.OPENAI_COMPLETION, "unsupported"),
])
def test_native_count(build, shape, case):
    seen = []
    release = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def do_POST(self):
            assert self.headers["X-Arbitrary"] == "one"
            seen.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            if shape == WireShape.ANTHROPIC_MESSAGES:
                assert self.headers["anthropic-version"] == "2023-06-01"
            if shape == WireShape.GEMINI_INTERACTIONS:
                assert self.headers["api-revision"] == "2026-05-20"
            field = "totalTokens" if shape == WireShape.GEMINI_INTERACTIONS else "input_tokens"
            payload = {field: 0 if case == "zero" else 17}
            if case in {"error", "json_error"}:
                payload = {"error": {"code": "offline_limit"}}
            elif case == "invalid":
                payload[field] = -1
            elif case == "missing":
                payload = {}
            elif case == "timeout":
                release.wait(2)
            if case == "capacity":
                # Keep all admitted slots pending until the ninth operation
                # receives its explicit refusal. No extra provider call.
                release.wait(.2)
            encoded = b"not-json" if case in {"bad_json", "bad_error_json"} else json.dumps(payload).encode()
            try:
                self.send_response(429 if case in {"error", "bad_error_json"} else 200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(encoded)))
                self.end_headers()
                self.wfile.write(encoded)
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        thought = case.startswith("thought_")
        req = tool_request() if case == "tools" or thought else request()
        baseline = req
        if thought:
            # google-genai 3.12.0 ThoughtStep -> Content(role="model", parts=...).
            # The signature-only variant has no visible ReasoningPartIR.
            summary = ["one", "two"] if case == "thought_summary" else []
            step = {"type": "thought", "signature": "c2ln"}
            if summary:
                step["summary"] = [{"type": "text", "text": s} for s in summary]
            call = {"type": "function_call", "name": "lookup", "id": "prev", "arguments": {"x": 0}}
            prior = req.messages[-2]
            assistant = replace(prior, parts=(*(ReasoningPartIR(s) for s in summary), *prior.parts),
                                replay=ReplayEnvelope(shape, "endpoint", "offline", {"steps": [step, call]}))
            req = replace(req, messages=(*req.messages[:-2], assistant, req.messages[-1]))
        result = subprocess.run([str(build / "native_model_count_driver"), str(build / f"pal_model_{shape.value}.so"),
                                 str(build / "pal_model_openai_completion.so"), shape.value,
                                 f"http://127.0.0.1:{server.server_port}/v1", "success" if case == "tools" or thought else case],
                                input=json.dumps(request_to_payload(req)), text=True, capture_output=True, timeout=15)
        assert result.returncode == 0, (result.stdout, result.stderr)
        count = json.loads(result.stdout)
        if case in {"disabled", "disabled_explicit", "unsupported", "unprojectable", "bad_option"}:
            assert seen == [] and count is None
            return
        expected = count_payload(shape, codec_for_shape(shape).encode(baseline, ShapeContext(shape, "endpoint", "offline")).payload)
        if thought:
            parts = [{"thought": True, "text": s} for s in summary] or [{"thought": True}]
            parts[0]["thoughtSignature"] = "c2ln"
            expected["generateContentRequest"]["contents"].insert(-2, {"role": "model", "parts": parts})
        path = {
            WireShape.OPENAI_RESPONSE: "/v1/responses/input_tokens",
            WireShape.ANTHROPIC_MESSAGES: "/v1/messages/count_tokens",
            WireShape.GEMINI_INTERACTIONS: "/v1/models/offline:countTokens",
        }[shape]
        assert len(seen) == (9 if case == "capacity" else 1)
        if case == "capacity":
            assert all(item == (path, expected) for item in seen[:8])
            changed = replace(req, messages=(*req.messages[:-1],
                replace(req.messages[-1], parts=(TextPartIR(req.messages[-1].text + " capacity retry"),))))
            assert seen[-1] == (path, count_payload(shape, codec_for_shape(shape).encode(changed, ShapeContext(shape, "endpoint", "offline")).payload))
        else:
            assert all(item == (path, expected) for item in seen)
        assert count == (17 if thought or case in {"success", "tools", "retire", "capacity"} else 0 if case == "zero" else None)
    finally:
        release.set()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_gemini_count_keeps_signed_thoughts_in_frozen_tool_history(build):
    from tests.isolated_demo.developer.test_native_lr_projection import entry, exchange, response, stamp

    shape = WireShape.GEMINI_INTERACTIONS
    origin = tool_request()
    previous = origin.messages[-2]
    steps = [
        {"type": "thought", "signature": "c2ln"},
        {"type": "thought", "summary": [{"type": "text", "text": "plan"}], "signature": "c2lnMg=="},
        {"type": "function_call", "name": "lookup", "id": "prev", "arguments": {"x": 0}},
    ]
    assistant = replace(previous, parts=(ReasoningPartIR("plan"), *previous.parts),
                        replay=ReplayEnvelope(shape, "endpoint", "offline", {"steps": steps}))
    left = (*origin.messages[:-2], assistant, origin.messages[-1])
    follow = replace(origin.messages[-3], message_id="follow-up", parts=(TextPartIR("?"),))
    right = replace(origin, logical_scope_id="pal:resident", messages=(follow,))
    _, bodies = exchange(build, shape, [
        entry("seal", right, segment=left, left_stamp=stamp(1)),
        entry("count", right),
        entry("reuse", right),
    ], reply={**response(shape), "totalTokens": 41})
    generation, count, reused = bodies
    assert generation == reused
    assert json.loads(generation)["input"][-5:-2] == steps
    contents = json.loads(count)["generateContentRequest"]["contents"]
    assert contents[-5:-2] == [
        {"role": "model", "parts": [{"thought": True, "thoughtSignature": "c2ln"}]},
        {"role": "model", "parts": [{"thought": True, "text": "plan", "thoughtSignature": "c2lnMg=="}]},
        {"role": "model", "parts": [{"functionCall": {"id": "prev", "name": "lookup", "args": {"x": 0}}}]},
    ]
    assert contents[-1] == {"role": "user", "parts": [{"text": "?"}]}
