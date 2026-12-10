"""Exact source ownership comes from a real native model preparation/acceptance."""
from dataclasses import replace
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import threading

import pytest

from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import (LLMRequestIR, LLMMessageIR, GenerationPolicyIR, MessageRole,
                        PromptRegionIR, TextPartIR, NativeRightMessages, ThinkingLevel, WireShape)
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeModelHost
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext
from pal.llm.transport import DirectEndpointTransport
from pal.shared.tool_protocol import ToolDefinitionIR
from tests.test_model_switch import Settings, endpoint
from pal.llm.runtime import EndpointResolver, LLMRuntime
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_output_recovery import response_for
from tests.test_native_response_markers import message


@pytest.mark.parametrize("shape", [WireShape.OPENAI_RESPONSE, WireShape.OPENAI_COMPLETION])
@pytest.mark.parametrize("unsafe_scope", [False, True])
@pytest.mark.parametrize("use_runtime", [False, True])
def test_native_anchor_source_owns_original_prefix_and_later_read(native_module, tmp_path, monkeypatch, shape, unsafe_scope, use_runtime):
    sent = []
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            sent.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            cached = 20000 if len(sent) > 1 else 0
            value = response_for(shape, "ok", False, len(sent))
            if shape is WireShape.OPENAI_RESPONSE:
                value["usage"] = {"input_tokens": 20010, "output_tokens": 5, "input_tokens_details": {"cached_tokens": cached}}
            else:
                value["usage"] = {"prompt_tokens": 20010, "completion_tokens": 5, "prompt_tokens_details": {"cached_tokens": cached}}
            raw = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    monkeypatch.setenv("SHARED_TEST_KEY", "synthetic")
    # GPT-6.2 Responses does not admit off; the generic Completion fixture
    # retains its existing off policy. Anchor behavior must not depend on
    # a request that would be rejected by the selected model strategy.
    level = ThinkingLevel.LOW if shape is WireShape.OPENAI_RESPONSE else ThinkingLevel.OFF
    spec = endpoint("anchor", "gpt-6.2-sol", provider="openai", wire_shape=shape.value, transport="http",
                    supports_streaming=False, thinking_levels_blob=[level.value], default_thinking_level=level.value,
                    capabilities_blob={"prompt_cache": {"mode": "explicit"}})
    prepare = host.prepare_endpoint_plan
    monkeypatch.setattr(host, "prepare_endpoint_plan", lambda value: prepare(
        replace(value, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
    def forbidden(*_, **__):
        pytest.fail("strict native anchor source must not retain or construct Python history")
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
                                   native_model_host=host, native_model_required=True, native_model_auto=True,
                                   native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = (LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings("anchor"), endpoint_invoker=invoker)
               if use_runtime else None)

    def generate(req):
        if runtime is not None:
            return runtime._generate_response(req).response.text
        return invoker.invoke(spec, req)[0].text

    original = host.generate
    def observe(*args, **kwargs):
        value = original(*args, **kwargs)
        seen.append(value.markers)
        return value
    monkeypatch.setattr(host, "generate", observe)
    monkeypatch.setattr(invoker.prompt_cache, "_retain_anchor_evidence_locked", forbidden)
    messages = [message("system", MessageRole.SYSTEM, "stable", PromptRegionIR.STABLE_SYSTEM)]
    if unsafe_scope:
        messages.append(LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("expired local instruction"),), message_id="context",
            semantic_kind="pal_prompt_context", prompt_region=PromptRegionIR.SETTLED_HISTORY,
            metadata={"pal_authored": True, "scope_turn_id": "old"}))
    messages.extend((message("left", MessageRole.USER, "question", PromptRegionIR.SETTLED_HISTORY),
                     message("answer", MessageRole.ASSISTANT, "answer", PromptRegionIR.SETTLED_HISTORY),
                     message("active", MessageRole.USER, "new question", PromptRegionIR.ACTIVE_INPUT),
                     message("after", MessageRole.DEVELOPER, "dynamic trailing", PromptRegionIR.ACTIVE_DYNAMIC)))
    request = LLMRequestIR(tuple(messages), (ToolDefinitionIR("fixture", "fixture", {"type": "object"}),),
                           GenerationPolicyIR(128, thinking_level=level), logical_scope_id="pal:resident",
                           metadata={"turn_id": "first", "continuity_id": "original", "preferred_endpoint_id": "anchor"})
    ctx = ShapeContext(shape, "anchor", spec.model_id, provider_id=spec.provider, base_url=spec.base_url,
                       capabilities=spec.capabilities_blob)
    oracle = PromptCacheCoordinator()
    raw = codec_for_shape(shape).encode(request, ctx)
    oracle.prepare_attempt(request, ctx, raw, "oracle")
    expected = oracle.eligible_anchor_request(logical_scope_id="pal:resident", endpoint_id="anchor")
    try:
        assert generate(request) == "ok"
        point = max((p for p in seen[0].points if p.closed_anchor), key=lambda p: p.message_position)
        with monkeypatch.context() as scoped:
            for name in ("compose_history_ranges", "read_compact_input", "compact_conversation_ids"):
                scoped.setattr(native_module, name, forbidden)
            selected = invoker.prompt_cache.eligible_anchor_request(endpoint_id="anchor")
        assert selected["anchor_message_id"] == point.message_id == expected["anchor_message_id"]
        source = selected["request"]
        assert isinstance(source.messages, NativeRightMessages) and not source.messages.materialized
        assert source.message_ids() == request.message_ids()[:point.message_position + 1]
        assert source.metadata["continuity_id"] == "original" and source.native_tools is not None
        assert selected["compact_scope_safe"] is not unsafe_scope
        assert not selected["read_confirmed"] and not invoker.prompt_cache.confirmed_anchor_request(endpoint_id="anchor")
        assert not invoker.prompt_cache._anchor_evidence
        # Memory's existing suffix composer consumes the same owner pins,
        # including the exact closed anchor cut, without reading source bodies.
        if not unsafe_scope:
            from pal.llm.history_projection import HistoryProjection
            from pal.llm.ir import NativeHistoryRange
            from pal.memory.native_turn_storage import native_turn_table_factory
            from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
            extra = message("extra-left", MessageRole.USER, "accepted suffix", PromptRegionIR.SETTLED_HISTORY)
            turn = L1TurnIR("suffix", (extra,), L1TurnState.SETTLED)
            store = L1TurnStore((turn,), table_factory=native_turn_table_factory(native_module))
            batch = store.native_projection_batch(turn)
            assert batch is not None and batch.compose_ranges is not None
            out = HistoryProjection._attach_native_suffix(source, [(NativeHistoryRange(batch, 0, 1, PromptRegionIR.ACTIVE_DYNAMIC), forbidden)], ())
            assert out is not None and isinstance(out.messages, NativeRightMessages)
            assert out.message_ids() == (*source.message_ids(), "extra-left")
            assert not out.messages.materialized and not source.messages.materialized
        # Transient history carries a different body but may never replace the source.
        side = replace(request, messages=(*request.messages[:-2], message("side", MessageRole.USER, "side", PromptRegionIR.ACTIVE_INPUT)),
                       metadata={**request.metadata, "turn_id": "side", "transient_history": True})
        assert generate(side) == "ok"
        assert invoker.prompt_cache.eligible_anchor_request(endpoint_id="anchor")["request"].message_ids() == source.message_ids()
        assert not invoker.prompt_cache.confirmed_anchor_request(endpoint_id="anchor")
        # A different physical round with the identical anchor and actual provider
        # read evidence can confirm, but it must not replace the original writer.
        later = replace(request, metadata={**request.metadata, "turn_id": "later", "continuity_id": "changed"})
        assert generate(later) == "ok"
        confirmed = invoker.prompt_cache.confirmed_anchor_request(endpoint_id="anchor")
        assert confirmed["request"].metadata["continuity_id"] == "original"
        with monkeypatch.context() as scoped:
            for name in ("compose_history_ranges", "read_compact_input", "compact_conversation_ids"):
                scoped.setattr(native_module, name, forbidden)
            assert confirmed["request"].conversation_message_ids() == source.conversation_message_ids()
            assert not source.messages.materialized and not confirmed["request"].messages.materialized
            # Explicit diagnostic reads use the same retained compiler too.
            assert tuple(message.message_id for message in source.messages) == source.message_ids()
        # Endpoint retirement invalidates the local source without a provider call.
        host.retain_endpoints(())
        assert not invoker.prompt_cache.eligible_anchor_request(endpoint_id="anchor")
        assert len(sent) == 3
    finally:
        if runtime is not None:
            runtime.close()
        else:
            invoker.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
