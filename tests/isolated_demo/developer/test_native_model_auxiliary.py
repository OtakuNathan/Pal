"""Real native Count/Compact shape operations, including exact frozen L/R."""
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
from pal.llm.ir import PromptRegionIR, WireShape
from pal.llm.serde import request_to_payload
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext
from pal.shared.tool_protocol import ToolDefinitionIR
from tests.isolated_demo.developer.test_native_model_service import request


@pytest.mark.parametrize("shape,mode", [
    (shape, mode) for shape in (WireShape.OPENAI_RESPONSE, WireShape.ANTHROPIC_MESSAGES, WireShape.GEMINI_INTERACTIONS)
    for mode in ("full", "split")
])
@pytest.mark.parametrize("compact_case", ["success", "bad_output", "provider_error"])
def test_native_auxiliary_full_projection(shape, mode, compact_case):
    if shape != WireShape.OPENAI_RESPONSE and compact_case != "success":
        pytest.skip("compact is specific to Responses")
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model build not supplied")
    build = Path(root).resolve()
    driver = build / "native_model_auxiliary_driver"
    if not driver.is_file():
        pytest.skip("native auxiliary driver not built")
    seen = []
    output = [{"type": "message", "role": "user", "content": [{"type": "input_text", "text": "echo"}]},
              {"type": "compaction", "encrypted_content": "opaque-offline"}]
    usage = {"input_tokens": 10, "output_tokens": 2}

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            if self.path.endswith("/compact"):
                payload = {"output": output, "usage": usage}
                if compact_case == "bad_output":
                    payload = {"output": [{"type": "compaction", "encrypted_content": ""}]}
                elif compact_case == "provider_error":
                    payload = {"error": {"message": "offline refusal"}}
            else:
                field = "totalTokens" if shape == WireShape.GEMINI_INTERACTIONS else "input_tokens"
                payload = {field: 17 if len(seen) == 1 else 9}
            raw = json.dumps(payload).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    base = request()
    req = replace(base, messages=tuple(replace(m, prompt_region=PromptRegionIR.STABLE_SYSTEM)
                  if i < 2 else m for i, m in enumerate(base.messages)),
                  tools=(ToolDefinitionIR("read", "offline", {"type": "object"}),))
    try:
        proc = subprocess.run(
            [str(driver), str(build / f"pal_model_{shape.value}.so"), shape.value,
             f"http://127.0.0.1:{server.server_port}/v1", mode],
            input=json.dumps(request_to_payload(req), ensure_ascii=False), text=True,
            capture_output=True, timeout=15,
        )
        assert proc.returncode == 0, proc.stderr
        result = json.loads(proc.stdout)
        wire = codec_for_shape(shape).encode(req, ShapeContext(shape, "endpoint", "offline")).payload
        assert seen[0][1] == count_payload(shape, wire)
        assert result["count"] == 17
        if shape == WireShape.OPENAI_RESPONSE:
            compact_payload = {"model": "offline", "input": wire["input"]}
            assert [item[1] for item in seen[1:]] == [compact_payload, compact_payload]
            assert seen[1][0].endswith("/responses/input_tokens")
            assert seen[2][0].endswith("/responses/compact")
            assert result["compact_count"] == 9
            if compact_case == "success":
                assert result["output"] == output and result["usage"] == usage
            else:
                assert result["failure"] == (6 if compact_case == "bad_output" else 5)
            assert result["submitted"] == len(seen) == 3
        else:
            assert result["submitted"] == len(seen) == 1
        expected_chunked = (3 if shape == WireShape.OPENAI_RESPONSE else 1) if mode == "split" and shape != WireShape.GEMINI_INTERACTIONS else 0
        assert result["chunked"] == expected_chunked
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


from tests.test_native_live_bridge import native_module  # noqa: E402,F401


def test_portal_native_compact_proposal_is_opaque_value(native_module):
    from pal.llm.native_model_service import NativeEndpointConfig, NativeModelHost
    from pal.shared.json_values import thaw_json

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    seen = []
    output = [{"type": "compaction", "encrypted_content": "opaque-local"}]
    usage = {"input_tokens": 2, "output_tokens": 1}

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            payload = {"output": output, "usage": usage} if self.path.endswith("/compact") else {"input_tokens": 12}
            raw = json.dumps(payload).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        host.mount(NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                       "openai_response", "aux", options={"count_input": True, "compact": True}, direct=True))
        req = request()
        assert host.count("endpoint", req, timeout_ms=3000) == 12
        assert host.count("endpoint", req, timeout_ms=3000) == 12
        proposal = host.compact("endpoint", req, target=2000, timeout_ms=3000)
        assert thaw_json(proposal.output) == output and thaw_json(proposal.usage) == usage
        assert len(seen) == 2 and set(seen[-1][1]) == {"model", "input"}
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)
