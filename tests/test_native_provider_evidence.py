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


def _assert_failure_frames(module, root, source, failed):
    captures = list((root / "llm-decode-failures").glob("*.json"))
    if not failed:
        assert captures == []
    elif getattr(module, "MODEL_FAILURE_FRAME_CAPTURE_ENABLED", False):
        assert len(captures) == 1
        capture = json.loads(captures[0].read_text())
        from pal.llm.decode_diagnostics import DecodeFailureCapture
        portable = DecodeFailureCapture()
        for index, value in enumerate(source):
            portable.observe(_JSONFrame(index, value))
        assert capture["complete_capture"]
        assert capture["total_frames"] == portable.total_frames == len(source)
        assert capture["frames"] == [json.loads(frame) for frame in portable.frames]
        assert capture["dropped_frames"] == portable.dropped_frames == 0
        assert capture["truncated_frames"] == portable.truncated_frames == 0


def _forbid_success_frame_read(monkeypatch, failed):
    if not failed:
        from pal.llm.native_diagnostic_values import NativeDiagnosticFrames
        def forbidden(*_):
            pytest.fail("successful native terminal crossed the diagnostic frame boundary")
        monkeypatch.setattr(NativeDiagnosticFrames, "read", forbidden)


@pytest.mark.parametrize("case", ["json_failure", "json_bare_error", "json_anomaly", "sse_failure", "sse_truncated", "sse_aliases", "sse_partial", "sse_delta_outer"])
def test_native_complete_evidence_preserves_provider_attempt_settlement(native_module, monkeypatch, case, tmp_path):
    """Exercise the actual endpoint owner, including physical/semantic failure joins."""
    if not getattr(native_module, "MODEL_RESPONSE_COMPLETE_EVIDENCE_ENABLED", False):
        pytest.skip("complete native provider evidence image required")
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.shapes.openai_response import OpenAIResponseCodec
    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))

    removal = [{"id": "old", "type": "reasoning", "action": "removed", "reason": "prefix_mismatch"}]
    output = [{"type": "message", "id": "answer", "role": "assistant", "status": "completed",
               "content": [{"type": "output_text", "text": "ok"}]}]
    first = {"id": "provider-id", "model": "fixture-model", "provider": "fixture", "service_tier": "default",
             "status": "in_progress", "output": [], "reasoning": {"context": "current_turn"},
             "input_transformations": removal, "usage": {"input_tokens": "100", "prompt_tokens": 101,
                "cached_input_tokens": "invalid", "input_tokens_details": {"cached_tokens": 30, "cache_write_tokens": -2},
                "cost": .0001, "total_cost": .00011}}
    result = {"id": "provider-id", "model": "fixture-model", "provider": "fixture", "status": "completed", "output": output,
              "reasoning": {"context": "all_turns"}, "input_transformations": [], "usage": {
                  "input_tokens": 120, "total_input_tokens": 121, "output_tokens": 4, "completion_tokens": 5,
                  "cached_input_tokens": 80, "cache_read_input_tokens": 81, "total_cached_tokens": 82,
                  "prompt_tokens_details": {"cached_tokens": 83, "cache_write_tokens": 4},
                  "input_tokens_details": {"cached_tokens": 84, "cache_write_tokens": 5},
                  "cache_creation_input_tokens": 3, "cache_write_input_tokens": 2,
                  "reasoning_tokens": 1, "thinking_tokens": 2, "output_tokens_details": {"reasoning_tokens": 3},
                  "cost": .0002, "total_cost": .0003}}
    fail = case in {"json_failure", "json_bare_error", "sse_failure", "sse_truncated", "sse_delta_outer"}
    _forbid_success_frame_read(monkeypatch, fail)
    stream = case.startswith("sse_")
    if case == "json_failure":
        result.update(status="failed", output=[], error={"code": "offline_refusal"}, input_transformations=removal)
        source = [result]
    elif case == "json_bare_error":
        result.update(status="failed", error={"code": "offline_refusal"})
        result.pop("output")
        source = [result]
    elif case == "json_anomaly":
        result["usage"] = {"input_tokens": "1_0", "cached_input_tokens": 30, "cache_write_input_tokens": -2,
                           "input_tokens_details": {"cached_tokens": "bad"}, "output_tokens": "5_0", "cost": "+-1"}
        source = [result]
    else:
        source = [{"type": "response.created", "sequence_number": 1, "response": first},
                  {"type": "response.in_progress", "sequence_number": 2, "response": {"id": "provider-id", "status": "in_progress"},
                   "input_transformations": [], "prompt_cache_diagnostics": {"comparison_response_id": "earlier"},
                   "usage": {"cached_input_tokens": 40, "cache_read_input_tokens": 41, "output_tokens": 0}}]
        if case == "sse_failure":
            result.update(status="failed", output=[], error={"code": "offline_refusal"})
            source.append({"type": "response.failed", "sequence_number": 3, "response": result,
                           "output": [], "id": "outer-id", "model": "outer-model", "provider": "outer-provider",
                           "input_transformations": removal, "usage": {"output_tokens": 6, "reasoning_tokens": 2},
                           "prompt_cache_diagnostics": {"reason": "outer-failure"}})
        elif case == "sse_delta_outer":
            source.extend([{"type": "response.output_item.added", "sequence_number": 3, "output_index": 0,
                            "item": {"type": "message", "id": "answer", "role": "assistant", "status": "in_progress", "content": []}},
                           {"type": "response.content_part.added", "sequence_number": 4, "output_index": 0, "item_id": "answer",
                            "content_index": 0, "part": {"type": "output_text", "text": ""}},
                           {"type": "response.output_text.delta", "sequence_number": 5, "output_index": 0, "item_id": "answer",
                            "content_index": 0, "delta": "partial", "input_transformations": removal,
                            "usage": {"output_tokens": 2, "completion_tokens": 3}, "reasoning": {"context": "all_turns"}}])
        elif case != "sse_truncated":
            if case == "sse_partial":
                result.pop("usage")
            outer = {"type": "response.completed", "sequence_number": 3, "response": result}
            if case == "sse_aliases":
                outer.update({"output": [], "id": "outer-id", "model": "outer-model", "provider": "outer-provider",
                              "reasoning": {"context": "current_turn"}, "input_transformations": removal,
                              "usage": {"total_output_tokens": 6, "total_cost": .0004},
                              "prompt_cache_diagnostics": {"type": "outer"}})
            source.append(outer)
    expected = WireResponseEvidence(WireShape.OPENAI_RESPONSE)
    for ix, payload in enumerate(source):
        expected.observe(_JSONFrame(ix, payload))
    sent = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            sent.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            body = (b"".join(f"event: {value['type']}\ndata: {json.dumps(value)}\n\n".encode() for value in source)
                    if stream else json.dumps(source[0]).encode())
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if stream else "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        ep = endpoint("fixture", "gpt-6-astra", provider="openai", transport="http", wire_shape="openai_response",
                      base_url=f"http://127.0.0.1:{server.server_port}/v1", capabilities_blob={"prompt_cache": {"enabled": False}},
                      supports_response_continuation=False)
        attempts = []
        invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
            native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True), native_model_auto=True,
            attempt_sink=attempts.append)
        req = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hi"),), message_id="u", prompt_region=PromptRegionIR.ACTIVE_INPUT),),
                           (), GenerationPolicyIR(16), logical_scope_id="pal:resident")
        assert invoker.native_direct_for(ep, req)
        def forbidden(*args, **kwargs):
            pytest.fail("native endpoint cannot encode a compatibility payload")
        monkeypatch.setattr(OpenAIResponseCodec, "encode", forbidden)
        if fail:
            with pytest.raises(LLMTransportError):
                invoker.invoke(ep, req, stream=stream, timeout_seconds=4)
        else:
            response, _ = invoker.invoke(ep, req, stream=stream, timeout_seconds=4)
            assert response.message.text == "ok"
            assert response.usage == expected.usage
        _assert_failure_frames(native_module, tmp_path, source, fail)
        assert len(attempts) == len(sent) == 1
        attempt = attempts[0]
        assert attempt.status == ("failed" if fail else "success")
        assert attempt.usage == expected.usage
        assert (attempt.provider_generation_id, attempt.returned_model, attempt.actual_provider, attempt.service_tier) == (
                expected.provider_generation_id, expected.returned_model, expected.actual_provider, expected.service_tier)
        observed = invoker.prompt_cache.snapshot()["recent_attempts"][-1]
        assert observed["input_transformations"] == expected.input_transformations
        assert observed["reasoning_context"] == expected.reasoning_context
        assert observed["prompt_cache_diagnostics"] == expected.prompt_cache_diagnostics
        assert observed["output_reasoning_ids"] == list(expected.output_reasoning_ids)
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("mode", ["json", "sse", "poll", "presentation"])
@pytest.mark.parametrize("usage_case", ["complete", "partial", "anomaly"])
def test_chat_provider_receipts_preserve_portable_usage_and_diagnostics(native_module, mode, usage_case):
    if not getattr(native_module, "MODEL_COMPLETION_PROVIDER_EVIDENCE_ENABLED", False):
        pytest.skip("native Chat provider evidence image required")
    identity = {"id": "chat-fixture", "model": "offline", "provider": "fixture", "service_tier": "default"}
    initial_usage = {"prompt_tokens": 100, "prompt_tokens_details": {"cached_tokens": 40}, "cost": .001}
    final_usage = {"completion_tokens": 4, "prompt_tokens_details": {"cache_write_tokens": 30},
                   "completion_tokens_details": {"reasoning_tokens": 1}, "cost": .002}
    if usage_case == "anomaly":
        initial_usage["prompt_tokens_details"]["cached_tokens"] = -2
        final_usage["completion_tokens_details"]["reasoning_tokens"] = "bad"
    final = {**identity, "choices": [{"message": {"role": "assistant", "content": "PING"}, "finish_reason": "stop"}],
             "usage": {**initial_usage, **final_usage, "prompt_tokens_details": {**initial_usage["prompt_tokens_details"], **final_usage["prompt_tokens_details"]}},
             "prompt_cache_diagnostics": {"type": "prefix", "reason": "fixture", "private": "discard"}}
    if usage_case == "partial":
        final["usage"] = initial_usage
    framed = [{**identity, "sequence_number": 1, "choices": [{"delta": {"role": "assistant", "content": "PI"}}],
               "usage": initial_usage, "prompt_cache_diagnostics": {"comparison_response_id": "old"}},
              {"sequence_number": 2, "choices": [{"delta": {"content": "NG"}, "finish_reason": "stop"}],
               "prompt_cache_diagnostics": final["prompt_cache_diagnostics"]}]
    if usage_case != "partial":
        framed.append({"sequence_number": 3, "choices": [], "usage": final_usage})
        framed.append({"sequence_number": 2, "choices": [], "usage": {"prompt_tokens": 999}, "prompt_cache_diagnostics": {"reason": "stale"}})
    oracle = WireResponseEvidence(WireShape.OPENAI_COMPLETION)
    for index, value in enumerate([final] if mode == "json" else framed):
        oracle.observe(_JSONFrame(index, value))
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            if mode == "json":
                body = json.dumps(final).encode()
                content_type = "application/json"
            else:
                body = b"".join(f"data: {json.dumps(value)}\n\n".encode() for value in framed) + b"data: [DONE]\n\n"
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
        spec = endpoint("fixture", "offline", provider="openai", transport="http", wire_shape="openai_completion",
                        base_url=f"http://127.0.0.1:{server.server_port}/v1", capabilities_blob={"prompt_cache": {"enabled": False}},
                        supports_response_continuation=False)
        binding = DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(spec)
        request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hi"),), message_id="u", prompt_region=PromptRegionIR.ACTIVE_INPUT),),
                               (), GenerationPolicyIR(16), logical_scope_id="chat-evidence")
        actual = WireResponseEvidence(WireShape.OPENAI_COMPLETION)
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
        assert response.usage == oracle.usage
        assert actual.prompt_cache_diagnostics == oracle.prompt_cache_diagnostics
        assert (actual.provider_generation_id, actual.returned_model, actual.actual_provider, actual.service_tier) == (
            oracle.provider_generation_id, oracle.returned_model, oracle.actual_provider, oracle.service_tier)
        assert receipts and len(seen) == 1
        if mode != "json":
            assert actual.usage == oracle.usage
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


def _anthropic_evidence_source(case):
    identity = {"id": " message-id ", "model": " claude-offline ", "provider": " gateway ", "service_tier": " priority "}
    start = {"type": "message_start", "sequence_number": 1,
             "message": {**identity, "role": "assistant", "content": [],
                         "usage": {"input_tokens": "100", "prompt_tokens": 101, "cache_read_input_tokens": 12,
                                   "cache_creation_input_tokens": -2, "input_tokens_details": {"cache_write_tokens": "bad"},
                                   "cost": .0001},
                         "prompt_cache_diagnostics": {"comparison_response_id": "old", "private": "discard"}},
             "usage": {"cached_input_tokens": 30, "cache_read_input_tokens": 31}}
    final = {"type": "message", **identity, "role": "assistant", "stop_reason": "end_turn",
             "content": [{"type": "text", "text": "ok"}],
             "usage": {"input_tokens": 120, "total_input_tokens": 121, "output_tokens": 4, "completion_tokens": 5,
                       "cached_input_tokens": 80, "cache_read_input_tokens": 81, "total_cached_tokens": 82,
                       "input_tokens_details": {"cached_tokens": 84, "cache_write_tokens": 5},
                       "cache_creation_input_tokens": 3, "cache_write_input_tokens": 2,
                       "reasoning_tokens": 1, "thinking_tokens": 2, "output_tokens_details": {"reasoning_tokens": 3},
                       "cost": .0002, "total_cost": .0003},
             "prompt_cache_diagnostics": {"type": "prefix", "reason": "fixture", "private": "discard"}}
    if case.startswith("json"):
        if case == "json_tier":
            final["service_tier"] = "auto"
            final["usage"]["service_tier"] = "priority"
        elif case == "json_nested":
            final["response"] = {"id": "nested-id", "usage": {"output_tokens": 15}, "prompt_cache_diagnostics": {"reason": "nested"}}
        elif case == "json_empty":
            final["usage"] = {}
        elif case == "json_absent":
            final.pop("usage")
        elif case == "json_partial":
            final["usage"] = {"cache_creation_input_tokens": 5, "cache_read_input_tokens": 0}
        elif case == "json_anomaly":
            final["usage"] = {"input_tokens": "1_0", "cache_read_input_tokens": 30, "cache_creation_input_tokens": -2,
                              "output_tokens": "5_0", "reasoning_tokens": "bad", "cost": "+-1"}
        elif case == "json_error":
            final.update(type="error", error={"type": "overloaded_error", "message": "fixture"})
            final.pop("content")
        elif case == "json_protocol":
            final["content"] = [{"type": "unsupported", "private": "not semantic content"}]
        return [final]
    frames = [start, {"type": "content_block_start", "index": 0, "sequence_number": 2,
                      "content_block": {"type": "text", "text": ""}},
              {"type": "content_block_delta", "index": 0, "sequence_number": 3,
               "delta": {"type": "text_delta", "text": "ok"}, "usage": {"output_tokens": 1}},
              {"type": "ping", "sequence_number": 2, "usage": {"input_tokens": 9999},
               "prompt_cache_diagnostics": {"reason": "stale"}},
              {"type": "content_block_stop", "index": 0, "sequence_number": 4}]
    if case == "sse_error":
        frames.append({"type": "error", "sequence_number": 5, "error": {"type": "overloaded_error", "message": "fixture"},
                       "usage": {"cache_creation_input_tokens": 6, "output_tokens": 2},
                       "prompt_cache_diagnostics": {"reason": "failure"}})
    elif case == "sse_protocol":
        frames.append({"type": "content_block_delta", "index": 0, "sequence_number": 5,
                       "delta": {"type": "unsupported", "text": "bad"}, "usage": {"output_tokens": 2},
                       "prompt_cache_diagnostics": {"reason": "bad event"}})
    elif case != "sse_truncated":
        frames.extend([{"type": "message_delta", "sequence_number": 5, "delta": {"stop_reason": "end_turn"},
                        "usage": final["usage"] if case == "sse_aliases" else {"output_tokens": 3},
                        "prompt_cache_diagnostics": final["prompt_cache_diagnostics"]},
                       {"type": "ping", "sequence_number": 6, "usage": {"output_tokens": 9999}},
                       {"type": "message_stop", "sequence_number": 7,
                        **({"usage": {"output_tokens": 2, "total_cost": .0004}} if case == "sse_stop" else {})}])
        if case == "sse_outer":
            frames[-3].update(content=None, id=" outer-id ", model="outer-model", provider="outer-provider",
                service_tier="outer-tier", response={"id": "nested-id", "usage": {"input_tokens": 45}})
    if case == "sse_tier":
        start["message"]["service_tier"] = "auto"
        start["message"]["usage"]["service_tier"] = "priority"
        frames[-3].update(content=None, service_tier="auto")
    return frames


@pytest.mark.parametrize("case", [
    "json_aliases", "json_nested", "json_empty", "json_absent", "json_partial", "json_anomaly", "json_error", "json_protocol", "json_tier",
    "sse_aliases", "sse_partial", "sse_stop", "sse_outer", "sse_error", "sse_protocol", "sse_truncated", "sse_tier",
])
def test_anthropic_provider_receipts_preserve_portable_attempt_settlement(native_module, monkeypatch, case, tmp_path):
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.shapes.anthropic_messages import AnthropicMessagesCodec
    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))

    if not getattr(native_module, "MODEL_ANTHROPIC_PROVIDER_EVIDENCE_ENABLED", False):
        pytest.skip("native Anthropic provider evidence required")
    source = _anthropic_evidence_source(case)
    stream = case.startswith("sse")
    fail = case.endswith(("error", "protocol", "truncated"))
    _forbid_success_frame_read(monkeypatch, fail)
    oracle = WireResponseEvidence(WireShape.ANTHROPIC_MESSAGES)
    for index, frame in enumerate(source):
        oracle.observe(_JSONFrame(index, frame))
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            body = (b"".join(f"event: {value['type']}\ndata: {json.dumps(value)}\n\n".encode() for value in source)
                    if stream else json.dumps(source[0]).encode())
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if stream else "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        ep = endpoint("fixture", "claude-offline", provider="anthropic", transport="http", wire_shape="anthropic_messages",
                      base_url=f"http://127.0.0.1:{server.server_port}/v1", capabilities_blob={"prompt_cache": {"enabled": False}},
                      supports_response_continuation=False)
        attempts = []
        invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
            native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True), native_model_auto=True,
            attempt_sink=attempts.append)
        req = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hi"),), message_id="u", prompt_region=PromptRegionIR.ACTIVE_INPUT),),
                           (), GenerationPolicyIR(16), logical_scope_id="pal:resident")
        assert invoker.native_direct_for(ep, req)
        monkeypatch.setattr(AnthropicMessagesCodec, "encode", lambda *_: pytest.fail("native endpoint re-encoded the prompt"))
        if fail:
            with pytest.raises(LLMTransportError):
                invoker.invoke(ep, req, stream=stream, timeout_seconds=4)
        else:
            response, _ = invoker.invoke(ep, req, stream=stream, timeout_seconds=4)
            assert response.message.text == "ok"
            assert response.usage == oracle.usage
            assert (response.provider_generation_id, response.returned_model, response.actual_provider, response.service_tier) == (
                oracle.provider_generation_id, oracle.returned_model, oracle.actual_provider, oracle.service_tier)
        _assert_failure_frames(native_module, tmp_path, source, fail)
        assert len(attempts) == len(seen) == 1
        attempt = attempts[0]
        assert attempt.status == ("failed" if fail else "success")
        assert attempt.usage == oracle.usage
        assert (attempt.provider_generation_id, attempt.returned_model, attempt.actual_provider, attempt.service_tier) == (
            oracle.provider_generation_id, oracle.returned_model, oracle.actual_provider, oracle.service_tier)
        observed = invoker.prompt_cache.snapshot()["recent_attempts"][-1]
        assert observed["prompt_cache_diagnostics"] == oracle.prompt_cache_diagnostics
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("mode", ["poll", "presentation"])
@pytest.mark.parametrize("case", ["sse_stop", "sse_error", "sse_truncated"])
def test_anthropic_provider_receipts_on_native_poll(native_module, mode, case):
    if not getattr(native_module, "MODEL_ANTHROPIC_PROVIDER_EVIDENCE_ENABLED", False):
        pytest.skip("native Anthropic provider evidence required")
    source = _anthropic_evidence_source(case)
    oracle = WireResponseEvidence(WireShape.ANTHROPIC_MESSAGES)
    for index, frame in enumerate(source):
        oracle.observe(_JSONFrame(index, frame))

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            body = b"".join(f"event: {value['type']}\ndata: {json.dumps(value)}\n\n".encode() for value in source)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        ep = endpoint("fixture", "claude-offline", provider="anthropic", transport="http", wire_shape="anthropic_messages",
                      base_url=f"http://127.0.0.1:{server.server_port}/v1", capabilities_blob={"prompt_cache": {"enabled": False}},
                      supports_response_continuation=False)
        binding = DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(ep)
        req = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hi"),), message_id="u", prompt_region=PromptRegionIR.ACTIVE_INPUT),),
                           (), GenerationPolicyIR(16), logical_scope_id="poll-evidence")
        actual = WireResponseEvidence(WireShape.ANTHROPIC_MESSAGES)
        failures = []
        updates = iterate_native_model(host, binding, req, None, stream=True, timeout_seconds=4,
            response_id="response", chain=False, control=None, on_head=lambda *_: None, on_prepared=lambda _: None,
            admission=lambda _: nullcontext(), poll=True, presentation=mode == "presentation",
            projection_bridge=NativeProjectionBridge(host, direct=True), on_evidence=actual.observe_native,
            on_failure_frames=failures.append)

        async def consume():
            last = None
            for value in updates:
                if isinstance(value, NativePull):
                    await value.execute()
                elif isinstance(value, LLMResponseUpdate):
                    last = value.response
            return last

        if case == "sse_stop":
            response = asyncio.run(consume())
            assert response is not None and response.message.text == "ok"
            # Successful terminal usage is owned by the semantic response,
            # not a duplicated provider evidence payload.
            actual.usage = response.usage
        else:
            with pytest.raises(LLMTransportError):
                asyncio.run(consume())
        if getattr(native_module, "MODEL_FAILURE_FRAME_CAPTURE_ENABLED", False):
            if case == "sse_stop":
                assert not failures
            else:
                assert len(failures) == 1 and failures[0] is not None
                capture = failures[0]
                assert (capture.total, capture.dropped, capture.truncated) == (len(source), 0, 0)
                assert [json.loads(frame.data) for frame in capture.frames] == source
        assert actual.usage == oracle.usage
        assert (actual.provider_generation_id, actual.returned_model, actual.actual_provider, actual.service_tier) == (
            oracle.provider_generation_id, oracle.returned_model, oracle.actual_provider, oracle.service_tier)
        assert actual.prompt_cache_diagnostics == oracle.prompt_cache_diagnostics
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_native_provider_evidence_refuses_cross_shape_accounting():
    from pal.llm.usage_normalization import usage_from_mapping
    exclusive = usage_from_mapping({"input_tokens": 5}, input_accounting="exclusive_cache")
    inclusive = usage_from_mapping({"input_tokens": 5}, input_accounting="inclusive_cache")
    with pytest.raises(LLMTransportError, match="accounting convention"):
        WireResponseEvidence(WireShape.OPENAI_COMPLETION).observe_native(NativeProviderEvidence(usage=exclusive))
    with pytest.raises(LLMTransportError, match="accounting convention"):
        WireResponseEvidence(WireShape.ANTHROPIC_MESSAGES).observe_native(NativeProviderEvidence(usage=inclusive))
    with pytest.raises(LLMTransportError, match="incorrect wire shape"):
        WireResponseEvidence(WireShape.ANTHROPIC_MESSAGES).observe_native(NativeProviderEvidence(reasoning_context="response-only"))
