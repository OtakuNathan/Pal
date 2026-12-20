"""Cold endpoint facts and native shape images determine generation wire policy."""
from __future__ import annotations

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.decode_contracts import ShapeDecodeError
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR, ThinkingLevel, WireShape
from pal.llm.native_model_invocation import NativeRouteAdmission, NativeRouteReason, _admit, _native_config
from pal.llm.native_model_service import NativeFailure, NativeModelError, NativeModelHost, SubmissionExtent
from pal.llm.shapes import codec_for_shape
from pal.llm.transport import DirectEndpointTransport
from pal.shared.tool_protocol import ToolDefinitionIR
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("shape,model,level,capabilities,budget,choice", [
    (WireShape.OPENAI_RESPONSE, "gpt-6-sol", ThinkingLevel.OFF, {"sampling_policy": "requires_no_reasoning"}, None, "auto"),
    (WireShape.OPENAI_RESPONSE, "openai/gpt-6.2-sol", ThinkingLevel.HIGH, {"sampling_policy": "unsupported"}, None, "auto"),
    (WireShape.OPENAI_RESPONSE, "gpt-6.2-sol", ThinkingLevel.HIGH, {"sampling_policy": "supported"}, None, "auto"),
    (WireShape.OPENAI_COMPLETION, "local-model", ThinkingLevel.HIGH, {}, None, "auto"),
    (WireShape.OPENAI_COMPLETION, "local-model", ThinkingLevel.OFF, {"sampling_policy": "requires_no_reasoning"}, None, "auto"),
    (WireShape.OPENAI_COMPLETION, "local-model", ThinkingLevel.HIGH, {"sampling_policy": "requires_no_reasoning"}, None, "auto"),
    (WireShape.OPENAI_COMPLETION, "local-model", None, {"sampling_policy": "unsupported"}, None, "omit"),
    (WireShape.OPENAI_COMPLETION, "local-model", ThinkingLevel.HIGH, {"sampling_policy": "supported"}, None, "auto"),
    (WireShape.OPENAI_COMPLETION, "gpt-6.2-sol", ThinkingLevel.HIGH, {"sampling_policy": "unsupported"}, None, "auto"),
    (WireShape.ANTHROPIC_MESSAGES, "local-model", ThinkingLevel.HIGH, {}, None, "required"),
    (WireShape.ANTHROPIC_MESSAGES, "local-model", ThinkingLevel.HIGH, {"supports_temperature": True}, 1024, "auto"),
    (WireShape.ANTHROPIC_MESSAGES, "local-model", ThinkingLevel.OFF, {"supports_temperature": False}, None, "auto"),
    (WireShape.ANTHROPIC_MESSAGES, "ANTHROPIC/Claude-Opus-5.5-20261201", ThinkingLevel.HIGH, {"supports_temperature": True, "strategy_options": {"always_adaptive": True}}, None, "required"),
    (WireShape.GEMINI_INTERACTIONS, "local-model", ThinkingLevel.HIGH, {"continuation_mode": "full"}, None, "required"),
    (WireShape.GEMINI_INTERACTIONS, "local-model", ThinkingLevel.HIGH, {"continuation_mode": "full", "supports_temperature": True}, None, "auto"),
    (WireShape.GEMINI_INTERACTIONS, "local-model", ThinkingLevel.OFF, {"continuation_mode": "full", "unsupported_request_parameters": ["temperature"]}, None, "auto"),
])
def test_native_shape_policy_wire_parity(native_module, shape, model, level, capabilities, budget, choice):
    if native_module.__dict__.get("MODEL_SHAPE_POLICY_ENABLED") != 1:
        pytest.skip("shape policy image required")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            body = b'{"error":{"message":"intentional offline response"}}'
            self.send_response(400)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    transport = DirectEndpointTransport(credential_resolver=lambda _: "offline")
    try:
        spec = endpoint("shape-policy", model, provider="test", transport="http", wire_shape=shape.value,
                        base_url=f"http://127.0.0.1:{server.server_port}/v1",
                        capabilities_blob=capabilities, thinking_levels_blob=["off", "high"],
                        default_thinking_level="high", supports_response_continuation=False)
        binding = transport.bind(spec)
        request = LLMRequestIR(
            (LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="u"),),
            (ToolDefinitionIR("demo", "example", {"type": "object"}),),
            GenerationPolicyIR(2048, .2, level, thinking_budget_tokens=budget, tool_choice=choice),
        )
        if shape != WireShape.OPENAI_RESPONSE:
            assert NativeRouteAdmission.select(binding, request) != NativeRouteReason.DIRECT
        assert NativeRouteAdmission.select(binding, request, shape_policy=True, gemini_evidence=True) == NativeRouteReason.DIRECT
        _, native_request, proof = _admit(binding, request, None, stream=False, chain=False, split=True,
                                          root_instructions=True, shape_policy=True)
        assert proof is None
        expected = codec_for_shape(shape).encode(request, binding.context).payload
        receipt = host.generate(spec.endpoint_id, native_request, "result", stream=False, timeout_ms=5000,
                                config=_native_config(host, binding, request))
        try:
            terminal = None
            for _ in range(20):
                value = host.next(receipt.stream_id)
                if isinstance(value, NativeFailure):
                    terminal = value
                    break
            assert terminal is not None
            assert seen == [expected]
        finally:
            host.close_stream(receipt.stream_id)
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_always_adaptive_model_refusal_never_submits(native_module):
    if native_module.__dict__.get("MODEL_SHAPE_POLICY_ENABLED") != 1:
        pytest.skip("shape policy image required")
    host = NativeModelHost(native_module)
    transport = DirectEndpointTransport(credential_resolver=lambda _: "offline")
    try:
        spec = endpoint("shape-policy", "claude-opus-5-5", provider="test", transport="http",
                        wire_shape=WireShape.ANTHROPIC_MESSAGES.value, base_url="http://127.0.0.1:1/v1",
                        capabilities_blob={"strategy_options": {"always_adaptive": True}}, thinking_levels_blob=["high"], default_thinking_level="high",
                        supports_response_continuation=False)
        binding = transport.bind(spec)
        for level, budget in ((ThinkingLevel.OFF, None), (ThinkingLevel.HIGH, 1024)):
            request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="u"),), (),
                                   GenerationPolicyIR(2048, .2, level, thinking_budget_tokens=budget))
            with pytest.raises(ShapeDecodeError):
                codec_for_shape(WireShape.ANTHROPIC_MESSAGES).encode(request, binding.context)
            with pytest.raises(NativeModelError) as caught:
                host.generate(spec.endpoint_id, request, "result", stream=False, timeout_ms=1000,
                              config=_native_config(host, binding, request))
            assert caught.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
    finally:
        host.close()


@pytest.mark.parametrize("shape,model,capabilities", [
    (WireShape.GEMINI_INTERACTIONS, "local-model", {"continuation_mode": "full"}),
    (WireShape.OPENAI_COMPLETION, "gpt-6.2-sol", {}),
])
def test_older_shape_images_do_not_claim_unported_policy(shape, model, capabilities):
    transport = DirectEndpointTransport(credential_resolver=lambda _: "offline")
    spec = endpoint("shape-policy", model, provider="test", transport="http", wire_shape=shape.value,
                    base_url="http://127.0.0.1:1/v1", capabilities_blob=capabilities,
                    thinking_levels_blob=["off"], default_thinking_level="off",
                    supports_response_continuation=False)
    binding = transport.bind(spec)
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="u"),), (),
                           GenerationPolicyIR(128, .2, ThinkingLevel.OFF))
    assert NativeRouteAdmission.select(binding, request) is NativeRouteReason.EXTENSION
    if shape is WireShape.GEMINI_INTERACTIONS:
        assert NativeRouteAdmission.select(binding, request, shape_policy=True) is NativeRouteReason.WIRE_POLICY
    assert NativeRouteAdmission.select(binding, request, shape_policy=True, gemini_evidence=True) is NativeRouteReason.DIRECT
