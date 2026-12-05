"""Native heartbeat uses an admitted old L token; it cannot restore retired history."""
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading
import time

import pytest

from pal.llm.cache_capabilities import keepalive_profile
from pal.llm.cache_keepalive import NativeKeepaliveMaterial
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.endpoint_spec import endpoint_spec_fingerprint
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, LLMResponseUpdate, MessageRole, NativeHistoryProjection, NativeProjectedMessages, PromptRegionIR, TextPartIR, ThinkingLevel
from pal.llm.native_model_invocation import NativeProjectionBridge, iterate_native_model
from pal.llm.native_model_service import NativeModelHost
from pal.llm.transport import DirectEndpointTransport, LLMStreamControl
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def message(identity, role, region):
    return LLMMessageIR(role, (TextPartIR(identity * 20),), message_id=identity, prompt_region=region)


@pytest.mark.parametrize("strict", [False, True])
@pytest.mark.parametrize("source", ["effective", "table"])
@pytest.mark.parametrize("case", ["renew", "removed", "stale_left", "changed_marker"])
def test_native_heartbeat_wire_replay_and_refusal(native_module, monkeypatch, tmp_path, case, source, strict):
    if not getattr(native_module, "MODEL_RESPONSE_PROVIDER_EVIDENCE_ENABLED", False):
        pytest.skip("native provider evidence image required")
    sent = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            sent.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            first = len(sent) == 1
            response = {"id": f"response-{len(sent)}", "model": "gpt-6.2-sol", "provider": "fixture", "status": "completed",
                "output": [{"type": "message", "id": "msg", "role": "assistant", "status": "completed", "content": [{"type": "output_text", "text": "PING"}]}],
                "usage": {"input_tokens": 40010, "output_tokens": 5, "input_tokens_details": {"cached_tokens": 0 if first else 40000,
                    "cache_write_tokens": 40000 if first else 0}},
                "input_transformations": ([{"id": "old", "type": "reasoning", "action": "removed", "reason": "prefix_mismatch"}]
                    if not first and case == "removed" else [])}
            body = json.dumps(response).encode()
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
        ep = endpoint("marker", "gpt-6.2-sol", provider="openai", transport="http", wire_shape="openai_response",
            base_url="https://api.openai.com/v1", capabilities_blob={"prompt_cache": {"mode": "explicit"}},
            thinking_levels_blob=["high"], default_thinking_level="high", supports_response_continuation=False)
        if strict:
            host.configure_secrets(tmp_path)
            monkeypatch.setenv("SHARED_TEST_KEY", "synthetic")
        transport = DirectEndpointTransport(credential_resolver=lambda _: pytest.fail("portable credentials") if strict else "offline")
        attempts = []
        bridge = NativeProjectionBridge(host, direct=True)
        invoker = ShapeEndpointInvoker(transport=transport, native_model_host=host, native_projection_bridge=bridge,
                                       native_model_auto=True, native_model_required=strict, attempt_sink=attempts.append)
        binding = invoker._binding(ep)
        prepare = host.prepare_endpoint_plan
        monkeypatch.setattr(host, "prepare_endpoint_plan", lambda config: prepare(replace(config, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
        req = LLMRequestIR((message("stable", MessageRole.SYSTEM, PromptRegionIR.STABLE_SYSTEM),
            message("left", MessageRole.USER, PromptRegionIR.SETTLED_HISTORY),
            message("active", MessageRole.USER, PromptRegionIR.ACTIVE_INPUT),
            message("dynamic", MessageRole.DEVELOPER, PromptRegionIR.ACTIVE_DYNAMIC)), (),
            GenerationPolicyIR(1024, thinking_level=ThinkingLevel.HIGH), logical_scope_id="pal:resident",
            request_instructions="keep original reasoning context")
        authored = req.messages
        assert isinstance(authored, tuple)
        selected = None
        if source == "table":
            from pal.memory.native_turn_storage import native_turn_table_factory
            from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
            store = L1TurnStore((L1TurnIR("settled", authored[1:2], L1TurnState.SETTLED),),
                               table_factory=native_turn_table_factory(native_module))
            selected = store.select_native_history("")
            assert selected is not None
            def forbidden_read():
                pytest.fail("native heartbeat must not materialize frozen history")
            view = NativeProjectedMessages(authored[:1], selected.batches, authored[2:], forbidden_read)
            req = replace(req, messages=view, native_history_projection=NativeHistoryProjection(1, selected.batches, view))
        receipts = []
        outcomes = list(iterate_native_model(host, binding, req, None, stream=False, timeout_seconds=5,
            response_id="first", chain=False, control=None, on_head=lambda *_: None, on_prepared=receipts.append,
            admission=invoker._native_admission, projection_bridge=bridge))
        assert len(sent) == 1 and len(receipts) == 1 and isinstance(outcomes[-1], LLMResponseUpdate)
        receipt = receipts[0]
        assert receipt.markers is not None and receipt.left is not None
        markers = receipt.markers
        if case == "changed_marker":
            markers = replace(markers, points=(*markers.points[:-1], replace(markers.points[-1], fingerprint="0" * 64)))
        material = NativeKeepaliveMaterial(req, markers, receipt.left)
        profile = keepalive_profile(binding.spec, ("30m",))
        assert profile is not None
        invoker.keepalive.capture(epoch="epoch", endpoint_id=ep.endpoint_id, binding=endpoint_spec_fingerprint(binding.spec),
            scope_key="scope", turn_id="turn", native=material, profile=profile, usage=outcomes[-1].response.usage,
            started_at=time.monotonic(), provider="fixture")
        assert invoker.keepalive_snapshot(ep)["eligible"]
        if case == "stale_left":
            changed = replace(req, messages=(replace(authored[0], parts=(TextPartIR("new stable"),)), *authored[1:]),
                              native_history_projection=None)
            assert bridge.prepare(ep.endpoint_id, changed)[1] != receipt.left
        def forbidden(*args, **kwargs):
            pytest.fail("heartbeat must not publish resident L")
        monkeypatch.setattr(host, "synchronize_left", forbidden)
        monkeypatch.setattr(host, "left", forbidden, raising=False)
        renewed = invoker.invoke_keepalive(ep, "epoch", LLMStreamControl())
        assert renewed == (case == "renew")
        if selected is not None:
            assert not selected.records[0].materialized and not req.messages.materialized
        state = invoker.keepalive_snapshot(ep)
        assert state["renewals"] == (1 if renewed else 0)
        if case in {"stale_left", "changed_marker"}:
            assert len(sent) == 1
            assert attempts[-1].status == "failed"
        else:
            assert len(sent) == 2
            original, ping = sent
            assert ping["input"][:-1] == original["input"]
            assert ping["input"][-1] == {"role": "user", "content": [{"type": "input_text", "text": "Reply only with PING. Do not call tools."}]}
            assert ping["max_output_tokens"] == 16
            assert {k: v for k, v in ping.items() if k not in {"input", "max_output_tokens"}} == {k: v for k, v in original.items() if k not in {"input", "max_output_tokens"}}
            assert attempts[-1].usage.cached_input_tokens == 40000
            if case == "removed":
                assert state["reason"] == "reasoning_removed"
            else:
                anchor = invoker.keepalive.anchor
                assert anchor is not None
                anchor.spent = anchor.target * profile.write_multiplier
                fingerprint = endpoint_spec_fingerprint(binding.spec)
                if strict:
                    # A mutable observer is not payment or claim authority.
                    assert not invoker.keepalive.claim_compact("epoch", fingerprint)
                    for _ in range(20):
                        if invoker.keepalive_snapshot(ep)["decision"] == "compact":
                            break
                        assert invoker.invoke_keepalive(ep, "epoch", LLMStreamControl())
                assert invoker.keepalive.claim_compact("epoch", fingerprint)
                assert not invoker.keepalive.prove_native_compact("epoch", fingerprint, replace(markers, cache_key="wrong"))
                assert invoker.keepalive.consume_native_compact("epoch", fingerprint, markers)
                assert not invoker.keepalive.consume_native_compact("epoch", fingerprint, markers)
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
