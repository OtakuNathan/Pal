"""Gemini's native provider settlement must match the field-aware wire observer."""
import asyncio
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, LLMResponseUpdate, MessageRole, PromptRegionIR, TextPartIR, WireShape
from pal.llm.native_model_invocation import NativeProjectionBridge, NativePull
from pal.llm.native_model_service import NativeModelHost
from pal.llm.response_evidence import WireResponseEvidence
from pal.llm.shapes.base import _JSONFrame
from pal.llm.shapes.gemini import GeminiInteractionsCodec
from pal.llm.transport import DirectEndpointTransport, LLMTransportError
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("case", ["json_normal", "json_aliases", "json_failure", "json_bare_error", "json_empty_length",
                                  "sse_aliases", "sse_partial", "sse_failure", "sse_truncated", "sse_sequence", "sse_uint_sequence", "sse_error", "sse_malformed"])
@pytest.mark.parametrize("poll", ["sync", "poll", "presentation"])
def test_native_gemini_attempt_facts(native_module, monkeypatch, case, poll):
    host = NativeModelHost(native_module)
    if not host.supports_gemini_provider_evidence:
        host.close()
        pytest.skip("native Gemini provider evidence image required")
    seen, attempts = [], []
    stream = case.startswith("sse")
    failed = case in {"json_failure", "json_bare_error", "sse_failure", "sse_truncated", "sse_error", "sse_malformed"}
    step = {"type": "model_output", "id": "answer", "content": [{"type": "text", "text": "ok"}]}
    initial = {"id": "interaction-id", "model": "gemini-fixture", "provider": "fixture", "service_tier": "default",
               "status": "in_progress", "usage": {"total_input_tokens": 100, "total_cached_tokens": 50},
               "prompt_cache_diagnostics": {"comparison_response_id": "earlier", "private": "never publish"}}
    result = {"id": "interaction-id", "model": "gemini-fixture", "provider": "fixture", "service_tier": "default",
              "status": "completed", "steps": [step],
              "usage": {"total_input_tokens": 90, "total_cached_tokens": 40, "total_output_tokens": 3, "total_thought_tokens": 1},
              "prompt_cache_diagnostics": {"type": "prefix", "reason": "fixture", "private": "never publish"}}
    if case in {"json_aliases", "sse_aliases"}:
        result["usage"].update({"input_tokens": "91", "cached_input_tokens": "invalid",
            "input_tokens_details": {"cached_tokens": 41, "cache_write_tokens": -2},
            "output_tokens": 4, "total_cost": .0004, "cost": .0003})
    if not stream:
        if failed:
            result.update(status="failed", errors=[{"code": "fixture", "message": "failed"}])
        if case == "json_bare_error":
            result.pop("steps")
        if case == "json_empty_length":
            result.update(status="incomplete", steps=[], id="  interaction-id  ", provider=" fixture ")
        frames = [result]
    else:
        frames = [{"event_type": "interaction.created", "sequence_number": 1, "interaction": initial},
                  {"event_type": "step.start", "sequence_number": 2, "index": 0,
                   "step": {"type": "model_output", "id": "answer"}},
                  {"event_type": "step.delta", "sequence_number": 3, "index": 0, "delta": {"type": "text", "text": "ok"},
                   "usage": {"total_output_tokens": 2}, "prompt_cache_diagnostics": {"reason": "delta"}}]
        if case == "sse_uint_sequence":
            frames[0]["sequence_number"] = 2**64 - 2
            frames[1]["sequence_number"] = 2**64 - 1
        if case == "sse_sequence":
            frames.append({"event_type": "interaction.status_update", "sequence_number": 3,
                           "interaction": {"id": "interaction-id", "status": "in_progress",
                                           "usage": {"total_input_tokens": 999, "total_cost": 123.4}, "prompt_cache_diagnostics": {"reason": "stale"}}})
        if case in {"sse_error", "sse_malformed"}:
            frames.append({"event_type": "error" if case == "sse_error" else "unsupported.provider.event",
                           "sequence_number": 4, "interaction": {"id": "interaction-id", "status": "failed",
                               "usage": {"total_cost": .0002}, "prompt_cache_diagnostics": {"reason": "failure"}},
                           "usage": {"total_output_tokens": 6}, "error": {"message": "fixture"}})
        elif case != "sse_truncated":
            frames.append({"event_type": "step.stop", "sequence_number": 4, "index": 0})
            if case == "sse_partial":
                result.pop("usage")
            if case == "sse_failure":
                result.update(status="failed", errors=[{"code": "fixture", "message": "failed"}])
            response = {"event_type": "interaction.completed", "sequence_number": 5, "interaction": result}
            if case == "sse_aliases":
                response.update({"steps": [], "id": "outer-id", "model": "outer-model", "provider": "outer-provider",
                                 "usage": {"total_output_tokens": 5, "total_cost": .0005},
                                 "prompt_cache_diagnostics": {"type": "outer", "private": "never publish"}})
            frames.append(response)
    oracle = WireResponseEvidence(WireShape.GEMINI_INTERACTIONS)
    for ix, frame in enumerate(frames):
        oracle.observe(_JSONFrame(ix, frame))

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            body = (b"".join(f"event: {value['event_type']}\ndata: {json.dumps(value)}\n\n".encode() for value in frames)
                    if stream else json.dumps(frames[0]).encode())
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if stream else "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        spec = endpoint("fixture", "gemini-fixture", provider="google", transport="http", wire_shape="gemini_interactions",
                        base_url=f"http://127.0.0.1:{server.server_port}/v1beta",
                        capabilities_blob={"prompt_cache": {"enabled": False}, "continuation_mode": "full"},
                        supports_response_continuation=False)
        invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
            native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True), native_model_auto=True,
            attempt_sink=attempts.append)
        req = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hi"),), message_id="user",
                           prompt_region=PromptRegionIR.ACTIVE_INPUT),), (), GenerationPolicyIR(32), logical_scope_id="pal:resident")
        assert invoker.native_direct_for(spec, req)
        def forbidden(*args, **kwargs):
            pytest.fail("native Gemini route cannot re-encode in Python")
        monkeypatch.setattr(GeminiInteractionsCodec, "encode", forbidden)

        async def consume():
            iterator = invoker._iterate(spec, req, stream=stream, timeout_seconds=4, poll_native=poll != "sync",
                                       presentation=poll == "presentation")
            try:
                last = None
                for value in iterator:
                    if isinstance(value, NativePull):
                        await value.execute()
                    elif isinstance(value, LLMResponseUpdate):
                        last = value.response
                return last
            finally:
                iterator.close()

        if failed:
            with pytest.raises(LLMTransportError):
                asyncio.run(consume())
        else:
            response = asyncio.run(consume())
            assert response is not None and response.message.text == ("" if case == "json_empty_length" else "ok")
            assert response.usage == oracle.usage
            assert (response.provider_generation_id, response.returned_model, response.actual_provider, response.service_tier) == (
                oracle.provider_generation_id, oracle.returned_model, oracle.actual_provider, oracle.service_tier)
        assert len(attempts) == len(seen) == 1
        attempt = attempts[0]
        assert attempt.status == ("failed" if failed else "success")
        assert attempt.usage == oracle.usage
        assert (attempt.provider_generation_id, attempt.returned_model, attempt.actual_provider, attempt.service_tier) == (
            oracle.provider_generation_id, oracle.returned_model, oracle.actual_provider, oracle.service_tier)
        assert invoker.prompt_cache.snapshot()["recent_attempts"][-1]["prompt_cache_diagnostics"] == oracle.prompt_cache_diagnostics
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
