"""Native heartbeat uses an admitted old L token; it cannot restore retired history."""
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading
import time

import pytest
from tests.declared_endpoint_policy import paid_cache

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


@pytest.mark.parametrize("source", ["effective", "table"])
@pytest.mark.parametrize("case", ["renew", "removed", "stale_left", "changed_marker"])
def test_native_heartbeat_wire_replay_and_refusal(native_module, monkeypatch, case, source):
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
            base_url="https://api.openai.com/v1", capabilities_blob={"prompt_cache": {"mode": "explicit", **paid_cache()}},
            thinking_levels_blob=["high"], default_thinking_level="high", supports_response_continuation=False)
        transport = DirectEndpointTransport(credential_resolver=lambda _: "offline")
        attempts = []
        bridge = NativeProjectionBridge(host, direct=True)
        invoker = ShapeEndpointInvoker(transport=transport, native_model_host=host, native_projection_bridge=bridge,
                                       native_model_auto=True, attempt_sink=attempts.append)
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
                assert invoker.keepalive.claim_compact("epoch", fingerprint)
                assert not invoker.keepalive.prove_native_compact("epoch", fingerprint, replace(markers, cache_key="wrong"))
                assert invoker.keepalive.consume_native_compact("epoch", fingerprint, markers)
                assert not invoker.keepalive.consume_native_compact("epoch", fingerprint, markers)
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("case", ["renew", "changed", "retired_left", "retired_after_open", "removed"])
def test_strict_responses_retained_carrier_never_recompiles(native_module, monkeypatch, tmp_path, case):
    from pal.llm.cache_keepalive import NativeRetainedKeepaliveMaterial
    from pal.llm.native_model_service import NativeModelError, SubmissionExtent
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.transport import DirectEndpointTransport

    sent = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            raw = self.rfile.read(int(self.headers["Content-Length"]))
            sent.append((raw, json.loads(raw)))
            first = len(sent) == 1
            value = {"id": f"r{len(sent)}", "model": "gpt-6.2-sol", "provider": "fixture", "status": "completed",
                "output": [{"id": "m", "type": "message", "role": "assistant", "status": "completed",
                            "content": [{"type": "output_text", "text": "PING"}]}],
                "usage": {"input_tokens": 40010, "output_tokens": 5,
                          "input_tokens_details": {"cached_tokens": 0 if first else 40000,
                                                   "cache_write_tokens": 40000 if first else 0}},
                "input_transformations": ([{"id": "old", "type": "reasoning", "action": "removed", "reason": "prefix_mismatch"}]
                                           if not first and case == "removed" else [])}
            if not first:
                # Report actual billed cost so the next paid action would
                # exceed the write budget; the authority is native usage.
                value["usage"]["cost"] = .1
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
    host.configure_secrets(tmp_path)
    monkeypatch.setenv("SHARED_TEST_KEY", "synthetic")

    def forbidden(*_, **__):
        pytest.fail("native retained heartbeat must not reconstruct semantic request or publish L")

    ep = endpoint("marker", "gpt-6.2-sol", provider="openai", wire_shape="openai_response",
        transport="http", base_url="https://api.openai.com/v1", capabilities_blob={"prompt_cache": {"mode": "explicit", **paid_cache()}},
        thinking_levels_blob=["high"], default_thinking_level="high", supports_streaming=False)
    bridge = NativeProjectionBridge(host, direct=True)
    observed = []
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True, native_projection_bridge=bridge, attempt_sink=observed.append)
    prepare = host.prepare_endpoint_plan
    monkeypatch.setattr(host, "prepare_endpoint_plan", lambda config: prepare(replace(config, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
    req = LLMRequestIR((message("stable", MessageRole.SYSTEM, PromptRegionIR.STABLE_SYSTEM),
            message("left", MessageRole.USER, PromptRegionIR.SETTLED_HISTORY),
            message("active", MessageRole.USER, PromptRegionIR.ACTIVE_INPUT),
            message("dynamic", MessageRole.DEVELOPER, PromptRegionIR.ACTIVE_DYNAMIC)), (),
            GenerationPolicyIR(1024, thinking_level=ThinkingLevel.HIGH), logical_scope_id="pal:resident",
            metadata={"turn_id": "origin"}, request_instructions="keep original reasoning context")

    def change_left():
        changed = replace(req, messages=(replace(req.messages[0], parts=(TextPartIR("different stable"),)), *req.messages[1:]))
        bridge.prepare(ep.endpoint_id, changed)

    try:
        monkeypatch.setattr("pal.llm.endpoint.keepalive_profile", forbidden)
        monkeypatch.setattr("pal.llm.cache_reminder.reminder_ttl", forbidden)
        # Strict cold composition and actual generation must consume the
        # model-image descriptor, not the independent portable policy oracle.
        for name in (
            "pal.llm.shapes.base.bind_request_capabilities",
            "pal.llm.shapes.base.bind_prompt_cache_capabilities",
            "pal.llm.cache_policy.resolve_mode",
            "pal.llm.cache_policy.native_cache_affinity",
            "pal.llm.cache_policy.native_generation_marker_policy",
            "pal.llm.cache_policy.native_anthropic_policy",
            "pal.llm.prompt_cache._resolve_profile",
            "pal.llm.prompt_cache._resolve_dialect",
            "pal.llm.prompt_cache.resolve_mode",
            "pal.llm.prompt_cache.native_response_marker_policy",
            "pal.llm.prompt_cache.native_anthropic_policy",
        ):
            monkeypatch.setattr(name, forbidden)
        assert invoker.invoke(ep, req)[0].text == "PING"
        anchor = invoker.keepalive.anchor
        assert anchor is not None and isinstance(anchor.native, NativeRetainedKeepaliveMaterial)
        token, epoch = anchor.native.token, anchor.epoch
        assert len(sent) == 1
        # Even an exact carrier token is not a paid action permit. The
        # native host must refuse both opening paths before a provider write.
        from pal.llm.native_model_service import NativeGenerationCacheScope
        with pytest.raises(NativeModelError) as unpaid:
            host.prepare_keepalive(ep.endpoint_id, token, timeout_ms=1000)
        assert unpaid.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        with pytest.raises(NativeModelError) as unclaimed:
            host.generate(ep.endpoint_id, req, "unauthorized-compact", stream=False, timeout_ms=1000,
                          cache_scope=NativeGenerationCacheScope("unclaimed", "unclaimed", True, token, (True, {}, True)))
        assert unclaimed.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert "paid compact permit" in unclaimed.value.failure.diagnostic
        assert len(sent) == 1
        if case == "retired_left":
            change_left()
        if case == "retired_after_open":
            original = host.prepare_keepalive
            def retire_after_open(*args, **kwargs):
                result = original(*args, **kwargs)
                change_left()
                return result
            monkeypatch.setattr(host, "prepare_keepalive", retire_after_open)
        with monkeypatch.context() as guard:
            guard.setattr(NativeKeepaliveMaterial, "heartbeat", forbidden)
            guard.setattr("pal.llm.endpoint.iterate_native_model", forbidden)
            if case != "retired_after_open":
                guard.setattr(bridge, "prepare", forbidden)
            renewed = invoker.invoke_keepalive(ep, epoch, LLMStreamControl())
        if case in {"retired_left", "retired_after_open"}:
            assert not renewed and len(sent) == 1
            return
        assert len(sent) == 2
        old, ping = sent[0][1], sent[1][1]
        assert ping["input"][:-1] == old["input"]
        assert ping["input"][-1]["content"][0]["text"] == "Reply only with PING. Do not call tools."
        assert ping["max_output_tokens"] == 16
        assert {k: v for k, v in old.items() if k not in {"input", "max_output_tokens"}} == {
                k: v for k, v in ping.items() if k not in {"input", "max_output_tokens"}}
        if case == "removed":
            assert not renewed and invoker.keepalive_snapshot(ep)["reason"] == "reasoning_removed"
            return
        assert renewed, (invoker.keepalive_snapshot(ep), observed)
        # Billing evidence may not be present on every model response.
        # If no cost was reported, exhaust the bounded real renewal budget.
        for _ in range(20):
            if invoker.keepalive_snapshot(ep)["decision"] == "compact":
                break
            assert invoker.invoke_keepalive(ep, epoch, LLMStreamControl())
        assert invoker.claim_keepalive_compact(ep, epoch)
        size = len(sent)
        marker = replace(req, policy=replace(req.policy, max_output_tokens=256),
                         metadata={"turn_id": "compact", "keepalive_compact_epoch": epoch, "transient_history": True,
                                   "compaction_policy": "fixture"})
        if case == "changed":
            marker = replace(marker, messages=(replace(req.messages[0], parts=(TextPartIR("changed"),)), *req.messages[1:]))
            with pytest.raises(NativeModelError) as refused:
                invoker.invoke(ep, marker)
            assert refused.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
            assert len(sent) == size
        else:
            assert invoker.invoke(ep, marker)[0].text == "PING"
            assert len(sent) == size + 1
        assert not invoker.keepalive_compact_valid(ep, epoch)
        with pytest.raises(NativeModelError):
            host.prepare_keepalive(ep.endpoint_id, token, timeout_ms=1000)
    finally:
        invoker.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
