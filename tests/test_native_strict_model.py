"""The complete native image never falls through to provider Python."""
import asyncio
from dataclasses import replace

import pytest

from pal.llm.contracts import LLMPreflightRequest, collect_generation
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import GenerationPolicyIR, LLMFinishReason, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR, WireShape
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeModelError, NativeModelHost, SubmissionExtent
from pal.llm.runtime import EndpointResolver, LLMRequestPreparationError, LLMRuntime
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import Settings, endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_vision_projection import LocalImageProvider


def test_complete_native_profile_is_required(tmp_path):
    from pal.core.native_profile import select_native_profile
    from tests.test_native_profile import module
    base = module()
    assert not select_native_profile(base, tmp_path, {}).model_required
    complete = module(MODEL_API_KEY_ACCESS_ENABLED=1, MODEL_SUBSCRIPTION_ACCESS_ENABLED=1,
                      MODEL_SECRET_STORE_ENABLED=1, MODEL_VISION_PROJECTION_ENABLED=1)
    assert select_native_profile(complete, tmp_path, {}).model_required


def test_native_only_generation_compiles_then_admits_or_explicitly_refuses(native_module, monkeypatch, tmp_path):
    fixture = LocalImageProvider(WireShape.OPENAI_RESPONSE)
    host = NativeModelHost(native_module)
    monkeypatch.setenv("PAL_STRICT_NATIVE_FIXTURE", "synthetic-key")

    def forbidden(*_, **__):
        pytest.fail("complete native profile cannot enter the portable provider path")

    host.configure_secrets(tmp_path)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    spec = endpoint("strict", "vision", transport="http", base_url=fixture.url,
                    credential_ref="PAL_STRICT_NATIVE_FIXTURE", supports_streaming=False)

    class Repository:
        def list_enabled(self):
            return [spec]

    runtime = LLMRuntime(endpoint_resolver=EndpointResolver(repository=Repository()), settings_repository=Settings(active="strict"),
        endpoint_invoker=invoker)
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("fixture"),)),), (),
        GenerationPolicyIR(128, thinking_selection="lowest_supported"))
    try:
        monkeypatch.setattr(runtime, "_portable_worker_request", forbidden)
        monkeypatch.setattr(invoker.transport, "frames", forbidden)
        from pal.llm.shapes.openai_response import OpenAIResponseCodec
        monkeypatch.setattr(OpenAIResponseCodec, "encode", forbidden)
        assert runtime.prepare_generation_plan(request) is None
        # The authored policy isn't admitted until the native policy
        # compiler chooses its configured effort. No compatibility worker.
        assert not invoker.native_direct_for(spec, request)
        good = asyncio.run(collect_generation(runtime.generate(request)))
        assert good.response.text == "ok"
        assert len(fixture.requests) == 1
        assert fixture.headers[0]["Authorization"] == "Bearer synthetic-key"
        authored = LLMMessageIR(MessageRole.USER, (TextPartIR("tool reference"),), message_id="tool-context:call:0",
            semantic_kind="reference", metadata={"source_tool_call_id": "call", "source_tool_name": "tool",
                "pal_effort_update": {"untrusted": True}, "committed_items": ["satellite"], "continuity_part_index": 0,
                "other_plugin_data": {"safe": True}})
        from json import dumps
        context_reply = asyncio.run(collect_generation(runtime.generate(replace(request, messages=(*request.messages, authored)))))
        assert context_reply.response.text == "ok"
        body = dumps(fixture.requests[-1])
        assert "tool reference" in body and "other_plugin_data" not in body and "pal_effort_update" not in body
        assert authored.metadata["continuity_part_index"] == 0
        malformed = replace(authored, message_id="tool-context:other:0")
        mismatch = asyncio.run(collect_generation(runtime.generate(replace(request, messages=(malformed,)))))
        assert mismatch.response.finish_reason is LLMFinishReason.ERROR
        bad = replace(request, metadata={"unported_provider_feature": True})
        refused = asyncio.run(collect_generation(runtime.generate(bad)))
        assert refused.response.finish_reason is LLMFinishReason.ERROR
        assert len(fixture.requests) == 2
        with pytest.raises(LLMRequestPreparationError, match="native-only"):
            asyncio.run(runtime.preflight(LLMPreflightRequest(bad)))
        with pytest.raises(NativeModelError) as error:
            invoker.encode_request(spec, request)
        assert error.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
    finally:
        runtime.close()
        fixture.close()
