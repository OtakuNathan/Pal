"""Independent byte-parity of model identity and persisted scope data."""
from __future__ import annotations

import random

import pytest

from tests.legacy_host.role.semantic_identity import NativeSemanticIdentityPolicy, semantic_role_scope
from pal.llm.endpoint_spec import LLMEndpointSpec, endpoint_spec_fingerprint
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_endpoint_fingerprint_matches_portable_canonical_bytes(native_module):
    policy = NativeSemanticIdentityPolicy(native_module)
    spec = LLMEndpointSpec.from_value(endpoint("route", "fixture-model",
        display_name="中文 😀\t", notes="quote \" slash \\ \x1f",
        capabilities_blob={"catalog_extension": {"nested": {
            "z": [None, True, False, 2**1000, -2**2000, -0.0, 1e-300, float("inf"), float("-inf"), float("nan")],
            "中": {"a\u0000Z": "line\n", "😀": "supplementary", "\uffff": "unicode-order"},
        }}}))
    expected = endpoint_spec_fingerprint(spec)
    assert policy.fingerprint(spec) == expected
    value = spec.to_payload()
    keys = list(value)
    generator = random.Random(91)
    for _ in range(15):
        generator.shuffle(keys)
        shuffled = {key: value[key] for key in keys}
        assert native_module.compile_role_endpoint_fingerprint(shuffled) == (0, expected)
    for key, changed in (("max_output_tokens", 256), ("notes", "another"), ("credential_ref", "synthetic-ref")):
        candidate = LLMEndpointSpec.from_value({**value, key: changed})
        assert policy.fingerprint(candidate) == endpoint_spec_fingerprint(candidate)
        assert policy.fingerprint(candidate) != expected
    assert spec.max_output_tokens == 4096


def test_scope_matches_legacy_ascii_json_for_every_unicode_boundary(native_module):
    policy = NativeSemanticIdentityPolicy(native_module)
    values = ["", "run-id", "".join(chr(i) for i in range(128)), "中文😀", "\ud800",
              "\udc00", "\ud83d\ude00", "\uffff", "\U0010ffff", "quoted \" \\ \n"]
    rng = random.Random(9)
    values.extend("".join(chr(rng.randrange(0x110000)) for _ in range(24)) for _ in range(40))
    for i, run in enumerate(values):
        attempt = values[-i - 1]
        expected = semantic_role_scope(run, attempt)
        assert policy.scope(run, attempt) == expected
        assert native_module.compile_role_session_scope((run, attempt)) == (0, expected)
    assert policy.scope("ab", "c") != policy.scope("a", "bc")


def test_identity_receipts_fail_closed_without_partial_digest(native_module, monkeypatch):
    assert native_module.compile_role_endpoint_fingerprint({}) == (1, "")
    assert native_module.compile_role_session_scope(("run", 42)) == (1, "")
    payload = LLMEndpointSpec.from_value(endpoint()).to_payload()
    payload["capabilities_blob"] = {"opaque": object()}
    assert native_module.compile_role_endpoint_fingerprint(payload) == (1, "")
    with pytest.raises(RuntimeError, match="fingerprint unavailable"):
        NativeSemanticIdentityPolicy(object())
    monkeypatch.setattr(native_module, "ROLE_MODEL_IDENTITY_ENABLED", 0)
    with pytest.raises(RuntimeError, match="fingerprint unavailable"):
        NativeSemanticIdentityPolicy(native_module)
