"""Native history admission remains authoritative even if Python scanning is fenced."""
from __future__ import annotations

import asyncio
from dataclasses import replace

import pytest

from pal.core.runtime_config import RuntimeConfig
from pal.llm.contracts import LLMPreflightRequest, collect_generation
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import (
    GenerationPolicyIR, ImagePartIR, LLMMessageIR, LLMRequestIR, MessageRole,
    PromptRegionIR, ReasoningPartIR, TextPartIR, WireShape, ReplayEnvelope,
)
from pal.llm.native_model_invocation import NativeProjectionBridge, NativeRouteAdmission
from pal.llm.native_model_service import NativeModelHost
from pal.llm.native_settings import NativeRuntimeSettingsRepository
from pal.llm.runtime import EndpointResolver, LLMRuntime, LLMRequestPreparationError
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_model_settings import prepare_database
from tests.test_native_vision_projection import LocalImageProvider


@pytest.mark.parametrize("vision", [False, True])
def test_native_history_guard_without_python_message_scan(native_module, tmp_path, monkeypatch, vision):
    fixture = LocalImageProvider(WireShape.OPENAI_RESPONSE)
    host = NativeModelHost(native_module)
    monkeypatch.setenv("PAL_NATIVE_HISTORY_ADMISSION_FIXTURE", "synthetic-key")
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "settings.sqlite"))
    settings.set_active_llm_endpoint_id("source")
    source = endpoint("source", transport="http", base_url=fixture.url, supports_vision=vision,
                      credential_ref="PAL_NATIVE_HISTORY_ADMISSION_FIXTURE", supports_streaming=False)
    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=lambda _: pytest.fail("portable auth")),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(source,)), settings, endpoint_invoker=invoker,
                         config=RuntimeConfig(runtime_root=tmp_path))
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("hello"),), message_id="hello")
    request = LLMRequestIR((user,), (), GenerationPolicyIR(128))
    def fence(*args, **kwargs):
        pytest.fail("strict runtime entered Python compatibility route admission")

    try:
        monkeypatch.setattr(NativeRouteAdmission, "select", staticmethod(fence))
        monkeypatch.setattr(host, "prepare_replay_guard", fence)
        monkeypatch.setattr(host, "prepare_catalog_replay_guard", fence)
        monkeypatch.setattr(host, "compile_catalog_admission", fence)
        monkeypatch.setattr(host, "measure_budget", fence)
        monkeypatch.setattr(ShapeEndpointInvoker, "native_history_admission", fence)
        assert runtime.prepare_generation_plan(request) is None
        prepared = runtime._compile_request(source, request, count_native=False)
        assert prepared.estimated_input_tokens > 0
        annotated = replace(user, metadata={"new_owner_field": {"retained": "local"}})
        assert runtime._compile_request(source, replace(request, messages=(annotated,)),
                                       count_native=False).estimated_input_tokens == prepared.estimated_input_tokens
        image = replace(user, parts=(ImagePartIR("data:image/png;base64,AAEC"),))
        if vision:
            assert runtime._compile_request(source, replace(request, messages=(image,)), count_native=False).estimated_input_tokens > 0
        else:
            with pytest.raises(LLMRequestPreparationError, match="image input not supported"):
                runtime._compile_request(source, replace(request, messages=(image,)), count_native=False)

        wrong_replay = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("answer"),), message_id="wrong",
            replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "other", source.model_id,
                                  {"output": [{"id": "m", "type": "message", "role": "assistant",
                                               "content": [{"type": "output_text", "text": "answer"}]}]}))
        fabricated = replace(user, semantic_kind="reference",
                            metadata={"source_tool_call_id": "call", "source_tool_name": "fixture"})
        cases = [
            (replace(user, metadata={"preserve_replay_for_output_recovery": True}), "invalid private recovery replay"),
            (fabricated, "invalid authored context identity"),
            (wrong_replay, "history replay binding mismatch"),
            (LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("private"),), message_id="reason"), "unbound reasoning not supported"),
        ]
        for message, diagnostic in cases:
            # Disabling normal replay validation is not permission to send
            # an unsupported semantic history.
            with pytest.raises(LLMRequestPreparationError, match=diagnostic):
                runtime._compile_request(source, replace(request, messages=(message,)),
                                         check_replay=False, count_native=False)
        missing_tools = replace(request, policy=replace(request.policy, tool_choice="required"))
        with pytest.raises(LLMRequestPreparationError, match="required tool choice without definitions"):
            runtime._compile_request(source, missing_tools, count_native=False)
        instructed = replace(request, request_instructions="fixture instruction")
        if invoker.model_binding_policy(source, {}).wire_options.get("instructions"):
            runtime._compile_request(source, instructed, count_native=False)
        else:
            with pytest.raises(LLMRequestPreparationError, match="request-scoped instructions"):
                runtime._compile_request(source, instructed, count_native=False)
        assert not fixture.requests
        asyncio.run(runtime.preflight(LLMPreflightRequest(request)))
        assert not fixture.requests
        result = asyncio.run(collect_generation(runtime.generate(request)))
        assert result.response.text == "ok"
        assert len(fixture.requests) == 1
    finally:
        runtime.close()
        fixture.close()
