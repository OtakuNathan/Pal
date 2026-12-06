"""The native model owner validates its selected assembly's generic descriptor."""
from __future__ import annotations

import pytest

from pal.llm.native_model_service import NativeModelHost
from pal.llm.transport_contracts import LLMTransportError
from tests.test_native_live_bridge import native_module


def _query(case):
    return dict(provider="fixture", model="fixture", shape="openai_response",
                url="https://fixture.invalid", minimum=1024, threshold=1024,
                capabilities={"fixture_policy_case": case})


@pytest.mark.parametrize(("case", "diagnostic"), [
    ("allowed_duplicate", "invalid native model effort vocabulary"),
    ("allowed_empty", "invalid native model effort vocabulary"),
    ("transition_missing", "invalid native model effort transition policy"),
    ("transition_outside", "invalid native model effort transition policy"),
    ("route", "invalid native auxiliary route descriptor"),
    ("mode", "invalid native model endpoint policy"),
    ("wire_nonfinite", "invalid native model wire options"),
    ("wire_utf8", "invalid native model wire options"),
])
def test_native_owner_refuses_malformed_assembly_descriptor(native_module, case, diagnostic):
    assert native_module.MODEL_TYPED_BINDING_POLICY_ENABLED
    host = NativeModelHost(native_module)
    try:
        with pytest.raises(LLMTransportError, match=diagnostic):
            host.binding_policy("fixture_cache_assembly", **_query(case))
        # A refused descriptor never enters the retained Python value cache.
        assert not host._binding_policies
    finally:
        host.close()


def test_native_owner_exports_typed_effort_values_and_opaque_wire_options(native_module):
    host = NativeModelHost(native_module)
    try:
        value = host.binding_policy("fixture_cache_assembly", **_query("valid"))
        assert value.effort_allowed_levels == ("high", "low")
        assert dict(value.effort_append_from) == {"high": ("low", "high")}
        assert value.wire_options["effort_updates"] is True
        assert "effort_allowed_levels" not in value.wire_options
        assert "effort_append_from" not in value.wire_options
        assert host.binding_policy("fixture_cache_assembly", **_query("valid")) is value
    finally:
        host.close()
