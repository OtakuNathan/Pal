"""Default Chat marker generation retains its native inputs and receipts."""
import asyncio
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.contracts import collect_generation
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeHistoryProjection,
                        NativeProjectedMessages, PromptRegionIR, ReplayEnvelope, TextPartIR, ThinkingLevel, WireShape)
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeModelHost
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.runtime import EndpointResolver, LLMRuntime
from pal.llm.shapes.openai_completion import OpenAICompletionCodec
from pal.llm.transport import DirectEndpointTransport
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
from pal.shared.json_values import thaw_json
from tests.test_model_switch import Settings, endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def message(identity, role, region, text=None):
    return LLMMessageIR(role, (TextPartIR(text or identity * 40),), message_id=identity, prompt_region=region)


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
@pytest.mark.parametrize("gateway", [False, True])
@pytest.mark.parametrize("streaming", [False, True])
def test_default_chat_marker_route_with_retained_native_history(native_module, monkeypatch, mode, gateway, streaming):
    if not getattr(native_module, "MODEL_COMPLETION_PROVIDER_EVIDENCE_ENABLED", False):
        pytest.skip("complete native Chat marker image required")
    seen = []
    provider = "openrouter" if gateway else "openai"
    model = "openai/gpt-6.2-sol" if gateway else "gpt-6.2-sol"
    url = "https://openrouter.ai/api/v1" if gateway else "https://api.openai.com/v1"

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            first = len(seen) == 1
            identity = {"id": f"response-{len(seen)}", "model": model, "provider": "fixture", "service_tier": "default"}
            usage = {"prompt_tokens": 40010, "completion_tokens": 5, "cost": .001,
                     "prompt_tokens_details": {"cached_tokens": 0 if first else 40000, "cache_write_tokens": 40000 if first else 0}}
            diagnostics = {"reason": "fixture", "private": "drop"}
            if seen[-1].get("stream"):
                frames = [{**identity, "choices": [{"delta": {"role": "assistant", "content": "ok"}}]},
                          {"choices": [{"delta": {}, "finish_reason": "stop"}]},
                          {"choices": [], "usage": usage, "prompt_cache_diagnostics": diagnostics}]
                body = b"".join(f"data: {json.dumps(value)}\n\n".encode() for value in frames) + b"data: [DONE]\n\n"
                media = "text/event-stream"
            else:
                body = json.dumps({**identity, "choices": [{"message": {"role": "assistant", "content": "ok"}, "finish_reason": "stop"}],
                    "usage": usage, "prompt_cache_diagnostics": diagnostics}).encode()
                media = "application/json"
            self.send_response(200)
            self.send_header("Content-Type", media)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
    host = NativeModelHost(native_module)
    try:
        ep = endpoint("marker", model, provider=provider, transport="http", wire_shape="openai_completion", base_url=url,
            capabilities_blob={"prompt_cache": {"mode": mode}}, thinking_levels_blob=["high"], default_thinking_level="high",
            supports_response_continuation=False, supports_streaming=streaming)
        attempts = []
        invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
            native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True), native_model_auto=True, attempt_sink=attempts.append)
        binding = invoker._binding(ep)
        prepare = host.prepare_endpoint_plan
        monkeypatch.setattr(host, "prepare_endpoint_plan", lambda config: prepare(replace(config, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
        stable = (message("s", MessageRole.SYSTEM, PromptRegionIR.STABLE_SYSTEM),
                  message("d", MessageRole.DEVELOPER, PromptRegionIR.STABLE_SYSTEM))
        settled = tuple(message(f"h-{i}", MessageRole.USER if i % 2 == 0 else MessageRole.ASSISTANT,
                                PromptRegionIR.SETTLED_HISTORY) for i in range(80))
        settled = (*settled, LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("old"),), message_id="old", prompt_region=PromptRegionIR.SETTLED_HISTORY,
            replay=ReplayEnvelope(WireShape.OPENAI_COMPLETION, "marker", model, {"message": {"role": "assistant", "content": "old",
                "prompt_cache_breakpoint": {"mode": "explicit"}}})))
        active = LLMMessageIR(MessageRole.USER, (TextPartIR("first"), TextPartIR("last")), message_id="active",
            prompt_region=PromptRegionIR.ACTIVE_INPUT, metadata={"continuity_part_index": 0})
        dynamic = message("dynamic", MessageRole.DEVELOPER, PromptRegionIR.ACTIVE_DYNAMIC)
        growth = message("growth", MessageRole.USER, PromptRegionIR.ACTIVE_HISTORY)
        store = L1TurnStore((L1TurnIR("settled", settled, L1TurnState.SETTLED),), table_factory=native_turn_table_factory(native_module))
        selected = store.select_native_history("")
        assert selected is not None
        def forbidden(*args, **kwargs):
            pytest.fail("native Chat marker generation may not encode/materialize frozen L in Python")
        requests, expected, diagnostics = [], [], []
        oracle = PromptCacheCoordinator()
        for ix, tail in enumerate(((active,), (active, growth, dynamic))):
            plain = LLMRequestIR((*stable, *settled, *tail), (), GenerationPolicyIR(1024, thinking_level=ThinkingLevel.HIGH),
                logical_scope_id="pal:resident", request_instructions="root guidance", metadata={"turn_id": "turn", "llm_round_index": ix})
            raw = binding.codec.encode(plain, binding.context)
            _, encoded, diag = oracle.prepare_attempt(plain, binding.context, raw, f"oracle-{ix}")
            payload = {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}
            if streaming:
                payload.update(stream=True, stream_options={"include_usage": True})
            expected.append(payload); diagnostics.append(diag)
            view = NativeProjectedMessages(stable, selected.batches, tail, forbidden)
            requests.append(replace(plain, messages=view, native_history_projection=NativeHistoryProjection(len(stable), selected.batches, view)))
        monkeypatch.setattr(OpenAICompletionCodec, "encode", forbidden)
        assert invoker.native_direct_for(ep, requests[0])
        assert not invoker.native_direct_for(ep, requests[0], allow_marker_generation=False)
        for idx, req in enumerate(requests):
            response, _ = invoker.invoke(ep, req, stream=streaming, timeout_seconds=4)
            assert response.message.text == "ok" and response.usage.cache_write_input_tokens == (40000 if idx == 0 else 0)
            assert seen[-1] == expected[idx]
            facts = invoker.prompt_cache.snapshot()["recent_attempts"][-1]
            for key in ("components", "parameters_hash", "change_reason", "prefix_preserved", "first_different_item", "first_different_component", "dynamic_unchanged", "applied_marker_paths", "wire_audit_fingerprint"):
                assert facts.get(key) == diagnostics[idx].get(key), key
            assert facts["prompt_cache_diagnostics"] == {"reason": "fixture"}
            assert facts["transport_admitted"] and facts["native_projection_source"] == "native_table"
            if idx:
                assert facts["native_wire_shared_units_skipped"] >= 120
            assert not req.messages.materialized and not selected.records[0].materialized
        assert not invoker.keepalive_snapshot(ep)["eligible"]
        assert all(attempt.status == "success" for attempt in attempts)
        runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("marker"), endpoint_invoker=invoker)
        generation = replace(requests[-1], metadata={"turn_id": "runtime-turn", "llm_round_index": 0}, logical_scope_id="pal:runtime-chat")
        assert runtime._native_program_for(generation)
        outcome = asyncio.run(collect_generation(runtime.generate(generation)))
        assert outcome.text == "ok" and not selected.records[0].materialized
        assert invoker.prompt_cache.snapshot()["recent_attempts"][-1]["wire_description_available"]
    finally:
        host.close()
        server.shutdown(); server.server_close(); thread.join(2)
