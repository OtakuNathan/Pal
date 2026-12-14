"""Offline endpoint binding contracts, independent of any HTTP implementation."""
from dataclasses import replace
import json

import pytest

from pal.foundation.http_contracts import HttpHead, HttpChunk, ReceivedFraming
from pal.llm.endpoint_components import compile_endpoint_codec
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.ir import WireShape
from pal.llm.native_http_codec import bind_http_endpoint
from pal.llm.transport_contracts import AuthenticatedTransportRequest, LLMTransportError


class FakePool:
    def __init__(self):
        self.requests = []
        self.closed = False

    def exchange(self, request, *, cancellation=None):
        assert not self.closed
        self.requests.append(request)
        yield HttpHead(200, (), ReceivedFraming.BYTES)
        yield HttpChunk(b'{"result":"ordinary JSON"}')

    def close(self):
        self.closed = True


class FakePort:
    def __init__(self):
        self.pools = []

    def open_pool(self):
        pool = FakePool()
        self.pools.append(pool)
        return pool

    def close(self):
        for pool in self.pools:
            pool.close()


def spec(shape, model, url):
    return LLMEndpointSpec(
        endpoint_id="test-endpoint", provider="test", model_id=model,
        display_name="test", wire_shape=shape.value, base_url=url,
        auth_kind="api_key_ref", credential_ref="test", context_window=32000,
        max_output_tokens=4096, thinking_levels_blob=("off",),
        default_thinking_level="off", supports_tools=True, supports_streaming=True,
        supports_vision=False, input_modalities_blob=("text",),
        output_modalities_blob=("text",), priority=0, enabled=True,
        capabilities_blob={}, notes=None,
    )


def authenticated(endpoint, *, operation="generate", stream=False, key="dummy"):
    return AuthenticatedTransportRequest(
        request_id="test", endpoint_id=endpoint.endpoint_id, wire_shape=WireShape(endpoint.wire_shape),
        api_key=key, base_url=endpoint.base_url, timeout_seconds=3, stream=stream,
        payload={"model": endpoint.model_id, "extra_headers": {"x-caller": "arbitrary"}},
        operation=operation,
    )


@pytest.mark.parametrize("shape,model,url,path,auth", [
    (WireShape.OPENAI_COMPLETION, "test-model", "https://example.test/v1", "/chat/completions", "authorization"),
    (WireShape.OPENAI_RESPONSE, "gpt-6.2-sol", "https://api.openai.com/v1", "/responses", "authorization"),
    (WireShape.ANTHROPIC_MESSAGES, "claude-test", "https://api.anthropic.com", "/v1/messages", "x-api-key"),
    (WireShape.GEMINI_INTERACTIONS, "gemini-test", "https://generativelanguage.googleapis.com/v1beta", "/interactions", "x-goog-api-key"),
])
def test_one_generic_port_multiple_bound_codecs(shape, model, url, path, auth):
    endpoint = spec(shape, model, url)
    port = FakePort()
    bound = bind_http_endpoint(compile_endpoint_codec(endpoint), port)
    frames = list(bound.frames(authenticated(endpoint)))
    assert frames[0].payload["result"] == "ordinary JSON"
    wire = port.pools[0].requests[0]
    assert wire.url.endswith(path)
    assert auth in dict(wire.headers)
    assert dict(wire.headers)["x-caller"] == b"arbitrary"
    assert "extra_headers" not in json.loads(wire.body)


def test_native_compact_belongs_to_bound_model_rule():
    port = FakePort()
    allowed = spec(WireShape.OPENAI_RESPONSE, "gpt-6.2-sol", "https://api.openai.com/v1")
    bound = bind_http_endpoint(compile_endpoint_codec(allowed), port)
    list(bound.frames(authenticated(allowed, operation="compact")))
    assert port.pools[0].requests[0].url.endswith("/responses/compact")

    denied = replace(allowed, model_id="unverified-model")
    bound = bind_http_endpoint(compile_endpoint_codec(denied), port)
    with pytest.raises(LLMTransportError, match="model rule"):
        list(bound.frames(authenticated(denied, operation="compact")))
    assert len(port.pools) == 1


def test_credential_rotation_retires_pool_not_http_policy():
    endpoint = spec(WireShape.OPENAI_COMPLETION, "test", "https://example.test/v1")
    port = FakePort()
    bound = bind_http_endpoint(compile_endpoint_codec(endpoint), port)
    list(bound.frames(authenticated(endpoint, key="one")))
    list(bound.frames(authenticated(endpoint, key="one")))
    assert len(port.pools) == 1
    list(bound.frames(authenticated(endpoint, key="two")))
    assert len(port.pools) == 2 and port.pools[0].closed
    bound.close()
    assert port.pools[1].closed


def test_add_codec_at_composition_without_modifying_port():
    from pal.llm.native_http_codec import OpenAICompletionHttpCodec

    class ExternalCodec(OpenAICompletionHttpCodec):
        routes = {"generate": "externally-defined-route"}

        def headers(self, request):
            return {"x-external": "custom rule"}

    endpoint = spec(WireShape.OPENAI_COMPLETION, "external-model", "https://example.test/v1")
    port = FakePort()
    bound = bind_http_endpoint(compile_endpoint_codec(endpoint), port,
                              codecs={WireShape.OPENAI_COMPLETION: ExternalCodec()})
    list(bound.frames(authenticated(endpoint)))
    wire = port.pools[0].requests[0]
    assert wire.url.endswith("/externally-defined-route")
    assert dict(wire.headers)["x-external"] == b"custom rule"


def test_http_failure_does_not_load_provider_sdk():
    import os
    from pathlib import Path
    import subprocess
    import sys

    root = Path(__file__).resolve().parents[1]
    code = """
import sys
from pal.foundation.http_contracts import HttpHead, ReceivedFraming
from pal.llm.native_http_codec import ProviderHttpError
from pal.llm.runtime import _classify_retry_error, _llm_failure_reason
error = ProviderHttpError(HttpHead(429, (), ReceivedFraming.BYTES), {'error': {'message': 'offline quota'}})
assert _classify_retry_error(error) == 'rate_limit'
assert 'offline quota' in _llm_failure_reason(error)
assert 'openai' not in sys.modules and 'anthropic' not in sys.modules
"""
    result = subprocess.run([sys.executable, "-c", code], cwd=root,
                            env={**os.environ, "PYTHONPATH": str(root / "python")},
                            capture_output=True, text=True, timeout=30)
    assert result.returncode == 0, result.stderr


def test_websocket_auxiliary_count_uses_bound_generic_http():
    from pal.llm.transport import DirectEndpointTransport
    from pal.llm.transport_contracts import EncodedTransportRequest

    endpoint = replace(spec(WireShape.OPENAI_RESPONSE, "gpt-6.2-sol", "wss://api.openai.com/v1"), transport="websocket")
    port = FakePort()
    transport = DirectEndpointTransport(lambda _: "dummy", native_http=port)
    try:
        binding = transport.bind(endpoint)
        assert binding.adapter.input_counter == WireShape.OPENAI_RESPONSE
        frames = list(binding.frames(EncodedTransportRequest("count", WireShape.OPENAI_RESPONSE, 3,
            {"model": endpoint.model_id, "input": []}, False, operation="input_tokens")))
        assert frames[0].payload["result"] == "ordinary JSON"
        wire = port.pools[0].requests[0]
        assert wire.url == "https://api.openai.com/v1/responses/input_tokens"
        assert port.pools[0].closed
    finally:
        transport.close()
