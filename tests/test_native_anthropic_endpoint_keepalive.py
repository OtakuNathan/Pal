"""The automatic Anthropic endpoint owns only an opaque native carrier.

Actual local HTTP requests are compared with the portable compiler before
forbidding Python prompt encoding, planning and frozen-history materialization.
"""
import asyncio
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading
import time

import pytest
from tests.declared_endpoint_policy import paid_cache

from pal.llm.cache_keepalive import NativeAnthropicKeepaliveMaterial
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import NativeHistoryProjection, NativeProjectedMessages, TextPartIR, ThinkingLevel
from pal.llm.native_model_invocation import NativeProjectionBridge, NativePull
from pal.llm.native_model_service import NativeModelError, NativeModelHost, SubmissionExtent
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.shapes.anthropic_messages import AnthropicMessagesCodec
from pal.llm.transport import DirectEndpointTransport, LLMStreamControl
from pal.shared.json_values import thaw_json
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_prompt_cache_policy import _active_tool_request, _request


@pytest.mark.parametrize("gateway", [False, True])
@pytest.mark.parametrize("retained", [False, True])
@pytest.mark.parametrize("case,strict", [(case, False) for case in (
    "compact", "changed", "renew_rejected", "provider_failure", "cancelled", "cancel_after_prepare", "expired", "clear",
    "refresh", "usage_missing", "sink_rejected", "superseded")] + [(case, True) for case in (
    "renew_rejected", "provider_failure", "cancelled", "cancel_after_prepare", "clear", "usage_missing", "sink_rejected", "superseded")])
def test_native_endpoint_keepalive_lifecycle(native_module, monkeypatch, tmp_path, gateway, retained, case, strict):
    host = NativeModelHost(native_module)
    if not host.supports_anthropic_compact_claim:
        host.close()
        pytest.skip("native Anthropic compact claim image required")
    seen, attempts, offers = [], [], []
    model = "anthropic/claude-opus-5.5" if gateway else "claude-opus-5-5"

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(payload)
            if self.path.endswith("/count_tokens"):
                body = b'{"input_tokens": 41}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            heartbeat = payload["max_tokens"] in (0, 1)
            usage = {"input_tokens": 30, "output_tokens": int(gateway) if heartbeat else 3,
                     "cache_read_input_tokens": 40000, "cache_creation_input_tokens": 0}
            if heartbeat and case == "renew_rejected":
                usage["cache_read_input_tokens"] = 39999
            if not heartbeat and case == "usage_missing":
                usage.pop("cache_creation_input_tokens")
                usage.pop("cache_read_input_tokens")
            value = {"id": "ping" if heartbeat else "generation", "model": model,
                     "type": "message", "role": "assistant", "provider": "fixture",
                     "content": [] if heartbeat else [{"type": "text", "text": "ok"}],
                     "usage": usage}
            if not heartbeat:
                value["stop_reason"] = "end_turn"
            failed = heartbeat and case == "provider_failure"
            if failed:
                value = {"type": "error", "error": {"type": "overloaded_error", "message": "fixture"}}
            body = json.dumps(value).encode()
            self.send_response(503 if failed else 200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    invoker = None
    try:
        ep = endpoint("fixture", model, provider="openrouter" if gateway else "anthropic",
            transport="http", wire_shape="anthropic_messages",
            base_url="https://openrouter.ai/api" if gateway else "https://api.anthropic.com",
            capabilities_blob={"prompt_cache": {"mode": "explicit", "minimum_tokens": 1024,
                               **paid_cache(model, "anthropic_messages", "https://openrouter.ai/api" if gateway else "https://api.anthropic.com")},
                               "strategy_options": {"always_adaptive": True}},
            supports_response_continuation=False, supports_streaming=False)
        coordinator = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
        if strict:
            host.configure_secrets(tmp_path)
            monkeypatch.setenv("SHARED_TEST_KEY", "synthetic")
        transport = DirectEndpointTransport(credential_resolver=lambda _: pytest.fail("portable credentials") if strict else "offline")
        invoker = ShapeEndpointInvoker(transport=transport, native_model_host=host,
            native_projection_bridge=NativeProjectionBridge(host, direct=True), native_model_auto=True, native_model_required=strict,
            prompt_cache=coordinator, attempt_sink=lambda a: (attempts.append(a), case != "sink_rejected")[1])
        runtime = None
        if case == "compact" and retained:
            from pal.llm.runtime import EndpointResolver, LLMRuntime
            from tests.test_model_switch import Settings
            runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("fixture"), endpoint_invoker=invoker)
            runtime_sink = invoker.attempt_sink
            def observe_attempt(attempt):
                attempts.append(attempt)
                return runtime_sink(attempt) if runtime_sink is not None else True
            invoker.attempt_sink = observe_attempt
        binding = invoker._binding(ep)
        prepare = host.prepare_endpoint_plan
        monkeypatch.setattr(host, "prepare_endpoint_plan", lambda cfg: prepare(
            replace(cfg, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
        accept = host.accept_stream

        def accept_stream(stream):
            receipt = accept(stream)
            if receipt and receipt.keepalive_token is not None:
                offers.append(receipt.keepalive_token)
                if case == "superseded":
                    invoker.clear_keepalive()
            return receipt
        monkeypatch.setattr(host, "accept_stream", accept_stream)

        request_base = _active_tool_request(_request())
        base = replace(request_base, metadata={"turn_id": "initial"},
                       policy=replace(request_base.policy, thinking_level=ThinkingLevel.LOW))
        compact = replace(base, messages=(*base.messages[:-1],
            replace(base.messages[-1], parts=(TextPartIR("compact suffix"),))),
            policy=replace(base.policy, max_output_tokens=256), metadata={"turn_id": "compact"})
        changed = replace(compact, messages=(*compact.messages[:2],
            replace(compact.messages[2], parts=(TextPartIR("changed prefix " * 900),)), *compact.messages[3:]))
        codec = AnthropicMessagesCodec()
        oracle_context = replace(binding.context, native_cache_binding=None)

        def oracle(req):
            portable = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
            raw = codec.encode(req, oracle_context)
            return portable.inject(raw, portable.plan(req, oracle_context, raw))
        encoded = oracle(base)
        expected = {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}
        ping = codec.prepare_keepalive(encoded, oracle_context)
        assert ping is not None
        expected_ping = {**thaw_json(ping.payload), **thaw_json(ping.extra_body)}
        side = replace(base, logical_scope_id="pal:btw", metadata={"turn_id": "side", "transient_history": True})
        side_wire = oracle(side)
        expected_side = {**thaw_json(side_wire.payload), **thaw_json(side_wire.extra_body)}
        raw_count = thaw_json(codec.encode(base, oracle_context).payload)
        raw_count.pop("max_tokens", None)
        raw_count.pop("temperature", None)
        compact_wire = oracle(compact)
        expected_compact = {**thaw_json(compact_wire.payload), **thaw_json(compact_wire.extra_body)}

        def forbidden(*args, **kwargs):
            pytest.fail("native Anthropic keepalive must not reconstruct Python wire or frozen history")
        selected = None
        views = []
        if retained:
            from pal.memory.native_turn_storage import native_turn_table_factory
            from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
            store = L1TurnStore((L1TurnIR("settled", base.messages[1:2], L1TurnState.SETTLED),),
                                table_factory=native_turn_table_factory(native_module))
            selected = store.select_native_history("")
            assert selected is not None
            def project(req):
                view = NativeProjectedMessages(req.messages[:1], selected.batches, req.messages[2:], forbidden)
                views.append(view)
                return replace(req, messages=view, native_history_projection=NativeHistoryProjection(1, selected.batches, view))
        else:
            def project(req):
                return req
        monkeypatch.setattr(AnthropicMessagesCodec, "encode", forbidden)
        monkeypatch.setattr(AnthropicMessagesCodec, "prepare_keepalive", forbidden)
        monkeypatch.setattr(coordinator, "plan", forbidden)
        monkeypatch.setattr(coordinator, "inject", forbidden)

        async def generate(req):
            req = project(req)
            assert invoker.native_direct_for(ep, req)
            assert not invoker.native_direct_for(ep, req, allow_marker_generation=False)
            iterator = invoker._iterate(ep, req, stream=False, timeout_seconds=5, poll_native=retained)
            updates = []
            try:
                for item in iterator:
                    if isinstance(item, NativePull):
                        await item.execute()
                    else:
                        updates.append(item)
                return updates[-1].response
            finally:
                iterator.close()

        async def generate_runtime(req):
            from pal.llm.contracts import collect_generation
            projected = project(req)
            assert runtime is not None and runtime._native_program_for(projected)
            outcome = await collect_generation(runtime.generate(projected))
            assert outcome.text == "ok", outcome
            record = coordinator.snapshot()["recent_attempts"][-1]
            assert record["native_economic_settlement"] == "credited"
            assert record["native_projection_source"] == "native_table"
            return outcome.response

        response = asyncio.run(generate_runtime(base) if runtime is not None else generate(base))
        assert response.message.text == "ok" and seen == [expected]
        anchor = invoker.keepalive.anchor
        if case in {"usage_missing", "sink_rejected", "superseded"}:
            assert anchor is None
            if case != "sink_rejected":
                assert len(offers) == 1
                with pytest.raises(NativeModelError) as refused:
                    host.prepare_keepalive(ep.endpoint_id, offers[0], timeout_ms=1000)
                assert refused.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
            else:
                assert not offers
            return
        assert anchor is not None and isinstance(anchor.native, NativeAnthropicKeepaliveMaterial)
        token, epoch = anchor.native.token, anchor.epoch
        assert offers == [token]
        assert anchor.encoded is None and invoker.keepalive_snapshot(ep)["eligible"]
        invoker.end_prompt_cache_turn("initial")
        if case == "compact" and not retained:
            if not gateway:
                # Count is auxiliary on the same mounted economic image.
                # It must not retire the resident accepted carrier.
                from pal.llm.native_model_service import NativeAuxKind, NativeCounted
                from pal.llm.native_model_invocation import _native_config
                policy = coordinator.anthropic_policy(oracle_context)
                mount = _native_config(host, binding, base, anthropic_policy=policy)
                count = invoker.native_auxiliary_program(ep, base, kind=NativeAuxKind.COUNT, poll_native=False)
                with pytest.raises(StopIteration) as counted:
                    next(count)
                assert isinstance(counted.value.value, NativeCounted) and counted.value.value.input_tokens == 41
                assert seen.pop() == raw_count
                assert _native_config(host, binding, base, auxiliary=True, anthropic_policy=policy) is mount
            assert asyncio.run(generate(side)).message.text == "ok"
            assert seen.pop() == expected_side
            assert invoker.keepalive.anchor is anchor and offers == [token]

        def refuse(token):
            with pytest.raises(NativeModelError) as refused:
                host.prepare_keepalive(ep.endpoint_id, token, timeout_ms=1000)
            assert refused.value.failure.extent is SubmissionExtent.NOT_SUBMITTED

        if case in {"clear", "refresh"}:
            if case == "refresh":
                monkeypatch.setattr(transport, "refresh_credentials", lambda: True)
                assert invoker.refresh_credentials()
            else:
                invoker.clear_keepalive()
            assert invoker.keepalive.anchor is None
            refuse(token)
        elif case == "expired":
            anchor.expires_at = time.monotonic() - 1
            assert not invoker.keepalive_snapshot(ep)["eligible"]
            assert not invoker.invoke_keepalive(ep, epoch, LLMStreamControl())
            refuse(token)
        else:
            control = LLMStreamControl()
            if case == "cancelled":
                control.cancel("fixture")
            if case == "cancel_after_prepare":
                original_prepare = host.prepare_keepalive
                def cancel_after_prepare(*args, **kwargs):
                    result = original_prepare(*args, **kwargs)
                    control.cancel("fixture")
                    return result
                with monkeypatch.context() as patch:
                    patch.setattr(host, "prepare_keepalive", cancel_after_prepare)
                    assert not invoker.invoke_keepalive(ep, epoch, control)
                renewed = False
            else:
                renewed = (asyncio.run(runtime.keepalive_once(epoch)) if runtime is not None
                           else invoker.invoke_keepalive(ep, epoch, control))
            assert renewed == (case in {"compact", "changed"})
            assert attempts[-1].operation == "keepalive"
            if case not in {"cancelled", "cancel_after_prepare"}:
                assert seen == [expected, expected_ping]
            else:
                assert seen == [expected]
            if not renewed:
                refuse(token)
                assert invoker.keepalive_snapshot(ep)["reason"] == "renewal_not_confirmed"
            else:
                assert invoker.keepalive_snapshot(ep)["renewals"] == 1
                assert attempts[-1].usage.cached_input_tokens == 40000
                anchor.spent = anchor.target * anchor.profile.write_multiplier
                assert invoker.claim_keepalive_compact(ep, epoch)
                req = replace(compact if case == "compact" else changed,
                              metadata={"turn_id": "compact", "keepalive_compact_epoch": epoch,
                                        "transient_history": True, "compaction_policy": "fixture"})
                if case == "compact":
                    assert asyncio.run(generate_runtime(req) if runtime is not None else generate(req)).message.text == "ok"
                    assert seen == [expected, expected_ping, expected_compact]
                    assert len(offers) == 2
                    assert invoker.keepalive.anchor is None
                    refuse(offers[-1])
                else:
                    with pytest.raises(NativeModelError) as refused:
                        asyncio.run(generate(req))
                    assert refused.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
                    assert seen == [expected, expected_ping]
                    assert invoker.keepalive.anchor is None
                refuse(token)
                assert not invoker.keepalive_compact_valid(ep, epoch)
        if selected is not None:
            assert not selected.records[0].materialized
            assert all(not view.materialized for view in views)
    finally:
        if invoker is not None:
            invoker.close()
        else:
            host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
