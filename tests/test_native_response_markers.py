"""Native Responses marker wire compilation; the portable planner is the oracle."""
from __future__ import annotations

from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.cache_capabilities import explicit_lookup_limit
from pal.llm import cache_wire
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, PromptRegionIR, ReplayEnvelope, TextPartIR, ThinkingLevel, WireShape
from pal.llm.native_model_invocation import _native_config
from pal.llm.native_model_service import NativeFailure, NativeModelHost
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.shapes import codec_for_shape
from pal.llm.transport import DirectEndpointTransport
from pal.shared.json_values import thaw_json
from pal.shared.tool_protocol import ToolCallIR, ToolDefinitionIR, ToolResultIR
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def message(identity, role, text, region, *, metadata=None):
    return LLMMessageIR(role, (TextPartIR(text),), message_id=identity, prompt_region=region,
                        metadata=metadata or {})


def marker_messages():
    settled = PromptRegionIR.SETTLED_HISTORY
    messages = [message("s", MessageRole.SYSTEM, 'root "escaped }"', PromptRegionIR.STABLE_SYSTEM),
                message("d", MessageRole.DEVELOPER, "stable developer", PromptRegionIR.STABLE_SYSTEM)]
    messages.extend(message(f"u{i}", MessageRole.USER, f"retained {i} \\ }} 中文", settled) for i in range(65))
    # The continuity target is a fixed marker independent of the tail count.
    messages.append(message("continuity", MessageRole.USER, "continuity", settled,
                            metadata={"continuity_part_index": 0}))
    call = ToolCallIR("call", "demo", {"prompt_cache_breakpoint": {"user": True}})
    messages.append(LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("calling"), call), message_id="call-message",
                                 prompt_region=settled))
    messages.append(LLMMessageIR(MessageRole.TOOL, (ToolResultIR("call", "demo", "} result"),), message_id="result",
                                 prompt_region=settled))
    messages.append(message("active", MessageRole.USER, "active input", PromptRegionIR.ACTIVE_INPUT))
    messages.append(message("history", MessageRole.USER, "active history", PromptRegionIR.ACTIVE_HISTORY))
    messages.append(message("dynamic", MessageRole.DEVELOPER, "dynamic suffix", PromptRegionIR.ACTIVE_DYNAMIC))
    messages.append(message("after", MessageRole.USER, "never selected", PromptRegionIR.ACTIVE_HISTORY))
    return tuple(messages)


@pytest.mark.parametrize("mode,gateway,limited", [("explicit", False, False), ("explicit", False, True),
                                                  ("explicit", True, False), ("hybrid", False, False), ("hybrid", True, False)])
@pytest.mark.parametrize("split", [0, 3, 35, 70])
@pytest.mark.parametrize("window", [None, "preserve", "replace"])
def test_responses_marker_wire_parity(native_module, monkeypatch, mode, gateway, limited, split, window):
    if native_module.__dict__.get("MODEL_RESPONSE_MARKER_WIRE_ENABLED") != 1:
        pytest.skip("native Responses marker image required")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            body = b'{"error":{"message":"offline fixture"}}'
            self.send_response(400)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    local_url = f"http://127.0.0.1:{server.server_port}/v1"
    provider = "openrouter" if gateway else "openai"
    model = "openai/gpt-6-astra" if gateway else "gpt-6.2-sol"
    base_url = local_url if limited else ("https://openrouter.ai/api/v1" if gateway else "https://api.openai.com/v1")
    spec = endpoint("marker", model, provider=provider, transport="http", wire_shape="openai_response", base_url=base_url,
                    capabilities_blob={"prompt_cache": {"mode": mode}}, thinking_levels_blob=["high"],
                    default_thinking_level="high", supports_response_continuation=False)
    binding = DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(spec)
    host = NativeModelHost(native_module)
    try:
        schema = {"type": "object", "properties": {"x": {"type": "number", "enum": [-0.0, 1e-5, 1e-4, 1e15, 1e16, 1e20, 1.2345678901234567]}}}
        request = LLMRequestIR(marker_messages(), (ToolDefinitionIR("demo", "fixture", schema),),
                               GenerationPolicyIR(128, thinking_level=ThinkingLevel.HIGH), logical_scope_id='scope:中文"',
                               request_instructions="temporary root guidance")
        if window:
            from pal.llm.compaction import native_origin
            covered = codec_for_shape(WireShape.OPENAI_RESPONSE).encode(replace(request, messages=request.messages[:2]), binding.context).payload["input"]
            output = ([*covered] if window == "preserve" else []) + [{"type": "compaction", "encrypted_content": "opaque"}]
            compact = LLMMessageIR(MessageRole.ASSISTANT, (), message_id="native-window", semantic_kind="conversation_continuity",
                                   prompt_region=PromptRegionIR.SETTLED_HISTORY, metadata={"continuity_part_index": 0},
                                   replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, spec.endpoint_id, model,
                                    {"_pal_compaction": {"version": 1, "origin": native_origin(spec), "covered_prefix": covered}, "output": output}))
            remaining = tuple(replace(m, metadata={}) if m.message_id == "continuity" else m for m in request.messages[2:])
            request = replace(request, messages=(*request.messages[:2], compact, *remaining))
            if split >= 3:
                split += 1
        prepare = host.prepare_endpoint_plan
        limit = explicit_lookup_limit(binding.context) if mode == "explicit" else 2

        def local_plan(config):
            return prepare(replace(config, base_url=local_url, options={**config.options,
                "cache_affinity": {"kind": "key_session" if gateway else "key", "profile": ""},
                "cache_marker_policy": {"mode": mode, "gateway": gateway, "lookup_limit": limit}}))

        monkeypatch.setattr(host, "prepare_endpoint_plan", local_plan)
        # This fixture exercises the lower native wire contract explicitly;
        # ordinary direct route negotiation stays separate from this proof.
        config = _native_config(host, binding, replace(request, metadata={"cache_policy_selection": {"enabled": False}}))
        host.mount(config)
        coordinator = PromptCacheCoordinator()
        token = None
        if split >= 35:
            from pal.memory.native_turn_storage import native_turn_table_factory
            from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
            closed = L1TurnIR("settled", request.messages[2:split], L1TurnState.SETTLED)
            store = L1TurnStore((closed,), table_factory=native_turn_table_factory(native_module))
            selected = store.select_native_history("")
            assert selected is not None and selected.batches[0].message_ids == tuple(m.message_id for m in request.messages[2:split])
            token = host.synchronize_left(spec.endpoint_id, request.logical_scope_id, request.messages[:2], selected.batches)
            assert not selected.records[0].materialized
        elif split:
            token = host.prepare_left(spec.endpoint_id, request.logical_scope_id, request.messages[:split])
        replace_continuity = split >= 70 and mode == "explicit" and window is None
        for index in range(3 if replace_continuity else 2):
            current = request
            if index == 1:
                # New active-history candidate before the dynamic cut. The
                # frozen prefix retains its exact pins while the chase tail
                # moves the selected marker set.
                extra = message("new-history", MessageRole.USER, "new active history", PromptRegionIR.ACTIVE_HISTORY)
                current = replace(request, messages=(*request.messages[:-2], extra, *request.messages[-2:]))
            elif index == 2:
                revised = tuple(replace(m, metadata={"continuity_part_index": 1}) if m.message_id == "continuity" else m for m in request.messages)
                current = replace(request, messages=revised)
                store.replace(replace(closed, revision=1, messages=revised[2:split]))
                updated = store.select_native_history("")
                assert updated is not None and not updated.records[0].materialized
                next_token = host.synchronize_left(spec.endpoint_id, request.logical_scope_id, request.messages[:2], updated.batches, base=token)
                assert next_token != token
                token = next_token
            raw = codec_for_shape(WireShape.OPENAI_RESPONSE).encode(current, binding.context)
            plan = coordinator.plan(current, binding.context, raw)
            encoded = coordinator.inject(raw, plan)
            expected = {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}
            assert len(encoded.applied_cache_breakpoint_message_ids) <= limit
            if mode == "explicit":
                fixed = "native-window" if window == "preserve" else "u0" if window or index == 2 else "continuity"
                assert fixed in encoded.applied_cache_breakpoint_message_ids
            assert "dynamic" not in encoded.applied_cache_breakpoint_message_ids and "after" not in encoded.applied_cache_breakpoint_message_ids
            right = replace(current, messages=current.messages[split:]) if split else current
            receipt = host.generate(spec.endpoint_id, right, f"result-{index}", stream=False, timeout_ms=3000,
                                    left=token, expected_wire=expected, config=config)
            if getattr(native_module, "MODEL_RESPONSE_MARKER_EVIDENCE_ENABLED", False):
                evidence = receipt.markers
                assert evidence is not None and evidence.mode.name.lower() == mode
                assert evidence.gateway == gateway and evidence.lookup_limit == limit
                assert evidence.cache_key == plan.cache_key
                assert evidence.estimated_prefix_tokens == plan.estimated_prefix_tokens
                assert plan.reminder is not None
                assert evidence.estimated_context_tokens == plan.reminder.estimated_context_tokens
                assert evidence.instructions_are_suffix == raw.instructions_are_suffix
                assert len(evidence.points) == len(plan.breakpoints)
                assert plan.prepared_encoded is not None
                for point, portable in zip(evidence.points, plan.breakpoints, strict=True):
                    boundary = cache_wire.boundary_at(plan.prepared_encoded, portable.message_id, portable.path)
                    assert boundary is not None
                    assert (point.label.name.lower(), point.path, point.message_id, point.prefix_tokens, point.fingerprint) == (
                        portable.label, portable.path, portable.message_id, portable.prefix_tokens, boundary.fingerprint)
                    assert point.message_position == current.message_ids().index(point.message_id)
                    assert point.closed_anchor == (current.messages[point.message_position].role not in {MessageRole.SYSTEM, MessageRole.DEVELOPER})
            try:
                for _ in range(20):
                    value = host.next(receipt.stream_id)
                    if isinstance(value, NativeFailure):
                        break
                else:
                    pytest.fail("offline HTTP did not join")
                assert seen[-1] == expected
            finally:
                host.close_stream(receipt.stream_id)
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("policy", [{"mode": "other", "gateway": False, "lookup_limit": 4},
                                    {"mode": "explicit", "gateway": False, "lookup_limit": 1},
                                    {"mode": "hybrid", "gateway": False, "lookup_limit": 4},
                                    {"mode": "explicit", "gateway": "false", "lookup_limit": 4}])
def test_invalid_marker_configuration_refused_at_mount(native_module, policy):
    from pal.llm.native_model_service import NativeEndpointConfig, NativeModelMountError
    if native_module.__dict__.get("MODEL_RESPONSE_MARKER_WIRE_ENABLED") != 1:
        pytest.skip("native Responses marker image required")
    host = NativeModelHost(native_module)
    try:
        with pytest.raises(NativeModelMountError):
            host.mount(NativeEndpointConfig("marker", "offline", "http://127.0.0.1:1/v1", "openai_response", "offline",
                options={"cache_affinity": {"kind": "key", "profile": ""}, "cache_marker_policy": policy}))
    finally:
        host.close()


def test_marker_policy_requires_matching_affinity_before_submission(native_module):
    from pal.llm.native_model_service import NativeEndpointConfig, NativeModelError, SubmissionExtent
    if native_module.__dict__.get("MODEL_RESPONSE_MARKER_WIRE_ENABLED") != 1:
        pytest.skip("native Responses marker image required")
    host = NativeModelHost(native_module)
    try:
        config = NativeEndpointConfig("marker", "offline", "http://127.0.0.1:1/v1", "openai_response", "offline",
            options={"cache_affinity": {"kind": "key", "profile": ""},
                     "cache_marker_policy": {"mode": "explicit", "gateway": True, "lookup_limit": 4}})
        request = LLMRequestIR((message("u", MessageRole.USER, "hello", PromptRegionIR.ACTIVE_INPUT),), (), GenerationPolicyIR(128))
        with pytest.raises(NativeModelError) as refused:
            host.generate("marker", request, "result", stream=False, timeout_ms=1000, config=config)
        assert refused.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
    finally:
        host.close()


@pytest.mark.parametrize('poll', [False, True])
@pytest.mark.parametrize('cleanup_fails', [False, True])
def test_invalid_marker_receipt_closes_unsubmitted_stream(monkeypatch, poll, cleanup_fails):
    from pal.llm.transport_contracts import LLMTransportError

    calls = []
    host = object.__new__(NativeModelHost)

    class InvalidReceiptBinding:
        def generate(self, value):
            return 0, (7, 123, 9 if poll else -1, ('invalid',))

    def close_poll(number):
        calls.append(('poll', number))
        if cleanup_fails:
            raise LLMTransportError('poll close refused')

    def close_stream(number):
        calls.append(('stream', number))
        if cleanup_fails:
            raise LLMTransportError('stream close refused')

    monkeypatch.setattr(host, '_require', lambda: InvalidReceiptBinding())
    monkeypatch.setattr(host, '_request', lambda *args: ())
    monkeypatch.setattr(host, 'close_poll', close_poll)
    monkeypatch.setattr(host, 'close_stream', close_stream)
    request = LLMRequestIR((message('u', MessageRole.USER, 'hello', PromptRegionIR.ACTIVE_INPUT),), (), GenerationPolicyIR(128))
    with pytest.raises(LLMTransportError, match='invalid native cache marker evidence') as refused:
        host.generate('marker', request, 'result', stream=False, timeout_ms=1000, poll=poll)
    assert calls == ([('poll', 7)] if poll else []) + [('stream', 7)]
    assert len(getattr(refused.value, '__notes__', ())) == (len(calls) if cleanup_fails else 0)
