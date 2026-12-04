"""Actual native Responses evidence must agree with the portable wire observer."""
from __future__ import annotations

import asyncio
from contextlib import nullcontext
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, LLMResponseUpdate, MessageRole, PromptRegionIR, TextPartIR, WireShape
from pal.llm.native_model_invocation import NativeProjectionBridge, NativePull, iterate_native_model
from pal.llm.native_model_service import NativeModelHost
from pal.llm.response_evidence import NativeProviderEvidence, WireResponseEvidence
from pal.llm.shapes.base import _JSONFrame
from pal.llm.transport import DirectEndpointTransport
from pal.llm.transport_contracts import LLMTransportError
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("mode", ["json", "sse", "poll", "presentation"])
@pytest.mark.parametrize("terminal_transforms", ["missing", "empty", "removed"])
def test_native_provider_evidence_matches_portable(native_module, mode, terminal_transforms):
    if not getattr(native_module, "MODEL_RESPONSE_PROVIDER_EVIDENCE_ENABLED", False):
        pytest.skip("native provider evidence image required")
    early = [{"id": "old_reason", "action": "removed", "reason": "prefix_mismatch", "type": "reasoning", "private": "not a fact"},
             {"id": 42, "action": "retained"}, "invalid row"]
    final = {"id": "offline", "model": "gpt-6-astra", "provider": "fixture", "status": "completed", "service_tier": "default",
             "reasoning": {"context": " all_turns "}, "prompt_cache_diagnostics": {"type": "prefix", "reason": "fixture", "private": "not a fact"},
             "output": [{"type": "reasoning", "id": "reason", "status": "completed", "summary": [{"type": "summary_text", "text": "thinking"}], "encrypted_content": "opaque"},
                        {"type": "message", "id": "answer", "role": "assistant", "status": "completed", "content": [{"type": "output_text", "text": "PING"}]}],
             "usage": {"input_tokens": 1000, "output_tokens": 4, "input_tokens_details": {"cached_tokens": 999, "cache_write_tokens": 0},
                       "output_tokens_details": {"reasoning_tokens": 1}, "cost": .000125}}
    if terminal_transforms != "missing":
        final["input_transformations"] = early if terminal_transforms == "removed" else []
    initial = {"id": final["id"], "model": final["model"], "status": "in_progress", "output": [],
               "input_transformations": early, "reasoning": {"context": "current_turn"},
               "prompt_cache_diagnostics": {"comparison_response_id": "old"}}
    framed = [{"type": "response.created", "sequence_number": 1, "response": initial},
              {"type": "response.in_progress", "sequence_number": 2, "response": {"id": final["id"], "status": "in_progress", "input_transformations": []}},
              {"type": "response.completed", "sequence_number": 3, "response": final}]
    source = [final] if mode == "json" else framed
    oracle = WireResponseEvidence(WireShape.OPENAI_RESPONSE)
    for index, value in enumerate(source):
        oracle.observe(_JSONFrame(index, value))
    sent = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            sent.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            if mode == "json":
                body = json.dumps(final).encode()
                content_type = "application/json"
            else:
                body = b"".join(f"event: {value['type']}\ndata: {json.dumps(value)}\n\n".encode() for value in framed)
                content_type = "text/event-stream"
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        spec = endpoint("fixture", "gpt-6-astra", provider="openai", transport="http", wire_shape="openai_response",
                        base_url=f"http://127.0.0.1:{server.server_port}/v1", capabilities_blob={"prompt_cache": {"enabled": False}},
                        supports_response_continuation=False)
        binding = DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(spec)
        request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hi"),), message_id="u", prompt_region=PromptRegionIR.ACTIVE_INPUT),),
                               (), GenerationPolicyIR(16), logical_scope_id="pal:resident")
        actual = WireResponseEvidence(WireShape.OPENAI_RESPONSE)
        receipts = []
        def evidence(facts):
            receipts.append(facts)
            actual.observe_native(facts)
        updates = iterate_native_model(host, binding, request, None, stream=mode != "json", timeout_seconds=4,
            response_id="response", chain=False, control=None, on_head=lambda *args: None, on_prepared=lambda _: None,
            admission=lambda _: nullcontext(), poll=mode in {"poll", "presentation"}, presentation=mode == "presentation",
            projection_bridge=NativeProjectionBridge(host, direct=True), on_evidence=evidence)
        async def consume():
            response = None
            for value in updates:
                if isinstance(value, NativePull):
                    await value.execute()
                elif isinstance(value, LLMResponseUpdate):
                    response = value.response
            return response
        response = asyncio.run(consume())
        assert response is not None and response.message.text == "PING"
        assert response.reasoning_context == oracle.reasoning_context == actual.reasoning_context
        assert response.usage == oracle.usage
        assert actual.input_transformations == oracle.input_transformations
        assert actual.output_reasoning_ids == oracle.output_reasoning_ids == ("reason",)
        assert actual.prompt_cache_diagnostics == oracle.prompt_cache_diagnostics
        assert receipts and len(sent) == 1
        if mode != "json":
            assert receipts[0].input_transformations is not None
            assert receipts[0].input_transformations[0].action == "removed"
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("bad", [None, {"unknown": True}, {"reasoning_context": ""}, {"input_transformations": [{"action": 1}]},
                                 {"output_reasoning_ids": [1]}, {"prompt_cache_diagnostics": {"unsafe_extra": "x"}}])
def test_native_provider_facts_refuse_invalid_boundary(bad):
    with pytest.raises(LLMTransportError, match="invalid native provider evidence"):
        NativeProviderEvidence.read(bad)
