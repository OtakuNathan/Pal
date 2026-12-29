"""Default explicit/hybrid Responses endpoint: native ownership end to end."""
import asyncio
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.contracts import collect_generation
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import (GenerationPolicyIR, ImagePartIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeHistoryProjection,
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
@pytest.mark.parametrize("raw_replay", [False, True])
@pytest.mark.parametrize("vision", [False, True])
def test_default_marker_route_with_retained_native_history(native_module, monkeypatch, mode, gateway, raw_replay, vision):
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
            if self.path.endswith("/input_tokens"):
                value = {"object": "response.input_tokens", "input_tokens": 41}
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
        # Legacy inbound attribution belongs only to local history. It must
        # not reduce the provider feature set or alter frozen wire fingerprints.
        settled = (replace(settled[0], metadata={"from_user_id": "channel-user", "source_metadata": {"update": "opaque"}}), *settled[1:])
        if vision:
            if not host.supports_vision_projection:
                pytest.skip("native vision capability required")
            settled = (replace(settled[0], parts=(*settled[0].parts, ImagePartIR("data:image/png;base64,AAEC"))), *settled[1:])
        if raw_replay:
            if not host.shares_marker_aux_mount:
                pytest.skip("image predates raw replay diagnostic parity")
            from pal.llm.ir import ReplayEnvelope
            settled = (*settled, LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),), message_id="raw-replay",
                prompt_region=PromptRegionIR.SETTLED_HISTORY, replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "marker", model,
                    {"output": [{"type": "message", "id": "done", "role": "assistant", "status": "completed",
                        "content": [{"type": "output_text", "text": "done", "prompt_cache_breakpoint": {"mode": "explicit"}}]}]})))
        active = message("active", MessageRole.USER, PromptRegionIR.ACTIVE_INPUT)
        if vision:
            active = replace(active, parts=(*active.parts, ImagePartIR("https://fixture.invalid/image.jpg")))
        dynamic = replace(message("dynamic", MessageRole.DEVELOPER, PromptRegionIR.ACTIVE_DYNAMIC),
            semantic_kind="pal_prompt_context", metadata={"pal_authored": True, "scope_turn_id": "turn",
                "context_key": "runtime:checklist", "context_kind": "state", "context_title": "Checklist",
                "source_revision": 3, "withdrawn": False, "context_action": "replace", "replaces_revision": 2})
        growth = message("growth", MessageRole.USER, PromptRegionIR.ACTIVE_HISTORY)
        store = L1TurnStore((L1TurnIR("settled", settled, L1TurnState.SETTLED),), table_factory=native_turn_table_factory(native_module))
        selected = store.select_native_history("")
        assert selected is not None
        def forbidden(*args, **kwargs):
            pytest.fail("marker generation may not materialize frozen L or encode in Python")
        requests, expected, diagnostics, expected_counts = [], [], [], []
        oracle = PromptCacheCoordinator()
        for ix, tail in enumerate(((active, dynamic), (active, growth, dynamic))):
            plain = LLMRequestIR((*stable, *settled, *tail), (), GenerationPolicyIR(1024, thinking_level=ThinkingLevel.HIGH),
                                 logical_scope_id="pal:resident", request_instructions="suffix context", metadata={"turn_id": "turn", "llm_round_index": ix})
            raw = codec_for_shape(WireShape.OPENAI_RESPONSE).encode(plain, binding.context)
            from pal.llm.compaction import token_count_payload
            expected_counts.append(token_count_payload(thaw_json(raw.payload)))
            _, encoded, diag = oracle.prepare_attempt(plain, binding.context, raw, f"oracle-{ix}")
            expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
            diagnostics.append(diag)
            view = NativeProjectedMessages(stable, selected.batches, tail, forbidden)
            requests.append(replace(plain, messages=view, native_history_projection=NativeHistoryProjection(len(stable), selected.batches, view)))
        portable_encode = OpenAIResponseCodec.encode
        monkeypatch.setattr(OpenAIResponseCodec, "encode", forbidden)
        # Explicitly disabling the generation marker capability must still
        # choose the old-image compatibility route before submission.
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
            if ix == 0 and not gateway and host.shares_marker_aux_mount:
                from pal.llm.native_model_invocation import _native_config
                from pal.llm.native_model_service import NativeAuxKind, NativeCounted
                mount = _native_config(host, binding, req)
                assert _native_config(host, binding, req, auxiliary=True) is mount
                program = invoker.native_auxiliary_program(ep, req, kind=NativeAuxKind.COUNT, poll_native=False)
                with pytest.raises(StopIteration) as counted:
                    next(program)
                assert isinstance(counted.value.value, NativeCounted) and counted.value.value.input_tokens == 41
                assert seen[-1] == expected_counts[ix]
                assert _native_config(host, binding, req) is mount
                assert not req.messages.materialized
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


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
@pytest.mark.parametrize("frozen", [False, True])
def test_default_standalone_compact_marker_schema(native_module, monkeypatch, caplog, mode, frozen):
    """Count and compact have distinct wire schemas, including replay controls."""
    if not getattr(native_module, "MODEL_COMPACT_CACHE_MARKERS_ENABLED", False):
        pytest.skip("native standalone compact marker image required")
    import logging
    caplog.set_level(logging.INFO, logger="pal.llm.endpoint")
    from pal.llm.compaction import native_origin
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.ir import ReplayEnvelope
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
    from tests.test_model_compaction_strategies import OperationTransport, native_output

    seen = []
    model = "gpt-6.2-sol"
    ep = endpoint("marker", model, provider="openai", transport="http", wire_shape="openai_response",
                  base_url="https://api.openai.com/v1", capabilities_blob={"prompt_cache": {"mode": mode}},
                  thinking_levels_blob=["low", "high"], default_thinking_level="high",
                  supports_response_continuation=False, supports_streaming=False)
    # A native window can preserve old span coordinates or replace them.
    # Both cases run through a second actual compact below.
    prefix = [{"role": role, "content": [{"type": "input_text", "text": role * 40}]} for role in ("system", "developer")]
    compact_value = {"output": (prefix if frozen else []) + native_output(), "usage": {"input_tokens": 80, "output_tokens": 41}}

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            seen.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            value = (compact_value if self.path.endswith("/compact") else {"object": "response.input_tokens", "input_tokens": 41})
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
    from pal.llm.shapes.base import _JSONFrame
    class LegacyTransport(OperationTransport):
        def frames(self, endpoint, request):
            for frame in super().frames(endpoint, request):
                yield _JSONFrame(frame.sequence, compact_value) if request.operation == "compact" else frame
    legacy_transport = LegacyTransport()
    legacy = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("marker"),
                        endpoint_invoker=ShapeEndpointInvoker(transport=legacy_transport))
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
        native_model_host=host, native_model_auto=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("marker"), endpoint_invoker=invoker)
    try:
        prepare = host.prepare_endpoint_plan
        monkeypatch.setattr(host, "prepare_endpoint_plan", lambda config: prepare(replace(config, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
        # Compact reclassifies the entire closed source, even active/dynamic
        # regions. A continuity target whose configuration item was removed
        # must not silently move to the adjacent user text.
        stable = (message("system", MessageRole.SYSTEM, PromptRegionIR.STABLE_SYSTEM if frozen else PromptRegionIR.UNSPECIFIED),
                  message("developer", MessageRole.DEVELOPER, PromptRegionIR.STABLE_SYSTEM))
        settled = tuple(replace(message(f"history-{i}", MessageRole.USER, PromptRegionIR.SETTLED_HISTORY),
            metadata={"continuity_part_index": 0} if i == 1 else {}) for i in range(60))
        replay = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),), message_id="replay",
            prompt_region=PromptRegionIR.SETTLED_HISTORY, replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "marker", model,
                {"output": [{"type": "message", "id": "msg_done", "role": "assistant", "status": "completed",
                    "content": [{"type": "output_text", "text": "done", "prompt_cache_breakpoint": {"mode": "explicit"}}]}]}))
        call = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("call", "tool", {}),),
                            message_id="call", prompt_region=PromptRegionIR.ACTIVE_HISTORY)
        result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("call", "tool", "result"),),
                              message_id="result", prompt_region=PromptRegionIR.ACTIVE_HISTORY)
        effort = replace(message("effort", MessageRole.USER, PromptRegionIR.ACTIVE_INPUT),
            metadata={"continuity_part_index": 0, "pal_effort_update": {"endpoint_id": "marker", "model_id": model,
                "wire_shape": WireShape.OPENAI_RESPONSE.value, "route_origin": native_origin(LLMEndpointSpec.from_value(ep)),
                "effort": "low"}})
        dynamic = message("context", MessageRole.DEVELOPER, PromptRegionIR.ACTIVE_DYNAMIC)
        settled = (*settled, replay)
        tail = (call, result, effort, dynamic)
        plain = LLMRequestIR((*stable, *settled, *tail), (), GenerationPolicyIR(1024, thinking_level=ThinkingLevel.HIGH),
                             logical_scope_id="pal:resident" if frozen else "", request_instructions="not compact input",
                             metadata={"turn_id": "turn", "prompt_cache_scope_id": "custom-empty-scope"})
        pending = replace(plain, messages=(*stable, message("next", MessageRole.USER, PromptRegionIR.ACTIVE_INPUT)),
                          request_instructions="next instructions") if frozen else None
        expected = asyncio.run(legacy.acompact_native(plain, next_request=pending))
        expected_wire = [(f"/v1/responses/{r.operation}", {**thaw_json(r.payload), **thaw_json(r.extra_body)}) for r in legacy_transport.requests]
        legacy_transport.requests.clear()
        window = LLMMessageIR(MessageRole.ASSISTANT, (), message_id="window", prompt_region=PromptRegionIR.SETTLED_HISTORY, replay=expected[0])
        second_tail = (message("second-input", MessageRole.USER, PromptRegionIR.ACTIVE_INPUT),
                       message("second-context", MessageRole.DEVELOPER, PromptRegionIR.ACTIVE_DYNAMIC))
        second = replace(plain, messages=(*stable, window, *second_tail), request_instructions="second compact")
        second_expected = asyncio.run(legacy.acompact_native(second))
        second_wire = [(f"/v1/responses/{r.operation}", {**thaw_json(r.payload), **thaw_json(r.extra_body)}) for r in legacy_transport.requests]
        compact_wire, = [body for path, body in expected_wire if path.endswith("/compact")]
        from pal.llm.cache_wire import protocol_nodes
        compact_paths = [path for path, node in protocol_nodes(compact_wire) if "prompt_cache_breakpoint" in node]
        count_wire = expected_wire[0][1]
        assert any("prompt_cache_breakpoint" in node for _, node in protocol_nodes(count_wire))
        assert not any(item.get("type") == "configuration_update" for item in compact_wire["input"])
        assert "instructions" not in compact_wire and "max_output_tokens" not in compact_wire
        caplog.clear()
        if mode == "explicit":
            assert len(compact_paths) == 52 and compact_wire["prompt_cache_options"] == {"mode": "explicit", "ttl": "30m"}
            assert compact_paths[-1][1] == len(compact_wire["input"]) - 1
            assert ("input", 3, "content", 0) in compact_paths
            assert not any(path[1] == 62 for path in compact_paths)  # replay control is cleaned, not re-selected
        else:
            from pal.llm.prompt_cache import _cache_key
            from pal.llm.shapes.base import ShapeContext

            # The Python Compact transport predates native cache affinity.
            # Derive both keys from the independent generation policy, retaining
            # the original scope across replay. Leave count requests untouched.
            context = ShapeContext(WireShape.OPENAI_RESPONSE, ep.endpoint_id, ep.model_id)
            for request, operations in ((plain, expected_wire), (second, second_wire)):
                body, = [body for path, body in operations if path.endswith("/compact")]
                assert "prompt_cache_key" not in body and "prompt_cache_options" not in body
                body["prompt_cache_key"] = _cache_key(request, context)
        def forbidden(*args, **kwargs):
            pytest.fail("standalone native compact used Python encoding, worker, or frozen L materialization")
        native = plain
        if frozen:
            store = L1TurnStore((L1TurnIR("settled", settled, L1TurnState.SETTLED),), table_factory=native_turn_table_factory(native_module))
            selected = store.select_native_history("")
            assert selected is not None
            view = NativeProjectedMessages(stable, selected.batches, tail, forbidden)
            native = replace(plain, messages=view, native_history_projection=NativeHistoryProjection(len(stable), selected.batches, view))
        monkeypatch.setattr(OpenAIResponseCodec, "encode", forbidden)
        monkeypatch.setattr(invoker, "encode_compact_request", forbidden)
        monkeypatch.setattr(invoker, "invoke_operation", forbidden)
        monkeypatch.setattr(runtime, "_count_native_input_legacy", forbidden)
        monkeypatch.setattr(asyncio, "to_thread", forbidden)
        assert runtime._native_direct_for(ep, native)
        actual = asyncio.run(runtime.acompact_native(native, next_request=pending))
        assert seen == expected_wire
        records = [r.message for r in caplog.records if r.message.startswith("prompt_cache_usage operation=compact")]
        assert len(records) == 1 and f"markers={len(compact_paths)} " in records[0]
        assert actual[1:] == expected[1:]
        assert thaw_json(actual[0].payload) == thaw_json(expected[0].payload)
        if frozen:
            assert not selected.records[0].materialized and not view.materialized
        caplog.clear()
        seen.clear()
        native_window = replace(window, replay=actual[0])
        second_native = replace(second, messages=(*stable, native_window, *second_tail))
        if frozen:
            window_store = L1TurnStore((L1TurnIR("native-window", (native_window,), L1TurnState.SETTLED),),
                                       table_factory=native_turn_table_factory(native_module))
            window_selection = window_store.select_native_history("")
            assert window_selection is not None
            window_view = NativeProjectedMessages(stable, window_selection.batches, second_tail, forbidden)
            second_native = replace(second_native, messages=window_view,
                native_history_projection=NativeHistoryProjection(len(stable), window_selection.batches, window_view))
        second_actual = asyncio.run(runtime.acompact_native(second_native))
        assert seen == second_wire
        second_compact, = [body for path, body in second_wire if path.endswith("/compact")]
        second_paths = [path for path, node in protocol_nodes(second_compact) if "prompt_cache_breakpoint" in node]
        records = [r.message for r in caplog.records if r.message.startswith("prompt_cache_usage operation=compact")]
        assert len(records) == 1 and f"markers={len(second_paths)} " in records[0]
        assert second_actual[1:] == second_expected[1:]
        assert thaw_json(second_actual[0].payload) == thaw_json(second_expected[0].payload)
        if frozen:
            assert not window_selection.records[0].materialized and not window_view.materialized
        # The compact probe may report an operation attempt, but must not
        # overwrite resident generation's marker/cache snapshot.
        assert not invoker.prompt_cache.snapshot()["recent_attempts"]
    finally:
        runtime.close()
        legacy.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("policy", [
    {"lookup_limit": 1, "profile": "", "empty_scope": "pal:resident"},
    {"lookup_limit": 52, "profile": [], "empty_scope": "pal:resident"},
    {"lookup_limit": 4, "profile": "", "empty_scope": ""},
    {"lookup_limit": 4, "profile": ""},
])
def test_invalid_compact_marker_policy_refused_at_mount(native_module, policy):
    from pal.llm.native_model_service import NativeEndpointConfig, NativeModelMountError
    if not getattr(native_module, "MODEL_COMPACT_CACHE_MARKERS_ENABLED", False):
        pytest.skip("native standalone compact marker image required")
    host = NativeModelHost(native_module)
    try:
        with pytest.raises(NativeModelMountError):
            host.mount(NativeEndpointConfig("marker", "offline", "http://127.0.0.1:1/v1", "openai_response", "offline",
                options={"compact_cache_marker_policy": policy}))
    finally:
        host.close()


@pytest.mark.parametrize("poll", [False, True])
@pytest.mark.parametrize("malformed", [(), (-1,), (True,), ("52",), (52, 7)])
def test_invalid_compact_marker_receipt_closes_unsubmitted_stream(monkeypatch, poll, malformed):
    from pal.llm.native_model_service import NativeAuxKind
    from pal.llm.transport_contracts import LLMTransportError

    host = object.__new__(NativeModelHost)
    host.supports_compact_cache_markers = True
    calls = []
    class Binding:
        def prepare_aux(self, value):
            return 0, (7, 123, 9 if poll else -1, *malformed)
    monkeypatch.setattr(host, "_require", lambda: Binding())
    monkeypatch.setattr(host, "_request", lambda *args: ())
    monkeypatch.setattr(host, "close_poll", lambda stream: calls.append(("poll", stream)))
    monkeypatch.setattr(host, "close_stream", lambda stream: calls.append(("stream", stream)))
    request = LLMRequestIR((message("u", MessageRole.USER, PromptRegionIR.ACTIVE_INPUT),), (), GenerationPolicyIR(128))
    with pytest.raises(LLMTransportError, match="invalid native auxiliary wire receipt"):
        host.prepare_auxiliary("marker", request, kind=NativeAuxKind.COMPACT, target=100, timeout_ms=1000, poll=poll)
    assert calls == ([("poll", 7)] if poll else []) + [("stream", 7)]


def test_responses_compatibility_worker_detaches_native_history_on_owner(native_module):
    """An unported per-request feature must not transfer a table pin to a worker."""
    from pal.llm.contracts import LLMPreflightRequest
    from pal.shared import LLMPreflightStatus
    from tests.test_model_compaction_strategies import OperationTransport

    async def run():
        ep = endpoint("sol", "gpt-6.2-sol", transport="http", supports_streaming=False,
                      capabilities_blob={"prompt_cache": {"mode": "explicit"}})
        host = NativeModelHost(native_module)
        transport = OperationTransport()
        invoker = ShapeEndpointInvoker(transport=transport, native_model_host=host, native_model_auto=True,
                                       native_projection_bridge=NativeProjectionBridge(host, direct=True))
        runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("sol"), endpoint_invoker=invoker)
        try:
            old = message("old", MessageRole.USER, PromptRegionIR.SETTLED_HISTORY)
            store = L1TurnStore((L1TurnIR("settled", (old,), L1TurnState.SETTLED),),
                                table_factory=native_turn_table_factory(native_module))
            selected = store.select_native_history("")
            assert selected is not None
            active = replace(message("active", MessageRole.USER, PromptRegionIR.ACTIVE_INPUT),
                             metadata={"extension_policy": True})
            def projected():
                return selected.projected_left()
            for phase in ("preflight", "generate"):
                view = NativeProjectedMessages((), selected.batches, (active,), projected)
                request = LLMRequestIR(view, (), GenerationPolicyIR(512), logical_scope_id="pal:resident",
                                       native_history_projection=NativeHistoryProjection(0, selected.batches, view))
                assert not runtime._native_direct_for(ep, request)
                assert not view.materialized
                if phase == "preflight":
                    advice = await runtime.preflight(LLMPreflightRequest(request=request))
                    assert advice.status == LLMPreflightStatus.READY
                else:
                    outcome = await collect_generation(runtime.generate(request))
                    assert "handoff 47" in outcome.text
                assert view.materialized
            assert transport.requests
        finally:
            host.close()

    asyncio.run(run())
