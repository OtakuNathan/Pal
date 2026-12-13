"""Independent parity for Manager RPC metadata, never local IR compatibility."""
import random

import pytest

from tests.legacy_host.role.llm_proxy import LLMProxyError
from tests.legacy_host.role.semantic_metadata import (
    NativeSemanticMetadataPolicy, PORTABLE_METADATA_POLICY, _LEGACY_REQUEST_FIELDS, _ROLE_LOCAL_REQUEST,
)
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_all_legacy_fields_and_opaque_values_match(native_module):
    native = NativeSemanticMetadataPolicy(native_module)
    oracle = PORTABLE_METADATA_POLICY
    keys = sorted(_LEGACY_REQUEST_FIELDS | _ROLE_LOCAL_REQUEST)
    randomizer = random.Random(12)
    for _ in range(20):
        randomizer.shuffle(keys)
        values = {key: object() for key in keys}
        messages = ({"_pal_input_id": object(), "ordinary": object(), "recovery_of": object()},
                    {"retry_note": object(), "unrecognized": object()}, {})
        bound = native.bind(values)
        assert list(bound.items()) == list(oracle.bind(values).items())
        for request in (values, bound, {}):
            actual = native.prepare(request, messages, scope="bunshin:example", endpoint="opaque")
            expected = oracle.prepare(request, messages, scope="bunshin:example", endpoint="opaque")
            assert list(actual[0].items()) == list(expected[0].items())
            assert actual[1] == expected[1]


@pytest.mark.parametrize("scope, metadata, error", [
    ("pal:resident", {}, "unbound semantic broker scope"),
    ("bunshin:example", {"unknown": None}, "unsupported semantic broker request metadata"),
    ("bunshin:example", {"purpose\0tail": None}, "unsupported semantic broker request metadata"),
    ("bunshin:example", {"未知": None}, "unsupported semantic broker request metadata"),
])
def test_refusal_matches_without_partial_projection(native_module, scope, metadata, error):
    native = NativeSemanticMetadataPolicy(native_module)
    for policy in (native, PORTABLE_METADATA_POLICY):
        assert policy.bind(metadata) == metadata
        with pytest.raises(LLMProxyError, match=error):
            policy.prepare(metadata, ({},), scope=scope, endpoint="fixture")
    assert native_module.compile_role_metadata_prepare(
        (scope, "fixture", tuple(metadata), ((),)))[1:] == ((), (), ())


def test_native_boundary_malformed_and_missing_capability(native_module):
    assert native_module.compile_role_metadata_bind(("purpose", 42)) == (1, (), (), ())
    assert native_module.compile_role_metadata_prepare(
        ("bunshin:example", "fixture", ("purpose",), (("abc", 42),))) == (1, (), (), ())
    with pytest.raises(RuntimeError, match="metadata bind unavailable"):
        NativeSemanticMetadataPolicy(object())
