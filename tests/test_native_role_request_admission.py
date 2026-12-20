"""Native semantic envelope and model-only option admission, no provider traffic."""
from __future__ import annotations

from copy import deepcopy

import pytest

from tests.legacy_host.role.llm_admission import authorize_role_semantic_request
from tests.legacy_host.role.native_role_request_admission import NativeSemanticRequestPolicy
from tests.legacy_host.role.semantic_request_policy import PORTABLE_REQUEST_POLICY
from pal.llm.endpoint_components import compile_endpoint_codec
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.native_model_invocation import native_binding_policy
from pal.llm.native_model_service import NativeModelHost
from pal.llm.response_hooks import ProviderResponseHookRegistry
from tests.test_bunshin_semantic_admission import admission  # noqa: F401
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def native_policy(native_module):
    host = NativeModelHost(native_module)
    hooks = ProviderResponseHookRegistry.native_builtin()

    def observe(spec):
        binding = compile_endpoint_codec(spec, hooks, native_only=True)
        return native_binding_policy(host, binding, {}, require_hook=False).route

    try:
        yield NativeSemanticRequestPolicy(native_module, observe_route=observe)
    finally:
        host.close()


def _fact(fn, *args, **kwargs):
    try:
        return fn(*args, **kwargs)
    except (PermissionError, ValueError, RuntimeError, OverflowError) as exc:
        return type(exc), str(exc), getattr(exc, "kind", None), getattr(exc, "provider_started", None)


def test_semantic_rpc_admission_full_value_parity(native_policy, admission):
    pack, params = admission
    changes = [
        {}, {"payload": {}}, {"run_id": None}, {"_broker_attempt_id": "wrong"},
        {"endpoint_id": 3}, {"request_id": ""}, {"request_id": "中"}, {"request_id": "\ud800"}, {"run_id": "\udc00"}, {"\ud800": ""},
        {"request_id": "r" * 128}, {"request_id": "r" * 129}, {"request_id": "a\x00b"},
        {"operation": "count"}, {"operation": "input_tokens", "stream": True},
        {"operation": "input_tokens", "stream": False, "compact_source": True},
        {"operation": "compact", "stream": False, "compact_target": 400},
        {"operation": "compact", "stream": False, "compact_target": 2**32},
        {"operation": "compact", "stream": False, "compact_target": 2**120},
        {"operation": "compact", "stream": False, "compact_target": -1},
        {"operation": "compact", "stream": False, "compact_target": 100001},
        {"operation": "preflight", "stream": False},
        {"operation": "compact_transaction", "stream": False, "successor": params["request"]},
        {"successor": params["request"]}, {"stream": 1}, {"compact_target": True},
        {"timeout_seconds": 3900}, {"timeout_seconds": 3900.1}, {"timeout_seconds": 0},
        {"timeout_seconds": float("nan")}, {"timeout_seconds": float("inf")}, {"timeout_seconds": True},
    ]
    for change in changes:
        value = {**params, **change}
        expected = _fact(authorize_role_semantic_request, pack, value, run_id="role", attempt_id="first")
        actual = _fact(authorize_role_semantic_request, pack, value, run_id="role", attempt_id="first", request_policy=native_policy)
        assert actual == expected, change
    for mutate in (
        lambda v: v.pop("request"),
        lambda v: v["request"].update(model_hint="other"),
        lambda v: v["request"]["policy"].update(max_output_tokens=65),
        lambda v: v["request"]["policy"].update(max_output_tokens=2**120),
    ):
        value = deepcopy(params)
        mutate(value)
        expected = _fact(authorize_role_semantic_request, pack, value, run_id="role", attempt_id="first")
        assert _fact(authorize_role_semantic_request, pack, value, run_id="role", attempt_id="first", request_policy=native_policy) == expected


def test_auxiliary_uses_loaded_shape_policy_with_legacy_parity(native_policy):
    configs = [
        endpoint("response", "gpt-6.2-sol"),
        endpoint("other", "gpt-fixture", base_url="https://example.invalid/v1"),
        endpoint("subscription", "gpt-6.2-sol", provider="chatgpt", transport="websocket", auth_kind="oauth",
                 credential_ref="pal.chatgpt:fixture", capabilities_blob={"access_profile": "openai_chatgpt", "prompt_cache": {"enabled": False}}),
        endpoint("checkpoint", "gpt-6.2-sol", capabilities_blob={"compaction_strategy": "semantic_checkpoint"}),
        endpoint("anthropic", "claude-fixture", provider="anthropic", wire_shape="anthropic_messages",
                 base_url="https://api.anthropic.com/v1", thinking_levels_blob=["off"], default_thinking_level="off"),
        endpoint("gemini", "gemini-fixture", provider="google", wire_shape="gemini_interactions",
                 base_url="https://generativelanguage.googleapis.com/v1beta", thinking_levels_blob=["off"], default_thinking_level="off"),
        endpoint("completion", "fixture", provider="deepseek", wire_shape="openai_completion",
                 base_url="https://example.invalid/v1", thinking_levels_blob=["off"], default_thinking_level="off"),
    ]
    from tests.declared_endpoint_policy import migrated
    for configured in configs:
        configured.capabilities_blob = migrated(configured.model_id, configured.wire_shape, configured.base_url,
            configured.capabilities_blob, auth=configured.auth_kind, transport=getattr(configured, "transport", "http"),
            window=configured.context_window)
        spec = LLMEndpointSpec.from_value(configured)
        for op, compact_source, target in (("input_tokens", False, 0), ("input_tokens", True, 0),
                                            ("compact", False, 128), ("compact_transaction", False, 0)):
            options = PORTABLE_REQUEST_POLICY.options({"request_id": "test", "operation": op,
                "stream": False, "compact_source": compact_source, "compact_target": target})
            assert _fact(native_policy.auxiliary, options, spec) == _fact(PORTABLE_REQUEST_POLICY.auxiliary, options, spec), (spec.endpoint_id, op)

    from pal.llm.cache_capabilities import CacheProfileError
    rejected = LLMEndpointSpec.from_value(endpoint("invalid-ws", "gpt-6.2-sol", transport="websocket"))
    count = PORTABLE_REQUEST_POLICY.options({"request_id": "test", "operation": "input_tokens", "stream": False})
    with pytest.raises(CacheProfileError, match="access or continuation"):
        native_policy.auxiliary(count, rejected)


def test_selected_native_receipt_malformed_and_missing_capability(native_module):
    assert native_module.verify_role_request_envelope(("invalid",)) == 1
    assert native_module.compile_role_request_options(("test", "compact", False, False, True, 2**120))[0] == 8
    assert native_module.verify_role_request_timeout(float("nan")) == 15
    assert native_module.verify_role_request_body((None, "model", "100000000000000001", "100000000000000000")) == 13
    with pytest.raises(RuntimeError, match="envelope unavailable"):
        NativeSemanticRequestPolicy(object(), observe_route=lambda _: None)


def test_selected_manager_auxiliary_admission_uses_exact_native_model_policy(native_module, monkeypatch, tmp_path):
    """Admit local value commands only; never send to the configured provider."""
    import asyncio
    from tests.legacy_broker_manager import LegacyBrokerManager
    from tests.legacy_host.role.llm_proxy import LLMProxyError
    from tests.legacy_host.role.semantic_request_policy import PortableSemanticRequestPolicy, SemanticOperation
    from pal.foundation import PalV2Database
    from pal.llm.endpoint_spec import endpoint_spec_fingerprint
    from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR
    from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
    from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
    from pal.llm.serde import request_to_payload
    from tests.test_bunshin_llm_transport import ALL_MODELS

    db = PalV2Database(tmp_path / "model.sqlite3")
    db.initialize(ALL_MODELS)
    manager = None
    try:
        configured = LLMEndpointRepository().upsert(**LLMEndpointSpec.from_value(
            endpoint("openai-gpt-6.2-sol", "gpt-6.2-sol", credential_ref="native-role-fixture",
                     capabilities_blob={"prompt_cache": {"enabled": False}, "strategy_options": {"count_input": True},
                                        "compaction_strategy": "openai_responses"})).to_payload())
        RuntimeSettingRepository().set_active_llm_endpoint_id(configured.endpoint_id)
        EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(SecretRef("native-role-fixture"), "synthetic")
        monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
        manager = LegacyBrokerManager(tmp_path, runtime_db_path=db.db_path, native_model_service=True)
        broker = manager.native_semantic_broker
        assert broker is not None

        def forbidden(*_, **__):
            pytest.fail("selected Manager entered the portable auxiliary policy")

        monkeypatch.setattr(PortableSemanticRequestPolicy, "auxiliary", forbidden)
        message = LLMMessageIR(MessageRole.USER, (TextPartIR("local-only test"),))
        request = request_to_payload(LLMRequestIR((message,), (), GenerationPolicyIR(32)))
        base = {"run_id": "run", "request_id": "fixture", "endpoint_id": configured.endpoint_id,
                "endpoint_spec_fingerprint": endpoint_spec_fingerprint(configured), "wire_shape": configured.wire_shape,
                "stream": False, "timeout_seconds": 8., "request": request}

        def admit(**options):
            return broker.authorize({}, {**base, **options}, run_id="run", attempt_id="attempt")

        assert admit(operation="input_tokens", compact_source=True).operation is SemanticOperation.COUNT
        assert admit(operation="compact", compact_target=512).compact_target == 512
        assert admit(operation="compact_transaction", successor=request).successor is not None
        with pytest.raises(LLMProxyError, match="target exceeds endpoint capacity"):
            admit(operation="compact", compact_target=100001)
        assert broker.health()["llm_semantic_request_count"] == 0
    finally:
        if manager is not None:
            asyncio.run(manager.close_all())
        db.close()
