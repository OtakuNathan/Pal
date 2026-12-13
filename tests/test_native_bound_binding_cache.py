"""The sealed endpoint facade avoids repeated full capability serialization."""
from __future__ import annotations

from dataclasses import replace

import pytest

from pal.llm.endpoint_components import compile_endpoint_codec
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.native_model_invocation import native_binding_policy
from pal.llm.native_model_service import NativeModelHost
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module


def _binding():
    raw = endpoint(model="gpt-6.2-sol", capabilities_blob={
        "prompt_cache": {"enabled": False},
        "catalog_extension": {"nested": [{"key": "value" * 30}] * 40},
        "replay_endpoint_aliases": {f"former-{i}": "a" * 64 for i in range(40)},
    })
    return compile_endpoint_codec(LLMEndpointSpec.from_value(raw), native_only=True)


def test_bound_native_policy_reuses_full_sealed_command_and_exact_overlay(native_module, monkeypatch):
    host = NativeModelHost(native_module)
    binding = _binding()
    original = host._policy_json
    calls = []

    def inspect(value):
        assert "catalog_extension" not in value
        calls.append("full" if "replay_endpoint_aliases" in value else "overlay")
        return original(value)

    monkeypatch.setattr(host, "_policy_json", inspect)
    try:
        assert "catalog_extension" in binding.spec.capabilities_blob
        assert "catalog_extension" not in binding.spec.request_capabilities
        first = native_binding_policy(host, binding, {})
        assert first.mode == "disabled"
        assert calls == ["full"]
        calls.clear()
        for _ in range(10):
            assert native_binding_policy(host, binding, {}) is first
        assert calls == []

        selected = {"mode": "explicit"}
        metadata = {"cache_policy_selection": selected}
        changed = native_binding_policy(host, binding, metadata)
        assert changed.mode == "explicit"
        assert calls == ["overlay", "full"]
        calls.clear()
        assert native_binding_policy(host, binding, metadata) is changed
        assert native_binding_policy(host, binding, {
            "cache_policy_snapshot": {binding.spec.endpoint_id: {"policy": {"mode": "explicit"}}},
        }) is changed
        assert calls == ["overlay", "overlay"]
        calls.clear()
        # Staged caller values need not be immutable. A mutation must
        # select a different exact key, never a stale cached policy.
        selected.clear()
        selected["enabled"] = False
        assert native_binding_policy(host, binding, metadata) is first
        assert calls == ["overlay", "full"]

        calls.clear()
        host.clear_endpoint_plans()
        assert not host._bound_binding_commands
        assert native_binding_policy(host, binding, {}).mode == "disabled"
        assert calls == ["full"]
    finally:
        host.close()


def test_bound_native_policy_seals_identity_and_limits(native_module):
    host = NativeModelHost(native_module)
    binding = _binding()
    try:
        first = native_binding_policy(host, binding, {})
        changed = native_binding_policy(host, binding, {}, minimum=2048)
        assert changed is not first
        assert native_binding_policy(host, binding, {}, minimum=2048) is changed
        with pytest.raises(ValueError, match="sealed endpoint spec"):
            host.bound_binding_policy(replace(binding.spec, model_id="other"),
                                      "default_assembly", selection=None, minimum=1024, threshold=1024)
        # An explicitly resealed different model does not reuse the old
        # identity even when its endpoint ID is unchanged.
        payload = binding.spec.to_payload()
        payload["model_id"] = "gpt-6.1-terra"
        replacement = compile_endpoint_codec(LLMEndpointSpec.from_value(payload), native_only=True)
        assert native_binding_policy(host, replacement, {}) is not first
        host.retain_endpoints(())
        assert not host._bound_binding_commands
    finally:
        host.close()


def test_bound_policy_command_is_bound_to_detached_overlay_bytes(native_module, monkeypatch):
    host = NativeModelHost(native_module)
    binding = _binding()
    selected = {"mode": "explicit"}
    original = host._policy_json

    def mutate_after_capture(value):
        encoded = original(value)
        if value is selected:
            selected.clear()
            selected["enabled"] = False
        return encoded

    monkeypatch.setattr(host, "_policy_json", mutate_after_capture)
    try:
        first = native_binding_policy(host, binding, {"cache_policy_selection": selected})
        assert first.mode == "explicit"
        second = native_binding_policy(host, binding, {"cache_policy_selection": selected})
        assert second.mode == "disabled"
        assert second is not first
    finally:
        host.close()


def test_bound_cold_policy_reuses_route_identity(native_module, monkeypatch):
    host = NativeModelHost(native_module)
    binding = _binding()
    try:
        first = native_binding_policy(host, binding, {}, observe_cold=True)
        assert first.cold is not None
        def forbidden(*args, **kwargs):
            pytest.fail("warm cold-policy observation recomputed route identity")
        with monkeypatch.context() as patch:
            patch.setattr(host, "route_identity", forbidden)
            assert native_binding_policy(host, binding, {}, observe_cold=True) is first
        changed = native_binding_policy(host, binding, {}, observe_cold=True, default_recovery_attempts=4)
        assert changed is not first
        assert changed.cold is not None
    finally:
        host.close()
