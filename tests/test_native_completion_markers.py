"""Admission fence and malformed policy proof for native Chat marker wire."""

import pytest

from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, PromptRegionIR, TextPartIR, ThinkingLevel
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeEndpointConfig, NativeModelError, NativeModelHost, NativeModelMountError, SubmissionExtent
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def require_wire(native_module):
    if not getattr(native_module, "MODEL_COMPLETION_MARKER_WIRE_ENABLED", False):
        pytest.skip("native Chat marker wire image required")


def request():
    return LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hello"),), message_id="u",
                                     prompt_region=PromptRegionIR.ACTIVE_INPUT),), (), GenerationPolicyIR(128, thinking_level=ThinkingLevel.HIGH))


@pytest.mark.parametrize("policy", [
    {"mode": "explicit", "gateway": False, "lookup_limit": 52},
    {"mode": "explicit", "gateway": False, "lookup_limit": 1},
    {"mode": "hybrid", "gateway": False, "lookup_limit": 4},
    {"mode": "hybrid", "gateway": "false", "lookup_limit": 2},
])
def test_completion_marker_invalid_policy_refused_at_mount(native_module, policy):
    require_wire(native_module)
    host = NativeModelHost(native_module)
    try:
        with pytest.raises(NativeModelMountError):
            host.mount(NativeEndpointConfig("marker", "offline", "http://127.0.0.1:1/v1", "openai_completion", "offline",
                options={"cache_affinity": {"kind": "key", "profile": ""}, "cache_marker_policy": policy}))
    finally:
        host.close()


@pytest.mark.parametrize("affinity,gateway", [("none", False), ("session", False), ("key", True), ("key_session", False)])
def test_completion_marker_affinity_mismatch_refused_before_submission(native_module, affinity, gateway):
    require_wire(native_module)
    host = NativeModelHost(native_module)
    try:
        config = NativeEndpointConfig("marker", "offline", "http://127.0.0.1:1/v1", "openai_completion", "offline",
            options={"cache_affinity": {"kind": affinity, "profile": ""},
                     "cache_marker_policy": {"mode": "explicit", "gateway": gateway, "lookup_limit": 4}})
        with pytest.raises(NativeModelError) as refused:
            host.generate("marker", request(), "answer", stream=False, timeout_ms=1000, config=config)
        assert refused.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert "affinity" in refused.value.failure.diagnostic
    finally:
        host.close()


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
def test_completion_marker_lower_wire_does_not_claim_default_admission(native_module, mode):
    require_wire(native_module)
    host = NativeModelHost(native_module)
    try:
        ep = endpoint("marker", "gpt-6.2-sol", provider="openai", transport="http", wire_shape="openai_completion",
                      base_url="https://api.openai.com/v1", capabilities_blob={"prompt_cache": {"mode": mode}},
                      thinking_levels_blob=["high"], default_thinking_level="high", supports_response_continuation=False)
        invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
            native_model_host=host, native_model_auto=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
        # The native wire compiler is independently ready. The default route
        # still requires exact marker receipts and raw diagnostic ownership.
        assert not invoker.native_direct_for(ep, request())
    finally:
        host.close()
