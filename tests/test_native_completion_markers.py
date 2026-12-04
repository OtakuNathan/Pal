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
def test_completion_marker_default_admission_requires_all_receipts(native_module, mode):
    require_wire(native_module)
    host = NativeModelHost(native_module)
    try:
        ep = endpoint("marker", "gpt-6.2-sol", provider="openai", transport="http", wire_shape="openai_completion",
                      base_url="https://api.openai.com/v1", capabilities_blob={"prompt_cache": {"mode": mode}},
                      thinking_levels_blob=["high"], default_thinking_level="high", supports_response_continuation=False)
        invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
            native_model_host=host, native_model_auto=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
        complete = host.supports_completion_wire_diagnostics and host.supports_completion_provider_evidence
        assert invoker.native_direct_for(ep, request()) is complete
        # Older images and explicitly pinned compatibility routes remain fenced.
        assert not invoker.native_direct_for(ep, request(), allow_marker_generation=False)
        host.supports_completion_provider_evidence = False
        assert not invoker.native_direct_for(ep, request())
    finally:
        host.close()


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
def test_completion_marker_receipt_retains_exact_raw_span_and_normalized_boundary(native_module, mode):
    from dataclasses import replace
    from pal.llm import cache_wire
    from pal.llm.ir import WireShape
    from pal.llm.native_model_service import MarkerRoot
    from pal.llm.prompt_cache import PromptCacheCoordinator
    from pal.llm.shapes import codec_for_shape
    from pal.shared.json_values import thaw_json

    if not getattr(native_module, "MODEL_COMPLETION_MARKER_EVIDENCE_ENABLED", False):
        pytest.skip("native Chat evidence image required")
    current = replace(request(), messages=(LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("root"),),
        message_id="s", prompt_region=PromptRegionIR.STABLE_SYSTEM), *request().messages),
        logical_scope_id="chat-receipt", request_instructions="guidance")
    # The wire-only configuration deliberately does not claim default admission.
    from tests.isolated_demo.developer.test_native_lr_projection import chat_marker_context
    context = replace(chat_marker_context(mode, False), endpoint_id="marker")
    raw = codec_for_shape(WireShape.OPENAI_COMPLETION).encode(current, context)
    coordinator = PromptCacheCoordinator()
    plan = coordinator.plan(current, context, raw)
    encoded = coordinator.inject(raw, plan)
    expected = {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}
    host = NativeModelHost(native_module)
    try:
        config = NativeEndpointConfig("marker", "offline", "http://127.0.0.1:1/v1", "openai_completion", "offline",
            options={"instructions": True, "cache_affinity": {"kind": "key", "profile": ""},
                     "cache_marker_policy": {"mode": mode, "gateway": False, "lookup_limit": 4 if mode == "explicit" else 2}})
        host.mount(config)
        left = host.prepare_left("marker", current.logical_scope_id, current.messages[:1])
        for split in (False, True):
            receipt = host.generate("marker", replace(current, messages=current.messages[1:]) if split else current,
                                    "answer", stream=False, timeout_ms=1000, config=config,
                                    left=left if split else None, expected_wire=expected)
            try:
                evidence = receipt.markers
                assert evidence is not None and evidence.root is MarkerRoot.MESSAGES
                if host.supports_completion_wire_diagnostics:
                    from pal.llm.cache_diagnostics import describe_request
                    from pal.llm.native_model_service import NativeWireDescription
                    portable = describe_request(current, raw, encoded)
                    assert receipt.wire_description is not None
                    assert receipt.wire_description.to_portable() == {key: portable[key] for key in ("_items", "components", "parameters_hash")}
                    assert receipt.wire_description.compare(NativeWireDescription.from_portable(portable)).reason.name == "UNCHANGED"
                assert evidence.estimated_prefix_tokens == plan.estimated_prefix_tokens
                assert evidence.estimated_context_tokens == max(s.estimated_cache_prefix_tokens for s in raw.message_spans)
                assert len(evidence.points) == len(plan.breakpoints)
                for point, portable in zip(evidence.points, plan.breakpoints, strict=True):
                    assert point.root is MarkerRoot.MESSAGES
                    boundary = cache_wire.boundary_at(plan.prepared_encoded, portable.message_id, portable.path)
                    assert boundary is not None
                    assert (point.path, point.message_id, point.fingerprint, point.prefix_tokens) == (
                        portable.path, portable.message_id, boundary.fingerprint, boundary.coordinate)
            finally:
                host.close_stream(receipt.stream_id)
    finally:
        host.close()
