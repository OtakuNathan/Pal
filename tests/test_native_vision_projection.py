"""Native user image projection parity for all independently loaded shapes."""
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.ir import GenerationPolicyIR, ImagePartIR, LLMMessageIR, LLMRequestIR, MessageRole, PromptRegionIR, TextPartIR, WireShape
from pal.llm.native_model_invocation import NativeProjectionBridge, NativeRouteAdmission, NativeRouteReason
from pal.llm.native_model_service import NativeComplete, NativeEndpointConfig, NativeFailure, NativeModelError, NativeModelHost, SubmissionExtent
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext
from pal.llm.transport import DirectEndpointTransport
from pal.shared.json_values import thaw_json
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def image_request():
    return LLMRequestIR((
        LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("stable"),), prompt_region=PromptRegionIR.STABLE_SYSTEM),
        LLMMessageIR(MessageRole.USER, (TextPartIR("first"), ImagePartIR("data:image/png;base64,AAEC"),
                                        ImagePartIR("https://fixture.invalid/path/photo.PNG?x=1")),
                     prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.USER, (ImagePartIR("data:image/jpeg;base64,YWJj", "image/webp"),
                                        TextPartIR("second"), ImagePartIR("data:image/svg+xml,%3Csvg%3E中%25%ZZ"),
                                        ImagePartIR("https://fixture.invalid/path/opaque")),
                     prompt_region=PromptRegionIR.ACTIVE_INPUT),
    ), (), GenerationPolicyIR(128), logical_scope_id="vision-scope")


class LocalImageProvider:
    def __init__(self, shape, *, omit_usage=False):
        self.requests = []
        self.headers = []
        fixture = self
        if shape is WireShape.OPENAI_RESPONSE:
            response = {"id": "fixture", "model": "vision", "status": "completed",
                        "output": [{"type": "message", "role": "assistant", "content": [{"type": "output_text", "text": "ok"}]}],
                        "usage": {"input_tokens": 12, "output_tokens": 1}}
        elif shape is WireShape.OPENAI_COMPLETION:
            response = {"id": "fixture", "model": "vision", "choices": [{"message": {"role": "assistant", "content": "ok"},
                                                                            "finish_reason": "stop"}],
                        "usage": {"prompt_tokens": 12, "completion_tokens": 1}}
        elif shape is WireShape.ANTHROPIC_MESSAGES:
            response = {"id": "fixture", "model": "vision", "type": "message", "role": "assistant",
                        "content": [{"type": "text", "text": "ok"}], "stop_reason": "end_turn",
                        "usage": {"input_tokens": 12, "output_tokens": 1}}
        else:
            response = {"id": "fixture", "model": "vision", "status": "completed",
                        "steps": [{"type": "model_output", "content": [{"type": "text", "text": "ok"}]}],
                        "usage": {"total_input_tokens": 12, "total_output_tokens": 1}}
        if omit_usage:
            response.pop("usage", None)

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_POST(self):
                fixture.headers.append(dict(self.headers.items()))
                fixture.requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
                body = json.dumps(response).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    @property
    def url(self):
        return f"http://127.0.0.1:{self.server.server_port}/v1"

    def close(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(2)


@pytest.mark.parametrize("shape", list(WireShape))
@pytest.mark.parametrize("frozen", [False, True])
def test_native_vision_exact_wire_and_frozen_prefix(native_module, shape, frozen):
    fixture = LocalImageProvider(shape)
    host = NativeModelHost(native_module)
    try:
        full = image_request()
        config = NativeEndpointConfig("image", "vision", fixture.url, shape.value, "image-fixture",
                                      options={"vision": True}, direct=True)
        context = ShapeContext(shape, "image", "vision", base_url=fixture.url)
        expected_encoded = codec_for_shape(shape).encode(full, context)
        expected = {**thaw_json(expected_encoded.payload), **thaw_json(expected_encoded.extra_body)}
        if expected.get("stream") is False:
            expected.pop("stream")
        host.mount(config)
        left = host.prepare_left("image", full.logical_scope_id, full.messages[:2]) if frozen else None
        request = replace(full, messages=full.messages[2:]) if frozen else full
        opened = host.generate("image", request, "image-result", stream=False, timeout_ms=3000,
                               config=config, left=left)
        try:
            for _ in range(100):
                value = host.next(opened.stream_id)
                if isinstance(value, (NativeComplete, NativeFailure)):
                    break
            assert isinstance(value, NativeComplete), value
            assert fixture.requests == [expected]
        finally:
            host.close_stream(opened.stream_id)
        assert host.shutdown()
    finally:
        host.close()
        fixture.close()


def test_native_vision_requires_bound_endpoint_authority(native_module):
    host = NativeModelHost(native_module)
    config = NativeEndpointConfig("image", "vision", "http://127.0.0.1:1/v1", "openai_response",
                                  "image-fixture", options={"vision": False}, direct=True)
    try:
        with pytest.raises(NativeModelError) as error:
            host.generate("image", image_request(), "refused", stream=False, timeout_ms=3000, config=config)
        assert error.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert host.shutdown()
    finally:
        host.close()


def test_native_gemini_image_invalid_data_uri_is_not_submitted(native_module):
    host = NativeModelHost(native_module)
    config = NativeEndpointConfig("image", "vision", "http://127.0.0.1:1/v1", "gemini_interactions",
                                  "image-fixture", options={"vision": True}, direct=True)
    req = image_request()
    req = replace(req, messages=(replace(req.messages[-1], parts=(ImagePartIR("data:image/png"),)),))
    try:
        with pytest.raises(NativeModelError) as error:
            host.generate("image", req, "refused", stream=False, timeout_ms=3000, config=config)
        assert error.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert "invalid Gemini image data URI" in error.value.failure.diagnostic
        assert host.shutdown()
    finally:
        host.close()


@pytest.mark.parametrize("vision", [False, True])
def test_native_route_admits_only_configured_user_vision(vision):
    spec = endpoint("image", "vision", provider="openai", transport="http", wire_shape="openai_response",
                    base_url="https://api.openai.com/v1", supports_vision=vision)
    binding = DirectEndpointTransport(credential_resolver=lambda _: "fictional").bind(spec)
    args = {"root_instructions": True, "shape_policy": True, "automatic_cache": True, "vision_projection": True}
    assert NativeRouteAdmission.select(binding, image_request(), **args) is (NativeRouteReason.DIRECT if vision else NativeRouteReason.HISTORY)
