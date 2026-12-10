"""Model identity value codec parity with legacy durable bytes, no provider traffic."""
from __future__ import annotations

import hashlib
import json
import random

import pytest

from pal.llm.compaction import native_origin
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.native_route_identity import NativeRouteIdentity, route_origin_fields
from pal.llm.native_model_service import NativeModelDataContract, NativeModelHost
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_route_origin_matches_exact_legacy_ascii_json(native_module):
    cases = [
        ("模型😀", "openai_response", "https://example.invalid/v1///", "api_key_ref", "ref", None),
        ("\x00\x7f\u00a0", "openai_completion", "", "local_provider_auth", "", "", "contract"),
        ("\ud800\udfff", "shape", "///", "access", "quote \" \\ \r\n", "", "c😀"),
    ]
    rng = random.Random(12)
    for _ in range(30):
        value = "".join(chr(rng.randrange(0x110000)) for _ in range(20))
        cases.append((value, "response", value + "///", "api_key_ref", value, "", value))
    for fields in cases:
        old = (*fields[:2], fields[2].rstrip("/"), *fields[3:])
        expected = hashlib.sha256(json.dumps(old).encode()).hexdigest()
        assert native_module.compile_model_route_origin(fields) == (0, expected)
    assert native_module.compile_model_route_origin(("model", "shape")) == (1, "")
    assert native_module.compile_model_route_origin(("model", "shape", "url", "auth", "ref", True)) == (1, "")


def test_cold_model_route_identity_is_retained_by_host(native_module, monkeypatch):

    spec = LLMEndpointSpec.from_value(endpoint("fixture", "模型\x7f", base_url="https://example.invalid/v1///",
        capabilities_blob={"native_model": {"assembly": "default_assembly", "replay_contract": "fixture.v1"}}))
    expected = native_origin(spec)
    contract = NativeModelDataContract.bind(native_module, required=True)
    assert contract.route_identity(spec) == expected
    assert NativeRouteIdentity(native_module)(spec) == expected

    def forbidden(*_, **__):
        pytest.fail("admitted host should not rediscover route-origin ABI")

    monkeypatch.setattr(native_module, "compile_model_route_origin", forbidden)
    host = NativeModelHost(native_module, data_contract=contract)
    try:
        assert host.route_identity is contract.route_identity
        assert host.route_identity(spec) == expected
        assert route_origin_fields(spec)[-1] == "fixture.v1"
        # Descriptor construction is read-only and independent of physical
        # access. Directly admit the bound value policy without sending.
        from pal.llm.endpoint_components import compile_endpoint_codec
        descriptor = compile_endpoint_codec(spec, native_only=True, route_identity=host.route_identity)
        assert descriptor.context.route_origin == expected
    finally:
        host.close()
