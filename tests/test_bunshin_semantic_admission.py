"""The semantic broker cannot borrow route, budget, or scope from a worker."""
from copy import deepcopy
from types import SimpleNamespace

import pytest

from tests.legacy_host.role.llm_admission import SemanticOperation, authorize_role_semantic_request
from pal.bunshin.llm_output_budget import with_role_output_budget
from tests.legacy_host.role.llm_proxy import LLMProxyError
from pal.llm.endpoint_spec import endpoint_spec_fingerprint
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR
from pal.llm.serde import request_to_payload
from tests.test_model_switch import endpoint


@pytest.fixture
def admission(monkeypatch):
    import tests.legacy_host.role.llm_admission as subject

    configured = endpoint("bound", "gpt-6.2-sol", provider="openai", wire_shape="openai_response",
                          base_url="https://api.openai.com/v1", max_output_tokens=1024,
                          capabilities_blob={"prompt_cache": {"enabled": False}, "strategy_options": {"count_input": True},
                                             "compaction_strategy": "openai_responses"})
    monkeypatch.setattr(subject, "LLMEndpointRepository", lambda: SimpleNamespace(
        get=lambda name: configured if name == "bound" else None, list_all=lambda: (configured,)))
    monkeypatch.setattr(subject, "RuntimeSettingRepository", lambda: SimpleNamespace(
        get_active_llm_endpoint_id=lambda: "bound"))
    pack = {"preferred_endpoint_id": "bound", "max_output_tokens": 64}
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("fixture"),)),), (),
                           GenerationPolicyIR(64), model_hint="gpt-6.2-sol", logical_scope_id="pal:resident",
                           metadata={"turn_id": "turn", "cache_policy_selection": {"mode": "other"},
                                     "_pal_replay_compatible_bindings": [["other", "other", "other"]],
                                     "keepalive_compact_epoch": "stolen", "prompt_cache_scope_id": "other"})
    params = {"run_id": "role", "request_id": "llm_123", "endpoint_id": "bound",
              "endpoint_spec_fingerprint": endpoint_spec_fingerprint(with_role_output_budget(configured, 64)),
              "wire_shape": "openai_response", "operation": "generate", "stream": True, "timeout_seconds": 30,
              "request": request_to_payload(request)}
    return pack, params


def test_semantic_request_keeps_only_assignment_scope(admission):
    pack, params = admission
    first = authorize_role_semantic_request(pack, params, run_id="role", attempt_id="first")
    second = authorize_role_semantic_request(pack, params, run_id="role", attempt_id="second")
    assert first.operation is SemanticOperation.GENERATE
    assert first.endpoint.max_output_tokens == 64
    assert first.request.policy.max_output_tokens == 64
    assert first.request.logical_scope_id.startswith("bunshin:")
    assert first.request.logical_scope_id != second.request.logical_scope_id
    assert first.request.metadata == {"turn_id": "turn"}
    assert first.request.messages[0].text == "fixture"
    assert authorize_role_semantic_request(pack, params, run_id="role", attempt_id="first").request.logical_scope_id == first.request.logical_scope_id


@pytest.mark.parametrize("change", [
    lambda row: row.update(payload={"model": "bound"}),
    lambda row: row.update(extra_body={}),
    lambda row: row.update(request_id="line\nbreak"),
    lambda row: row.update(endpoint_spec_fingerprint="changed"),
    lambda row: row.update(wire_shape="anthropic_messages"),
    lambda row: row.update(timeout_seconds=float("inf")),
    lambda row: row.update(operation="input_tokens", stream=True),
    lambda row: row.update(operation="compact", stream=False, compact_target=0),
    lambda row: row.update(operation="generate", compact_source=True),
    lambda row: row["request"].update(model_hint="other"),
    lambda row: row["request"]["policy"].update(max_output_tokens=65),
    lambda row: row["request"].update(provider_payload={"model": "other"}),
])
def test_semantic_rpc_refuses_unbound_authority(admission, change):
    pack, params = admission
    changed = deepcopy(params)
    change(changed)
    with pytest.raises(LLMProxyError):
        authorize_role_semantic_request(pack, changed, run_id="role", attempt_id="first")


def test_semantic_rpc_refuses_changed_run_or_attempt(admission):
    pack, params = admission
    with pytest.raises(PermissionError):
        authorize_role_semantic_request(pack, params, run_id="other", attempt_id="first")
    with pytest.raises(PermissionError):
        authorize_role_semantic_request(pack, {**params, "_broker_attempt_id": "other"}, run_id="role", attempt_id="first")


def test_semantic_rpc_allows_exact_auxiliary_operations(admission):
    pack, params = admission
    count = authorize_role_semantic_request(pack, {**params, "operation": "input_tokens", "stream": False,
        "compact_source": True}, run_id="role", attempt_id="first")
    assert count.operation is SemanticOperation.COUNT and count.compact_source
    compact = authorize_role_semantic_request(pack, {**params, "operation": "compact", "stream": False,
        "compact_target": 400}, run_id="role", attempt_id="first")
    assert compact.operation is SemanticOperation.COMPACT and compact.compact_target == 400
