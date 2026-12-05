"""Native model-owned subscription authorization, without any paid provider probe."""
from dataclasses import replace
from contextlib import nullcontext
import json
import time

import pytest

from pal.llm.chatgpt import API_URL, QUOTA_CODE, ChatGPTError
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.native_model_service import (AccessPauseReceipt, NativeModelError, NativeModelHost,
    NativeModelMountError, RegistryCode, SubmissionExtent)
from pal.llm.native_model_invocation import (NativeRouteAdmission, NativeRouteReason, NativeProjectionBridge,
    iterate_native_model, resume_native_subscription)
from pal.llm.secret_store import EncryptedFileSecretStore
from pal.llm.transport import DirectEndpointTransport
from tests.test_chatgpt_subscription import endpoint, REF, seed, request
from tests.test_native_subscription_socket import authored_request, binding
from tests.test_native_live_bridge import native_module  # noqa: F401


def config():
    return replace(binding(API_URL), headers=(), options={**binding(API_URL).options, "access_account": REF.account})


def test_native_subscription_model_owns_profile_and_paused_admission(native_module, tmp_path):
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    value = seed(store)
    value["usage_paused"] = True
    store.set_secret(REF, json.dumps(value))
    host = NativeModelHost(native_module)
    try:
        host.configure_secrets(tmp_path)
        host.mount(config())
        with pytest.raises(NativeModelError) as refused:
            host.generate("chatgpt", authored_request(), "paused", stream=True, timeout_ms=1000, config=config())
        failure = refused.value.failure
        assert failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert failure.access is not None and failure.access.code == QUOTA_CODE
        assert failure.access.pause is AccessPauseReceipt.PERSISTED
        assert failure.provider_detail is None
        assert host.user_selected("chatgpt_assembly", LLMEndpointSpec.from_value(endpoint())) == "rearmed"
        assert json.loads(store.get_secret(REF))["usage_paused"] is False
        opened = host.generate("chatgpt", authored_request(), "admitted", stream=True, timeout_ms=1000, config=config())
        # The socket is lazy: disposing an unpulled generation submits no provider request.
        host.close_stream(opened.stream_id)
        assert host.shutdown()
    finally:
        host.close()


def test_native_subscription_model_refuses_untrusted_access_binding(native_module, tmp_path):
    host = NativeModelHost(native_module)
    try:
        with pytest.raises(NativeModelMountError) as missing:
            host.mount(config())
        assert missing.value.code is RegistryCode.BIND_REFUSED
        host.configure_secrets(tmp_path)
        for changed in (replace(config(), base_url="https://example.invalid/v1"),
                        replace(config(), headers=(("Authorization", "Bearer forbidden"),)),
                        replace(config(), options={**config().options, "access_account": ""})):
            with pytest.raises(NativeModelMountError) as refused:
                host.mount(changed)
            assert refused.value.code is RegistryCode.BIND_REFUSED
        host.mount(config())
        with pytest.raises(NativeModelError) as missing_record:
            host.generate("chatgpt", authored_request(), "missing", stream=True, timeout_ms=1000, config=config())
        assert missing_record.value.failure.access.code == "reauthorization_required"
        assert host.shutdown()
    finally:
        host.close()


def test_production_route_admission_and_native_resume_never_resolve_python_credentials(native_module, tmp_path):
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    value = seed(store)
    value["usage_paused"] = True
    store.set_secret(REF, json.dumps(value))

    def forbidden(_):
        raise AssertionError("subscription credential must not resolve in Python")

    bound = DirectEndpointTransport(credential_resolver=forbidden).bind(endpoint())
    args = {"root_instructions": True, "shape_policy": True, "automatic_cache": True,
            "generation_context": True, "subscription_access": True}
    req = request()
    assert NativeRouteAdmission.select(bound, req, **{**args, "subscription_access": False}) is NativeRouteReason.ACCESS
    assert NativeRouteAdmission.select(bound, req, **args) is NativeRouteReason.DIRECT
    host = NativeModelHost(native_module)
    try:
        host.configure_secrets(tmp_path)
        bridge = NativeProjectionBridge(host, direct=True)
        with pytest.raises(ChatGPTError) as paused:
            list(iterate_native_model(host, bound, req, None, stream=True, timeout_seconds=1,
                                      response_id="auth", chain=False, projection_bridge=bridge,
                                      control=None, admission=lambda _: nullcontext(), on_head=lambda *_: None, on_prepared=lambda *_: None))
        assert paused.value.code == QUOTA_CODE and paused.value.pause_persisted is True
        resume_native_subscription(host, bound)
        assert json.loads(store.get_secret(REF))["usage_paused"] is False
        assert host.shutdown()
    finally:
        host.close()


def test_native_subscription_authorization_applies_to_retained_generation(native_module, tmp_path):
    from pal.llm.native_model_service import NativeBudgetLimits
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    value = seed(store)
    value["usage_paused"] = True
    store.set_secret(REF, json.dumps(value))
    host = NativeModelHost(native_module)
    try:
        host.configure_secrets(tmp_path)
        host.mount(config())
        req = authored_request()
        limits = NativeBudgetLimits(32768, 0, req.policy.max_output_tokens, 0, 0, 0, False, False, False)
        retained = host.measure_budget("chatgpt", req.logical_scope_id, "", req,
                                       limits=limits, retain_generate=True).generation_input
        assert retained is not None
        with pytest.raises(NativeModelError) as refused:
            host.generate("chatgpt", req, "retained", stream=True, timeout_ms=1000,
                          config=config(), generation_input=retained)
        assert refused.value.failure.access.code == QUOTA_CODE
        assert host.user_selected("chatgpt_assembly", LLMEndpointSpec.from_value(endpoint())) == "rearmed"
        retained = host.measure_budget("chatgpt", req.logical_scope_id, "", req,
                                       limits=limits, retain_generate=True).generation_input
        opened = host.generate("chatgpt", req, "retained", stream=True, timeout_ms=1000,
                               config=config(), generation_input=retained)
        host.close_stream(opened.stream_id)
        assert host.shutdown()
    finally:
        host.close()


def test_cold_user_selection_rearms_without_mount_or_refresh(native_module, tmp_path, monkeypatch):
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.native_model_invocation import apply_native_user_selection

    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    value = seed(store, expiry=time.time() - 600)
    value["usage_paused"] = True
    store.set_secret(REF, json.dumps(value))
    host = NativeModelHost(native_module)
    try:
        host.configure_secrets(tmp_path)
        def forbidden(*args, **kwargs):
            raise AssertionError("cold selection must not mount a shape or resume a live stream")
        monkeypatch.setattr(host, "mount", forbidden)
        assert not hasattr(host, "resume_access")
        bound = DirectEndpointTransport(credential_resolver=forbidden).bind(endpoint())
        assert apply_native_user_selection(host, bound) == "rearmed"
        after = json.loads(store.get_secret(REF))
        assert after == {**value, "usage_paused": False}
        assert apply_native_user_selection(host, bound) == "no_change"
        invalid = replace(LLMEndpointSpec.from_value(endpoint()), base_url="https://example.invalid/v1")
        with pytest.raises(NativeModelError) as refused:
            host.user_selected("chatgpt_assembly", invalid)
        assert refused.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert json.loads(store.get_secret(REF)) == after
        assert host.shutdown()
    finally:
        host.close()
