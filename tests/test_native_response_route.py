"""Default explicit/hybrid Responses endpoint: native ownership end to end."""
import asyncio
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.contracts import collect_generation
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeHistoryProjection,
                        NativeProjectedMessages, PromptRegionIR, TextPartIR, ThinkingLevel, WireShape)
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeModelHost
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.runtime import EndpointResolver, LLMRuntime
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.openai_response import OpenAIResponseCodec
from pal.llm.transport import DirectEndpointTransport, LLMStreamControl
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
from pal.shared.json_values import thaw_json
from tests.test_model_switch import Settings, endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def message(identity, role, region, text=None):
    return LLMMessageIR(role, (TextPartIR(text or identity * 40),), message_id=identity, prompt_region=region)


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
@pytest.mark.parametrize("gateway", [False, True])
def test_default_marker_route_with_retained_native_history(native_module, monkeypatch, mode, gateway):
    if not getattr(native_module, "MODEL_WIRE_DIAGNOSTICS_ENABLED", False):
        pytest.skip("native wire description image required")
    seen = []
    provider = "openrouter" if gateway else "openai"
    model = "openai/gpt-6.2-sol" if gateway else "gpt-6.2-sol"
    url = "https://openrouter.ai/api/v1" if gateway else "https://api.openai.com/v1"

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            first = len(seen) == 1
            value = {"id": f"response-{len(seen)}", "model": model, "provider": "fixture", "status": "completed",
                     "output": [{"type": "message", "id": "answer", "role": "assistant", "status": "completed",
                                 "content": [{"type": "output_text", "text": "ok"}]}],
                     "input_transformations": [], "usage": {"input_tokens": 40010, "output_tokens": 5,
                     "input_tokens_details": {"cached_tokens": 0 if first else 40000, "cache_write_tokens": 40000 if first else 0}}}
            body = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        ep = endpoint("marker", model, provider=provider, transport="http", wire_shape="openai_response", base_url=url,
            capabilities_blob={"prompt_cache": {"mode": mode}}, thinking_levels_blob=["high"], default_thinking_level="high",
            supports_response_continuation=False, supports_streaming=False)
        transport = DirectEndpointTransport(credential_resolver=lambda _: "offline")
        attempts = []
        invoker = ShapeEndpointInvoker(transport=transport, native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True),
                                       native_model_auto=True, attempt_sink=attempts.append)
        binding = invoker._binding(ep)
        prepare = host.prepare_endpoint_plan
        monkeypatch.setattr(host, "prepare_endpoint_plan", lambda config: prepare(replace(config, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
        stable = (message("s", MessageRole.SYSTEM, PromptRegionIR.STABLE_SYSTEM),)
        settled = tuple(message(f"history-{i}", MessageRole.USER, PromptRegionIR.SETTLED_HISTORY) for i in range(80))
        active = message("active", MessageRole.USER, PromptRegionIR.ACTIVE_INPUT)
        dynamic = message("dynamic", MessageRole.DEVELOPER, PromptRegionIR.ACTIVE_DYNAMIC)
        growth = message("growth", MessageRole.USER, PromptRegionIR.ACTIVE_HISTORY)
        store = L1TurnStore((L1TurnIR("settled", settled, L1TurnState.SETTLED),), table_factory=native_turn_table_factory(native_module))
        selected = store.select_native_history("")
        assert selected is not None
        def forbidden(*args, **kwargs):
            pytest.fail("marker generation may not materialize frozen L or encode in Python")
        requests, expected, diagnostics = [], [], []
        oracle = PromptCacheCoordinator()
        for ix, tail in enumerate(((active, dynamic), (active, growth, dynamic))):
            plain = LLMRequestIR((*stable, *settled, *tail), (), GenerationPolicyIR(1024, thinking_level=ThinkingLevel.HIGH),
                                 logical_scope_id="pal:resident", request_instructions="suffix context", metadata={"turn_id": "turn", "llm_round_index": ix})
            raw = codec_for_shape(WireShape.OPENAI_RESPONSE).encode(plain, binding.context)
            _, encoded, diag = oracle.prepare_attempt(plain, binding.context, raw, f"oracle-{ix}")
            expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
            diagnostics.append(diag)
            view = NativeProjectedMessages(stable, selected.batches, tail, forbidden)
            requests.append(replace(plain, messages=view, native_history_projection=NativeHistoryProjection(len(stable), selected.batches, view)))
        portable_encode = OpenAIResponseCodec.encode
        monkeypatch.setattr(OpenAIResponseCodec, "encode", forbidden)
        # The native marker gate is specific to generation. The actual
        # provider /compact endpoint keeps its explicit cold compatibility route.
        assert all(invoker.native_direct_for(ep, req) for req in requests)
        assert not invoker.native_direct_for(ep, requests[0], allow_marker_generation=False)
        for ix, req in enumerate(requests):
            response, _ = invoker.invoke(ep, req, stream=False, timeout_seconds=4)
            assert response.message.text == "ok"
            assert seen[-1] == expected[ix]
            facts = invoker.prompt_cache.snapshot()["recent_attempts"][-1]
            for key in ("components", "parameters_hash", "change_reason", "prefix_preserved", "first_different_item", "first_different_component", "dynamic_unchanged", "applied_marker_paths", "wire_audit_fingerprint"):
                assert facts.get(key) == diagnostics[ix].get(key), key
            assert facts["transport_admitted"] and facts["native_projection_source"] == "native_table"
            if ix:
                assert facts["native_wire_shared_units_skipped"] >= 160
            assert not req.messages.materialized and not selected.records[0].materialized
        if mode == "explicit":
            state = invoker.keepalive_snapshot(ep)
            assert state["eligible"]
            epoch = state["anchor_epoch"]
            anchor = invoker.keepalive.anchor
            assert anchor is not None and anchor.native is not None and anchor.encoded is None
            assert invoker.invoke_keepalive(ep, epoch, LLMStreamControl())
            original, ping = seen[-2:]
            assert ping["input"][:-1] == original["input"] and ping["max_output_tokens"] == 16
            assert not requests[-1].messages.materialized
            anchor.spent = anchor.target * anchor.profile.write_multiplier
            assert invoker.claim_keepalive_compact(ep, epoch)
            compact = replace(requests[-1], metadata={**requests[-1].metadata, "keepalive_compact_epoch": epoch},
                              policy=replace(requests[-1].policy, max_output_tokens=200))
            response, _ = invoker.invoke(ep, compact, stream=False, timeout_seconds=4)
            assert response.message.text == "ok" and seen[-1]["max_output_tokens"] == 200
            assert not invoker.keepalive_compact_valid(ep, epoch)
        else:
            assert not invoker.keepalive_snapshot(ep)["eligible"]
        assert not selected.records[0].materialized
        # Cold compatibility changes ownership of the diagnostic description,
        # not the actual wire. Only then may the previous descriptor cross as
        # hashes/lengths; the frozen generation source stays in its owner.
        last_native = compact if mode == "explicit" else requests[-1]
        metadata = {key: value for key, value in last_native.metadata.items() if key != "keepalive_compact_epoch"}
        portable = replace(plain, policy=last_native.policy, metadata=metadata)
        raw = portable_encode(binding.codec, portable, binding.context)
        _, _, portable_diag = invoker.prompt_cache.prepare_attempt(portable, binding.context, raw, "cold-transition")
        assert portable_diag["change_reason"] == "unchanged"
        response, _ = invoker.invoke(ep, replace(last_native, metadata=metadata), stream=False, timeout_seconds=4)
        assert response.message.text == "ok"
        facts = invoker.prompt_cache.snapshot()["recent_attempts"][-1]
        assert facts["change_reason"] == "unchanged" and facts["wire_description_available"]
        assert facts["components"] == portable_diag["components"]
        assert not selected.records[0].materialized
        assert all(attempt.status == "success" for attempt in attempts)
        # Exercise the real async runtime admission and its retained generation
        # plan, not just direct endpoint invocation. It may not enter the
        # compatibility worker or encode/materialize the same native L.
        runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("marker"), endpoint_invoker=invoker)
        generation = replace(requests[-1], metadata={"turn_id": "runtime-turn", "llm_round_index": 0},
                             logical_scope_id="pal:runtime-marker")
        assert runtime._native_program_for(generation)
        outcome = asyncio.run(collect_generation(runtime.generate(generation)))
        assert outcome.text == "ok", outcome
        assert not selected.records[0].materialized
        assert invoker.prompt_cache.snapshot()["recent_attempts"][-1]["wire_description_available"]
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
