"""The strict model catalogue consumes actual SO replay facts, not names."""
from __future__ import annotations

from dataclasses import replace
from types import SimpleNamespace

import pytest

from pal.llm.compaction import native_origin
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.native_replay_catalogue import NativeReplayCatalogueCompiler
from pal.llm.transport_contracts import LLMEndpointSpecStaleError, LLMTransportError
from tests.test_model_switch import Settings, endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_replay_rows_are_family_and_identity_scoped(native_module):
    def row(identity, model, *, origin="a"*64, assembly="image", url="https://example.invalid/v1",
            auth="api_key_ref", credential="key", access="", family="explicit.family", contract=None, aliases=()):
        return (identity, model, "shape", origin, assembly, url, auth, credential, access, family, contract, aliases)

    rows = (
        row("a", "one", aliases=(("former", "a"*64), ("current", "a"*64), ("wrong", "0"*64))),
        row("b", "two", origin="b"*64, url="https://example.invalid/v1///"),
        row("c", "three", origin="c"*64, credential="other"),
        row("current", "different", origin="d"*64, family=""),
        row("x", "four", origin="e"*64, assembly="custom", family="", contract="other"),
    )
    code, selections = native_module.compile_model_replay_catalogue(rows)
    assert code == 0
    assert selections[0] == ("a", (("shape", "a", "one"), ("shape", "b", "two"), ("shape", "former", "one")), ("former",))
    assert selections[2][1] == (("shape", "c", "three"),)
    assert selections[3][1] == (("shape", "current", "different"),)
    assert selections[4][1] == (("shape", "x", "four"),)
    assert native_module.compile_model_replay_catalogue((*rows, rows[0])) == (1, ())
    assert native_module.compile_model_replay_catalogue((("malformed",),)) == (1, ())
    with pytest.raises(RuntimeError, match="replay catalogue unavailable"):
        NativeReplayCatalogueCompiler(object())


def test_configuration_identity_is_exact_legacy_json(native_module):
    import hashlib
    import json
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from tests.test_llm_runtime_ir import _Invoker, _Settings

    raw = endpoint("a", "gpt-5.6-sol", capabilities_blob={
        "catalog_extension": {"unicode": "汉字🚀\x7f", "keys": {"\udfff": 1, "🚀": 2},
                              "n": 2 ** 100, "float": -0.0, "array": [True, None, 1.0]},
    })
    spec = LLMEndpointSpec.from_value(raw)
    runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), _Settings(), endpoint_invoker=_Invoker())
    try:
        bindings = (("openai_response", "a", "gpt-5.6-sol"), ("openai_response", "old", "gpt-5.6-sol"))
        adapter = runtime.model_adapters["a"].identity
        fields = runtime._endpoint_identity_fields(spec, adapter_identity=adapter, replay_bindings=bindings)
        expected = hashlib.sha256(json.dumps(fields, sort_keys=True, default=str).encode()).hexdigest()
        assert native_module.compile_model_configuration_identity((spec.to_payload(), adapter, bindings)) == (0, expected)
        assert native_module.compile_model_configuration_identity((spec.to_payload(), adapter, (("bad",),)))[0] != 0
        assert native_module.compile_model_configuration_identity(({"bad": True}, adapter, bindings))[0] != 0
        malformed = spec.to_payload()
        malformed["supports_tools"] = 1
        assert native_module.compile_model_configuration_identity((malformed, adapter, bindings))[0] != 0
    finally:
        runtime.close()


def test_strict_runtime_reuses_published_actual_model_replay_view(native_module, tmp_path, monkeypatch):
    from pal.llm import runtime as runtime_module
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport

    caps = {"prompt_cache": {"enabled": False}, "strategy_options": {"replay_family": "openai-responses-5.6"}}
    first = LLMEndpointSpec.from_value(endpoint("a", "gpt-5.6-sol", capabilities_blob=caps))
    origin = native_origin(first)
    first = LLMEndpointSpec.from_value({**first.to_payload(), "capabilities_blob": {
        **first.to_payload()["capabilities_blob"], "replay_endpoint_aliases": {"old": origin, "current": origin},
        "catalog_extension": {"n": 1, "zero": -0.0},
    }})
    peer = LLMEndpointSpec.from_value(endpoint("b", "gpt-5.6-luna", capabilities_blob=caps))
    unrelated = LLMEndpointSpec.from_value(endpoint("current", "gpt-6.2-sol"))
    other_key = LLMEndpointSpec.from_value(endpoint("different", "gpt-5.6-luna", credential_ref="other", capabilities_blob=caps))
    sources = (first, peer, unrelated, other_key)

    def forbidden(*_, **__):
        pytest.fail("strict replay catalogue entered portable policy or provider access")

    monkeypatch.setattr(runtime_module, "compatible_replay_bindings", forbidden)
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    resolver = EndpointResolver(repository=SimpleNamespace(list_enabled=lambda: sources), endpoints=sources)
    runtime = LLMRuntime(resolver, Settings("a"), endpoint_invoker=invoker)
    try:
        assert runtime.model_adapters["a"].native_replay.family == "openai-responses-5.6"
        assert runtime.metadata().replay_compatible_bindings == [
            ["openai_response", "a", "gpt-5.6-sol"],
            ["openai_response", "b", "gpt-5.6-luna"],
            ["openai_response", "old", "gpt-5.6-sol"],
        ]
        before = runtime._native_replay_view
        assert before is not None
        digest = runtime._endpoint_config_digest(first)
        expected = runtime._endpoint_identity_fields(first, replay_bindings=before.selection(first)[1])
        import hashlib
        import json
        assert digest == hashlib.sha256(json.dumps(expected, sort_keys=True, default=str).encode()).hexdigest()
        with monkeypatch.context() as patch:
            patch.setattr(runtime, "_endpoint_identity_fields", forbidden)
            patch.setattr(host.replay_catalogue, "_identity", forbidden)
            assert runtime._endpoint_config_digest(first) == digest
            assert runtime._native_boundary_config_digest(first) == digest
            assert runtime._native_boundary_config_digest(LLMEndpointSpec.from_value(first.to_payload())) == digest
            payload = first.to_payload()
            payload["capabilities_blob"]["catalog_extension"]["n"] = 1.0
            changed = LLMEndpointSpec.from_value(payload)
            assert changed == first
            with pytest.raises(LLMEndpointSpecStaleError):
                runtime._native_boundary_config_digest(changed)
            payload["capabilities_blob"]["catalog_extension"]["n"] = 1
            payload["capabilities_blob"]["catalog_extension"]["zero"] = 0.0
            with pytest.raises(LLMEndpointSpecStaleError):
                runtime._native_boundary_config_digest(LLMEndpointSpec.from_value(payload))
            with pytest.raises(LLMEndpointSpecStaleError):
                before.configuration(first, "drift")
        with pytest.raises(LLMEndpointSpecStaleError):
            before.bindings(replace(first, notes="changed"))
        # Failure to build the candidate cannot replace the published view.
        sources = (first, unrelated, other_key)
        with monkeypatch.context() as patch:
            patch.setattr(host.replay_catalogue, "_compile", lambda _: (1, ()))
            with pytest.raises(LLMTransportError, match="replay catalogue refused"):
                runtime.refresh_llm_endpoints()
            assert runtime._native_replay_view is before
            assert runtime.metadata().replay_compatible_bindings == before.bindings(first)
        with monkeypatch.context() as patch:
            patch.setattr(host.replay_catalogue, "_identity", lambda _: (1, ""))
            with pytest.raises(LLMTransportError, match="configuration identity refused"):
                runtime.refresh_llm_endpoints()
            assert runtime._native_replay_view is before
            assert runtime._endpoint_config_digest(first) == digest
        runtime.refresh_llm_endpoints()
        assert runtime._native_replay_view is not before
        assert runtime.metadata().replay_compatible_bindings == [
            ["openai_response", "a", "gpt-5.6-sol"], ["openai_response", "old", "gpt-5.6-sol"]]
    finally:
        runtime.close()
        host.close()
