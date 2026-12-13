"""Model endpoint assignment parity, using only detached local configuration."""
from __future__ import annotations

from types import SimpleNamespace

import pytest

from tests.legacy_host.role import llm_admission
from pal.bunshin.llm_output_budget import with_role_output_budget
from tests.legacy_host.role.native_role_endpoint_admission import NativeRoleEndpointAdmission
from tests.legacy_host.role.native_role_endpoint_view import NativeRoleOutputProjection
from tests.legacy_host.role.semantic_identity import NativeSemanticIdentityPolicy
from pal.llm.compaction import native_origin
from pal.llm.endpoint_spec import LLMEndpointSpec, endpoint_spec_fingerprint
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def _spec(identity, *, model="模型", provider="fixture", **changes):
    return LLMEndpointSpec.from_value(endpoint(identity, model, provider=provider,
        base_url="https://example.invalid/v1///", **changes))


def _with_alias(spec, name, digest):
    value = spec.to_payload()
    value["capabilities_blob"] = {**value["capabilities_blob"], "replay_endpoint_aliases": {name: digest}}
    return LLMEndpointSpec.from_value(value)


def _fact(fn, pack, params):
    try:
        configured, projected = fn(pack, params)
    except (PermissionError, ValueError, RuntimeError) as exc:
        return type(exc), str(exc), getattr(exc, "kind", None), getattr(exc, "provider_started", None)
    return configured.to_payload(), projected.to_payload()


def test_assignment_matches_portable_model_policy(native_module, monkeypatch):
    ordinary = _spec("new")
    formerly = _with_alias(ordinary, "old", native_origin(ordinary))
    bad_alias = _with_alias(ordinary, "old", "0" * 64)
    duplicate = _spec("another")
    duplicate = _with_alias(duplicate, "old", native_origin(duplicate))
    disabled_alias = LLMEndpointSpec.from_value({**duplicate.to_payload(), "enabled": False})
    current_old = _spec("old", model="other", enabled=False)
    disabled_new = LLMEndpointSpec.from_value({**formerly.to_payload(), "enabled": False})
    roster = (formerly,)
    active = "new"
    observations = []

    def observe(identity, *, include_aliases, read_active):
        observations.append((identity, include_aliases, read_active))
        configured = next((item for item in roster if item.endpoint_id == identity), None)
        return configured, active if read_active else None, roster if include_aliases else ()

    monkeypatch.setattr(llm_admission, "LLMEndpointRepository", lambda: SimpleNamespace(
        list_all=lambda: roster, get=lambda name: next((item for item in roster if item.endpoint_id == name), None)))
    monkeypatch.setattr(llm_admission, "RuntimeSettingRepository", lambda: SimpleNamespace(
        get_active_llm_endpoint_id=lambda: active))
    policy = NativeRoleEndpointAdmission(native_module, observe=observe,
        project_output=NativeRoleOutputProjection(native_module), identity=NativeSemanticIdentityPolicy(native_module))
    cases = [
        ((formerly,), "", {"preferred_endpoint_id": "old"}, "new", {}),
        ((bad_alias,), "", {"preferred_endpoint_id": "old"}, "new", {}),
        ((formerly, current_old), "", {"preferred_endpoint_id": "old"}, "new", {}),
        ((formerly, duplicate), "", {"preferred_endpoint_id": "old"}, "new", {}),
        ((formerly, disabled_alias), "", {"preferred_endpoint_id": "old"}, "new", {}),
        ((disabled_new,), "", {"preferred_endpoint_id": "old"}, "new", {}),
        ((formerly,), "other", {}, "new", {}),
        ((formerly,), " new ", {}, " new ", {}),
        ((formerly,), "", {}, "missing", {}),
        ((formerly,), "", {}, "", {}),
        ((formerly,), "", {"preferred_endpoint_id": "new"}, "new", {"wire_shape": "wrong"}),
        ((formerly,), "", {"preferred_endpoint_id": "new"}, "new", {"endpoint_spec_fingerprint": "stale"}),
        ((formerly,), "", {"preferred_endpoint_id": " new ", "max_output_tokens": 2048}, "new", {}),
    ]
    for roster, active, pack, requested, changes in cases:
        item = next((row for row in roster if row.endpoint_id == requested.strip()), formerly)
        projected = with_role_output_budget(item, pack.get("max_output_tokens"))
        params = {"endpoint_id": requested, "wire_shape": str(projected.wire_shape),
                  "endpoint_spec_fingerprint": endpoint_spec_fingerprint(projected), **changes}
        expected = _fact(llm_admission._authorize_role_endpoint, pack, params)
        assert _fact(policy, pack, params) == expected
    assert ("new", True, False) in observations
    assert ("new", False, True) in observations
    assert ("new", False, False) in observations


def test_native_assignment_contract_and_historical_origin(native_module):
    for profile in (None, ""):
        # Raw value fixture includes an explicit profile and optional model
        # replay contract; the expected legacy bytes are independent.
        import hashlib
        import json
        fields = ("模型😀", "openai_response", "https://example.invalid/v1///", "api_key_ref", "fixture", profile, "contract.v1")
        normalized = (*fields[:2], fields[2].rstrip("/"), *fields[3:])
        digest = hashlib.sha256(json.dumps(normalized).encode()).hexdigest()
        query = ("new", "old", "", True, (("new", digest, fields),))
        assert native_module.select_role_endpoint_assignment(query) == 0
        assert native_module.select_role_endpoint_assignment(
            ("new", "old", "", True, (("new", digest, fields[:-1]),))) == 4
    assert native_module.select_role_endpoint_assignment(("new", "old", "", True, (("new", "invalid", ()),))) == 1
    assert native_module.verify_role_endpoint_assignment(("wrong", "shape", "stale", "0"*64)) == 7
    assert native_module.verify_role_endpoint_assignment(("shape", "shape", "stale", "0"*64)) == 8
    with pytest.raises(RuntimeError, match="assignment unavailable"):
        NativeRoleEndpointAdmission(object(), observe=lambda *_args, **_kwargs: None,
            project_output=NativeRoleOutputProjection(native_module), identity=NativeSemanticIdentityPolicy(native_module))
