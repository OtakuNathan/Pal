"""Cold native model-image policy, compared with the independent Python oracle."""
import pytest

from pal.llm.cache_capabilities import (supports_effort_updates,supports_request_instructions,
    supports_suffix_instructions,supports_turn_scoped_instructions,
    supports_response_instructions,supports_interaction_instructions)
from pal.llm.cache_policy import (CacheProfileError,binding_affinity,binding_marker,binding_economic,
    native_cache_affinity,native_generation_marker_policy,native_anthropic_policy,resolve_mode,resolve_dialect,resolve_profile)
from pal.llm.ir import WireShape
from pal.llm.shapes.base import ShapeContext,request_parameter_declared,request_parameter_supported
from pal.llm.native_model_service import NativeModelHost
from pal.llm.transport_contracts import LLMTransportError
from tests.declared_endpoint_policy import migrated, paid_cache
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("provider,model,shape,url", [
    ("openai","gpt-6.2-sol","openai_response","https://api.openai.com/v1"),
    ("openrouter","openai/gpt-6.2-astra","openai_response","https://openrouter.ai/api/v1"),
    ("openai","gpt-6.1-terra","openai_completion","https://api.openai.com/v1"),
    ("openrouter","openai/gpt-5.6-sol","openai_completion","https://openrouter.ai/api/v1"),
    ("anthropic","claude-opus-5-5","anthropic_messages","https://api.anthropic.com"),
    ("openrouter","anthropic/claude-opus-5.5","anthropic_messages","https://openrouter.ai/api"),
    ("deepseek","deepseek-v4","openai_completion","https://api.deepseek.com"),
    ("google","gemini-3","gemini_interactions","https://generativelanguage.googleapis.com"),
    ("chatgpt","gpt-6.2-sol","openai_response","https://chatgpt.com/backend-api/codex"),
    ("unknown","fictional","openai_response","https://provider.example"),
])
@pytest.mark.parametrize("cache", [
    {}, {"enabled":False}, {"mode":"implicit"}, {"mode":"explicit"}, {"mode":"hybrid"},
    {"protocol":"general"}, {"protocol":"openai_automatic"},
    {"cache_profile":"openai_explicit_economic_v1"},{"cache_profile":"openrouter_astra_provider_implicit"},
    {"cache_profile":"openrouter_astra_hybrid_anchor"},{"cache_profile":"openrouter_astra_legacy_explicit"},
    {"mode":"explicit","minimum_tokens":300,"net_threshold_tokens":"12","read_multiplier":".05","write_multiplier":1.5},
    {"mode":"explicit","dialect":"none"},{"mode":"invalid"},{"dialect":"none"},
])
def test_native_binding_policy_parity(native_module,provider,model,shape,url,cache):
    host=NativeModelHost(native_module)
    caps={"prompt_cache":cache}
    configured = migrated(model, shape, url, caps)
    try:
        try:
            context=ShapeContext(WireShape(shape),"endpoint",model,provider_id=provider,base_url=url,capabilities=caps)
            mode=resolve_mode(context)
            dialect=resolve_dialect(context)
            legacy=resolve_profile(context)
            marker=native_generation_marker_policy(context)
            economic=native_anthropic_policy(context,minimum=111,threshold=222)
            affinity=(marker.affinity if marker else economic.affinity if economic else native_cache_affinity(context,automatic=True))
        except CacheProfileError:
            with pytest.raises(CacheProfileError):
                host.binding_policy("default_assembly",provider=provider,model=model,shape=shape,url=url,capabilities=configured,minimum=111,threshold=222)
            return
        value=host.binding_policy("default_assembly",provider=provider,model=model,shape=shape,url=url,capabilities=configured,minimum=111,threshold=222)
        assert value.mode==mode and value.dialect==dialect.value
        assert value.profile_id==(legacy.profile_id if legacy else "")
        assert binding_affinity(value)==affinity
        assert binding_marker(value,WireShape(shape))==marker
        assert binding_economic(value)==economic
        options=value.wire_options
        assert options["instructions"]==supports_request_instructions(shape,model,url,caps)
        assert value.instruction_facts(shape) == {
            "supports_request_instructions": supports_request_instructions(shape,model,url,caps),
            "supports_response_instructions": supports_response_instructions(shape,caps),
            "supports_suffix_instructions": supports_suffix_instructions(shape,model,url),
            "supports_turn_scoped_instructions": supports_turn_scoped_instructions(shape,model,url,caps),
            "supports_interaction_instructions": supports_interaction_instructions(shape,model,url,caps),
        }
        assert options["send_temperature"]==request_parameter_declared(context,"temperature")
        if shape=="openai_response":
            assert options["instructions_are_suffix"]==supports_suffix_instructions(shape,model,url)
            assert options["reasoning_context"]==request_parameter_supported(context,"reasoning.context")
            assert options["send_store"]==request_parameter_supported(context,"store")
            assert options["send_include"]==request_parameter_supported(context,"include")
        expected_effort = supports_effort_updates(shape,model,url,caps)
        assert options.get("effort_updates", False) == expected_effort
        assert value.supports_effort_updates == expected_effort
        from pal.llm.effort_updates import can_append
        levels = value.effort_allowed_levels or ("off", "minimal", "low", "medium", "high", "xhigh", "max")
        facts = {"thinking_levels": levels, "supports_effort_updates": expected_effort}
        native_facts = {**facts, "effort_append_from": value.effort_append_from}
        for base in levels:
            for desired in levels:
                assert can_append(native_facts, base, desired) == can_append(facts, base, desired)
        if shape=="anthropic_messages":
            assert options["turn_scoped_instructions"]==supports_turn_scoped_instructions(shape,model,url,caps)
        if context.capabilities.get("sampling_policy") is not None:
            assert options["sampling_policy"]==context.capabilities["sampling_policy"]
    finally:
        host.close()


def test_native_binding_policy_uses_selected_assembly_image(native_module):
    host = NativeModelHost(native_module)
    query = dict(provider="openai", model="gpt-6.2-sol", shape="openai_response",
                 url="https://api.openai.com/v1", capabilities={"prompt_cache": {"mode": "explicit"},
                 "strategy_options": {"standard_input": 272000}}, minimum=1024, threshold=1024)
    try:
        original = host.binding_policy("default_assembly", **query)
        replacement = host.binding_policy("fixture_cache_assembly", **query)
        assert original.mode == "explicit" and original.marker == (False, 52)
        assert replacement.mode == "disabled" and replacement.marker is None
        assert replacement.wire_options["send_temperature"] is False
        assert original.route.standard_input == 272000
        assert replacement.route.physical_window == 777000 and replacement.route.standard_input == 1000
        assert host.binding_policy("default_assembly", **query) is original
    finally:
        host.close()


@pytest.mark.parametrize("model,shape,url,auth,transport", [
    ("gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "api_key_ref", "http"),
    ("gpt-6.1-terra", "openai_response", "https://api.openai.com/v1/", "api_key_ref", "http"),
    ("gpt-6.2-astra", "openai_response", "wss://api.openai.com/v1/responses", "api_key_ref", "websocket"),
    ("gpt-6.2-sol", "openai_response", "https://chatgpt.com/backend-api/codex", "oauth", "websocket"),
    ("gpt-5.6-sol", "openai_response", "https://api.openai.com/v1", "api_key_ref", "http"),
    ("o3-mini", "openai_response", "https://api.openai.com/v1", "api_key_ref", "http"),
    ("gpt-6.2-sol", "openai_completion", "https://api.openai.com/v1", "api_key_ref", "http"),
    ("openai/gpt-6.2-sol", "openai_response", "https://openrouter.ai/api/v1", "api_key_ref", "http"),
    ("openai/gpt-6.1-terra", "openai_completion", "https://openrouter.ai/api/v1/", "api_key_ref", "http"),
    ("anthropic/claude-haiku-5-5", "anthropic_messages", "https://openrouter.ai/api", "api_key_ref", "http"),
    ("claude-haiku-5-5-20260101", "anthropic_messages", "https://api.anthropic.com/v1", "api_key_ref", "http"),
    ("claude-opus-5-5", "anthropic_messages", "https://api.anthropic.com", "api_key_ref", "http"),
    ("claude-fable-5-2", "anthropic_messages", "https://api.anthropic.com", "api_key_ref", "http"),
    ("gemini-3.1-pro-preview", "gemini_interactions", "https://generativelanguage.googleapis.com/v1beta", "api_key_ref", "http"),
    ("gemini-4-carbon", "gemini_interactions", "https://generativelanguage.googleapis.com/v1beta", "api_key_ref", "http"),
    ("deepseek-v4", "openai_completion", "https://api.deepseek.com", "api_key_ref", "http"),
    ("unknown", "openai_response", "https://provider.example/v1", "api_key_ref", "http"),
])
@pytest.mark.parametrize("extra", [
    {}, {"allow_long_context_pricing": True}, {"physical_context_window": 500000},
    {"physical_context_window": 2000000}, {"access_profile": "custom"},
    {"compaction_strategy": "semantic_checkpoint"}, {"compaction_strategy": "openai_responses"},
])
def test_native_auxiliary_route_parity(native_module, model, shape, url, auth, transport, extra):
    from types import SimpleNamespace
    from pal.llm.context_budget import counting_shape, physical_window, provider_input_maximum, standard_input_limit
    from pal.llm.model_adapter import supports_native_compaction

    caps = {"prompt_cache": {"enabled": False}, **extra}
    endpoint = SimpleNamespace(model_id=model, wire_shape=shape, base_url=url, auth_kind=auth,
                               transport=transport, context_window=8000, capabilities_blob=caps)
    query = dict(provider="fixture", model=model, shape=shape, url=url, auth=auth, transport=transport,
                 context_window=endpoint.context_window, minimum=1024, threshold=1024,
                 capabilities=migrated(model, shape, url, caps, auth=auth, transport=transport, window=8000))
    host = NativeModelHost(native_module)
    try:
        strategy = caps.get("compaction_strategy", "auto")
        native_compact = supports_native_compaction(endpoint)
        if strategy == "openai_responses" and not native_compact:
            with pytest.raises(CacheProfileError, match="compact route"):
                host.binding_policy("default_assembly", **query)
            return
        route = host.binding_policy("default_assembly", **query).route
        assert route.counter == counting_shape(endpoint)
        expected = ("openai_responses" if native_compact else "semantic_checkpoint") if strategy == "auto" else strategy
        assert route.compact == expected
        assert route.physical_window == physical_window(endpoint)
        assert route.max_input == provider_input_maximum(endpoint)
        assert route.standard_input == standard_input_limit(endpoint)
    finally:
        host.close()


def test_runtime_applies_selected_assembly_auxiliary_route(native_module, monkeypatch, tmp_path):
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import Settings, endpoint

    def forbidden(*args, **kwargs):
        pytest.fail("strict runtime must not evaluate a portable route policy or request credentials")

    for name in ("pal.llm.model_adapter.counting_shape", "pal.llm.model_adapter.supports_native_compaction",
                 "pal.llm.runtime.physical_window", "pal.llm.runtime.provider_input_maximum", "pal.llm.runtime.standard_input_limit"):
        monkeypatch.setattr(name, forbidden)
    spec = endpoint("selected", "gpt-6.2-sol", capabilities_blob={"native_model": {
        "assembly": "fixture_cache_assembly", "replay_contract": "fixture-v1"}})
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
                                   native_model_host=host, native_model_required=True, native_model_auto=True,
                                   native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings("selected"), endpoint_invoker=invoker)
    try:
        adapter = runtime.model_adapters[spec.endpoint_id]
        assert adapter.input_counter is None and adapter.compaction_strategy == "semantic_checkpoint"
        assert runtime._route_standard_input(spec) == 1000
        assert runtime._route_physical_window(spec) == 777000
        assert runtime._route_max_input(spec) == 700000
        assert runtime._target_input_budget(spec, 1024) == 1000
        assert adapter.native_policy.cold.history.reasoning_context
        assert adapter.native_policy.cold.recovery == (True, 8192, 2)
        metadata = runtime.metadata(preferred_endpoint_id="selected").to_payload()
        assert metadata["max_output_tokens_upper_limit"] == 8192
        assert not metadata["supports_request_instructions"]
    finally:
        runtime.close()


# Reviewed model families currently deployed by Pal. Keep this table independent
# of the runtime DB; it is a reproducible, credential-free contract fixture.
_FIVE = ("low", "medium", "high", "xhigh", "max")
_GLM = ("low", "high", "max")
_CURRENT_THINK_ROUTES = [
    ("openai", model, "openai_response", "https://api.openai.com/v1", "default_assembly", _FIVE)
    for model in ("gpt-6-luna", "gpt-6.1-terra", "gpt-6.2-astra", "gpt-6.2-sol")
] + [
    ("chatgpt", model, "openai_response", "https://chatgpt.com/backend-api/codex", "chatgpt_assembly", _FIVE)
    for model in ("gpt-6-luna", "gpt-6.2-astra", "gpt-6.2-sol")
] + [
    ("openrouter", "openai/" + model, "openai_response", "https://openrouter.ai/api/v1", "default_assembly",
     ("off", *_FIVE) if model in ("gpt-6-luna", "gpt-6-sol", "gpt-6.1-terra") else _FIVE)
    for model in ("gpt-6-luna", "gpt-6-sol", "gpt-6.1-terra", "gpt-6.2-astra", "gpt-6.2-sol")
] + [
    ("openrouter", "anthropic/claude-opus-5.5", "anthropic_messages", "https://openrouter.ai/api", "default_assembly", _FIVE),
    ("deepseek", "deepseek-flash", "anthropic_messages", "https://api.deepseek.com/anthropic", "deepseek_assembly", ("off", *_GLM)),
    ("deepseek", "deepseek-v4.1-pro", "anthropic_messages", "https://api.deepseek.com/anthropic", "deepseek_assembly", _GLM),
    ("bigmodel", "glm-5.3-flash", "openai_completion", "https://open.bigmodel.cn/api/paas/v4", "default_assembly", _GLM),
    ("bigmodel", "glm-5.4", "anthropic_messages", "https://open.bigmodel.cn/api/anthropic", "default_assembly", _GLM),
    ("zai", "glm-5.3-flash", "openai_completion", "https://api.z.ai/api/paas/v4", "default_assembly", _GLM),
    ("zai", "glm-5.4", "openai_completion", "https://api.z.ai/api/paas/v4", "default_assembly", _GLM),
] + [
    ("google", model, "gemini_interactions", "https://generativelanguage.googleapis.com/v1beta", "gemini_assembly",
     ("low", "medium", "high") if model.endswith("carbon") else ("low", "medium", "high", "xhigh"))
    for model in ("gemini-4-carbon", "gemini-4-hydrogen", "gemini-4-neon")
]


@pytest.mark.parametrize("provider,model,shape,url,assembly,levels", _CURRENT_THINK_ROUTES)
def test_current_model_thinking_policy_against_portable_oracle(native_module, provider, model, shape, url, assembly, levels):
    from pal.llm.effort_updates import can_append

    host = NativeModelHost(native_module)
    try:
        caps = {"prompt_cache": {"enabled": False}}
        if provider == "chatgpt":
            caps["access_profile"] = "chatgpt_subscription"
        value = host.binding_policy(assembly, provider=provider, model=model, shape=shape, url=url,
            capabilities={**caps, "strategy_options": {"effort_allowed_levels": list(levels),
                          "effort_updates": supports_effort_updates(shape, model, url, caps)}},
            minimum=1024, threshold=1024,
            auth="oauth" if provider == "chatgpt" else "api_key_ref",
            transport="websocket" if provider == "chatgpt" else "http")
        assert value.effort_allowed_levels is not None and set(levels) <= set(value.effort_allowed_levels)
        portable = {"thinking_levels": levels, "supports_effort_updates": supports_effort_updates(shape, model, url, caps)}
        native = {**portable, "supports_effort_updates": value.supports_effort_updates,
                  "effort_append_from": value.effort_append_from}
        assert native["supports_effort_updates"] == portable["supports_effort_updates"]
        for base in levels:
            for wanted in levels:
                assert can_append(native, base, wanted) == can_append(portable, base, wanted)
    finally:
        host.close()


def test_strict_endpoint_policy_is_owned_by_selected_image(native_module):
    from pal.llm.cache_policy import CacheProfileError

    host = NativeModelHost(native_module)
    try:
        def query(assembly="default_assembly", **changes):
            args = dict(provider="openai", model="gpt-6.2-sol", shape="openai_response",
                        url="https://api.openai.com/v1", capabilities={"prompt_cache": {"enabled": False}},
                        minimum=1024, threshold=1024, auth="api_key_ref", transport="http",
                        strict_endpoint=True, credential_ref="SYNTHETIC_FIXTURE")
            args.update(changes)
            return host.binding_policy(assembly, **args)

        assert query().mode == "disabled"
        with pytest.raises(CacheProfileError, match="unsupported native endpoint capability"):
            query(capabilities={"future_provider_extension": True})
        # The old non-strict descriptor is still a separate comparison
        # surface. A cached receipt for it cannot authorize the strict route.
        query(capabilities={"future_provider_extension": True}, strict_endpoint=False)
        with pytest.raises(CacheProfileError, match="unsupported native endpoint capability"):
            query(capabilities={"future_provider_extension": True})
        with pytest.raises(CacheProfileError, match="access or continuation"):
            query(transport="websocket")
        gemini = dict(provider="google", model="gemini-fixture", shape="gemini_interactions",
                      url="https://generativelanguage.googleapis.com/v1beta",
                      capabilities={"prompt_cache": {"enabled": False}, "continuation_mode": "auto"})
        with pytest.raises(CacheProfileError, match="access or continuation"):
            query(**gemini)
        assert query("gemini_assembly", **gemini).mode == "disabled"
        assert query(**{**gemini, "capabilities": {"continuation_mode": "full", "prompt_cache": {"enabled": False}}}).mode == "disabled"
        subscription = dict(provider="chatgpt", auth="oauth", transport="websocket",
                            credential_ref="pal.chatgpt:fixture", capabilities={"access_profile": "openai_chatgpt",
                                "prompt_cache": {"enabled": False}})
        with pytest.raises(CacheProfileError, match="access or continuation"):
            query(**subscription)
        assert query("chatgpt_assembly", **subscription).mode == "disabled"
        with pytest.raises(CacheProfileError, match="access or continuation"):
            query("chatgpt_assembly", **{**subscription, "credential_ref": "wrong:fixture"})
    finally:
        host.close()


@pytest.mark.parametrize("provider,model,shape,url", [
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1"),
    ("openai", "gpt-6.1-terra", "openai_completion", "https://api.openai.com/v1"),
    ("anthropic", "claude-opus-5-5", "anthropic_messages", "https://api.anthropic.com"),
    ("openrouter", "anthropic/claude-opus-5.5", "anthropic_messages", "https://openrouter.ai/api"),
    ("google", "gemini-3", "gemini_interactions", "https://generativelanguage.googleapis.com"),
])
@pytest.mark.parametrize("mode", ["auto", "chronological", "turn_scoped", "interaction"])
def test_instruction_metadata_comes_from_bound_native_flags(native_module, provider, model, shape, url, mode):
    host = NativeModelHost(native_module)
    caps = {"request_instruction_mode": mode}
    try:
        policy = host.binding_policy("default_assembly", provider=provider, model=model, shape=shape,
                                     url=url, capabilities=migrated(model, shape, url, caps), minimum=1024, threshold=1024)
        assert policy.instruction_facts(shape) == {
            "supports_request_instructions": supports_request_instructions(shape, model, url, caps),
            "supports_response_instructions": supports_response_instructions(shape, caps),
            "supports_suffix_instructions": mode != "chronological" and supports_suffix_instructions(shape, model, url),
            "supports_turn_scoped_instructions": supports_turn_scoped_instructions(shape, model, url, caps),
            "supports_interaction_instructions": supports_interaction_instructions(shape, model, url, caps),
        }
    finally:
        host.close()


def test_strict_metadata_uses_native_policy_without_python_model_presets(native_module, monkeypatch, tmp_path):
    from dataclasses import replace
    from pal.llm import cache_capabilities
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import Settings, endpoint

    def forbidden(*args, **kwargs):
        pytest.fail("read-only strict metadata entered portable model policy or credential access")

    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    spec = endpoint("policy", "gpt-6.2-sol", base_url="https://api.openai.com/v1",
                    capabilities_blob={"prompt_cache": {"enabled": False}})
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings(active="policy"), endpoint_invoker=invoker)
    try:
        admitted = invoker.model_binding_policy(spec, {}, require_hook=False)
        expected = admitted.instruction_facts(spec.wire_shape)
        for name in expected:
            monkeypatch.setattr(cache_capabilities, name, forbidden)
        monkeypatch.setattr(cache_capabilities, "supports_effort_updates", forbidden)
        metadata = runtime.metadata(preferred_endpoint_id="policy").to_payload()
        assert {name: metadata[name] for name in expected} == expected
        assert metadata["supports_effort_updates"] == admitted.supports_effort_updates
        assert metadata["effort_append_from"] == dict(admitted.effort_append_from)

        # Published metadata cannot be changed by re-entering a warm
        # policy query. Rebinding is the explicit catalogue transaction.
        monkeypatch.setattr(invoker, "model_binding_policy", forbidden)
        metadata = runtime.metadata(preferred_endpoint_id="policy").to_payload()
        assert {name: metadata[name] for name in expected} == expected
        assert runtime.model_adapters["policy"].native_policy.cold is not None
    finally:
        runtime.close()


@pytest.mark.parametrize("raw_recovery,expected_upper,expected_attempts", [
    ({"enabled": True, "upper_limit": None, "max_continuations": None}, 0, 7),
    ({"enabled": True, "upper_limit": 32768, "max_continuations": "bad"}, 32768, 7),
    ({"enabled": True}, 16384, 2),
])
def test_strict_catalogue_publishes_cold_so_recovery_and_history(native_module, monkeypatch, tmp_path,
                                                               raw_recovery, expected_upper, expected_attempts):
    import json
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.native_settings import NativeRuntimeSettingsRepository
    from pal.llm.output_recovery import recovery_rules
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import endpoint
    from tests.test_native_model_settings import prepare_database

    def forbidden(*args, **kwargs):
        pytest.fail("strict real catalogue re-entered portable policy or provider access")

    spec = endpoint("selected", "gpt-6.2-sol", capabilities_blob={
        "max_output_recovery": raw_recovery, "max_output_recovery_attempts": 2,
        "max_output_tokens_upper_limit": 16384, "reasoning_context": "current_turn",
    })
    expected = recovery_rules(spec, default_attempts=7)
    assert expected == (True, 4096, expected_upper, expected_attempts)
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "settings.sqlite"))
    settings.set_active_llm_endpoint_id("selected")
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_required=True, native_model_auto=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    rows = []
    configure = host.configure_catalog
    def capture(generation, values):
        rows.extend(values)
        return configure(generation, values)
    monkeypatch.setattr(host, "configure_catalog", capture)
    monkeypatch.setattr("pal.llm.runtime.recovery_rules", forbidden)
    monkeypatch.setattr("pal.llm.runtime.endpoint_output_upper_limit", forbidden)
    monkeypatch.setattr("pal.llm.runtime.native_history_admission", forbidden)
    monkeypatch.setattr(LLMRuntime, "_portable_instruction_facts", forbidden)
    with monkeypatch.context() as patch:
        # The diagnostic C++ -> Python row exporter must not participate
        # in the actual selected catalogue publication.
        patch.setattr(host, "_catalogue_facts", forbidden)
        runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), settings,
                             config=RuntimeConfig(runtime_root=tmp_path, llm_max_output_recovery_attempts=7),
                             endpoint_invoker=invoker)
    try:
        cold = runtime.model_adapters["selected"].native_policy.cold
        assert cold.recovery == (True, expected_upper, expected_attempts)
        assert rows[0][0] == "native-cold.v1"
        row = host.inspect_catalogue_row(rows[0])
        assert row[9][1] == cold.reasoning_context == 2
        assert row[11] == cold.history.wire()
        assert row[13] == expected
        assert row[15][0] == cold.instructions
        presentation = json.loads(row[15][3])
        assert presentation["max_output_tokens_upper_limit"] == (str(expected_upper) if expected_upper else None)
        assert runtime.metadata().max_output_tokens_upper_limit == (expected_upper or None)
        published, generation = runtime._native_replay_view, runtime.cache_profile_generation
        from pal.llm.native_model_service import NativeCatalogCode
        command = rows[0][1]
        rejected = ("native-cold.v1", (*command[:3], "[]", *command[4:]))
        # Even when an earlier row compiled, refusal must not publish a
        # partial catalogue or retire a current keepalive/transport.
        refusal = host.configure_catalog(generation, (rows[0], rejected))
        assert refusal.code is NativeCatalogCode.COMPILE
        assert refusal.generation == generation and refusal.before == refusal.count == 1
        assert not refusal.keepalive_cleared and not refusal.transports_retired
        assert host.configure_catalog(generation + 1, (rejected,)).code is NativeCatalogCode.STALE
        with monkeypatch.context() as patch:
            patch.setattr(host, "_catalogue_facts", forbidden)
            patch.setattr(host, "catalogue_facts_input", lambda *a, **kw: rejected)
            with pytest.raises(LLMTransportError, match="catalogue facts refused"):
                runtime.refresh_llm_endpoints()
            assert runtime._native_replay_view is published
            assert runtime.cache_profile_generation == generation
            assert runtime.metadata().max_output_tokens_upper_limit == (expected_upper or None)
        with monkeypatch.context() as patch:
            patch.setattr(host, "_catalogue_facts", forbidden)
            runtime.refresh_llm_endpoints()
            assert runtime.cache_profile_generation > generation
    finally:
        runtime.close()


def test_strict_catalogue_refuses_missing_cold_policy_without_publishing(native_module, monkeypatch, tmp_path):
    from dataclasses import replace
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import Settings, endpoint

    def forbidden(*args, **kwargs):
        pytest.fail("cold descriptor refusal must not contact a provider")

    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    source = endpoint("selected", "gpt-6.2-sol")
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_required=True, native_model_auto=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(source,)), Settings("selected"), endpoint_invoker=invoker)
    try:
        published = runtime._native_replay_view
        adapter = runtime.model_adapters["selected"]
        original = host.bound_binding_policy
        def missing(*args, **kwargs):
            return replace(original(*args, **kwargs), cold=None)
        monkeypatch.setattr(host, "bound_binding_policy", missing)
        with pytest.raises(LLMTransportError, match="omitted its cold policy"):
            runtime.refresh_llm_endpoints()
        assert runtime._native_replay_view is published
        assert runtime.model_adapters["selected"] is adapter
    finally:
        runtime.close()


def test_native_catalogue_facts_codec_preserves_exact_presentation_and_rejects_bad_rows(native_module, monkeypatch, tmp_path):
    import json
    from pal.llm.cache_reminder import reminder_binding
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import Settings, endpoint

    def forbidden(*args, **kwargs):
        pytest.fail("catalogue compilation must not access credentials")

    spec = LLMEndpointSpec.from_value(endpoint("selected", "gpt-6.2-sol", provider="Ünicode",
        capabilities_blob={"catalog_extension": {"wide": 10 ** 400, "text": "汉字🚀"}, "prompt_cache": {"enabled": False}}))
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_required=True, native_model_auto=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings("selected"), endpoint_invoker=invoker)
    try:
        view = runtime._native_replay_view
        adapter = runtime.model_adapters["selected"]
        digest = view.configuration(spec, adapter.identity)
        _, bindings, aliases = view.selection(spec)
        seen = []
        compiler = host._catalogue_facts
        def capture(command):
            seen.append(command)
            return compiler(command)
        monkeypatch.setattr(host, "_catalogue_facts", capture)
        row = host.compile_catalogue_facts(spec, adapter.native_policy, digest=digest,
            origin=runtime.route_identity(spec), bindings=bindings, aliases=aliases, direct=True)
        assert row[14][4] == reminder_binding(endpoint_id=spec.endpoint_id, model_id=spec.model_id,
            provider_id=spec.provider, wire_shape=spec.wire_shape, base_url=spec.base_url)
        document = json.loads(row[15][3])
        assert json.loads(document["capabilities_wire"]) == spec.to_payload()["capabilities_blob"]
        assert document["priority"] == str(spec.priority)
        assert row[8][4] == bindings and row[15][2] == bindings
        command = seen[0]
        assert native_module.compile_model_catalogue_facts(command) == (0, row)
        assert native_module.compile_model_catalogue_facts(("bad",)) == (1, None)
        payload = dict(command[0], supports_tools=1)
        assert native_module.compile_model_catalogue_facts((payload, *command[1:])) == (1, None)
        identity = command[5]
        assert native_module.compile_model_catalogue_facts((*command[:5], (*identity[:2], (), identity[3]), command[6])) == (1, None)
        assert native_module.compile_model_catalogue_facts((*command[:3], "[]", *command[4:])) == (1, None)
    finally:
        runtime.close()


def test_strict_mount_consumes_selected_so_options_and_reuses_pin(native_module, monkeypatch, tmp_path):
    import json
    from dataclasses import replace
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import LLMRequestIR, GenerationPolicyIR
    from pal.llm.native_model_invocation import NativeProjectionBridge, _native_config
    from pal.llm.runtime import LLMRuntime, EndpointResolver
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import Settings, endpoint

    def forbidden(*args, **kwargs):
        pytest.fail("strict cold mount re-entered portable policy or credentials")

    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    spec = endpoint("mount", "gpt-6.2-sol", capabilities_blob={"prompt_cache": {"mode": "explicit", **paid_cache()},
                    "compaction_strategy": "openai_responses"})
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_required=True, native_model_auto=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings("mount"), endpoint_invoker=invoker)
    try:
        for name in ("binding_marker", "binding_affinity"):
            monkeypatch.setattr(f"pal.llm.cache_policy.{name}", forbidden)
        for name in ("anthropic_keepalive_supported", "marker_keepalive_supported"):
            monkeypatch.setattr(f"pal.llm.native_model_invocation.{name}", forbidden)
        captured = []
        prepare = host.prepare_endpoint_plan
        def observe(config):
            captured.append(config)
            return prepare(config)
        monkeypatch.setattr(host, "prepare_endpoint_plan", observe)
        bound = invoker._binding(spec)
        request = LLMRequestIR((), (), GenerationPolicyIR(128), logical_scope_id="one")
        first = _native_config(host, bound, request)
        assert _native_config(host, bound, replace(request, logical_scope_id="two")) is first
        assert _native_config(host, bound, request, auxiliary=True) is first
        assert len(captured) == 1
        config = captured[0]
        assert not config.options and config.options_wire is not None
        options = json.loads(config.options_wire)
        cold = runtime.model_adapters["mount"].native_policy.cold
        assert options == json.loads(cold.mount_options)
        assert options["api_key_access"]["environment"] == spec.credential_ref
        assert options["api_key_access"]["header"] == "Authorization"
        assert options["cache_marker_policy"]["mode"] == "explicit"
        assert options["response_keepalive"]
        with pytest.raises(LLMTransportError, match="competing mount option sources"):
            host.prepare_endpoint_plan(replace(config, options={"vision": True}))
        if cold.compact_scope:
            detached = replace(request, logical_scope_id="", metadata={"prompt_cache_scope_id": "detached"})
            assert _native_config(host, bound, detached) is not first
            assert json.loads(captured[-1].options_wire)["compact_cache_marker_policy"]["empty_scope"] == "detached"
    finally:
        runtime.close()


def test_native_mount_overlay_rejects_conflicting_replay_and_preserves_cold_flags(native_module):
    import json
    origin = "a" * 64
    target = ("shape", "endpoint", "model")
    peer = ("shape", "old", "model")
    base = json.dumps({"vision": True, "response_keepalive": True,
                       "compact_cache_marker_policy": {"empty_scope": "pal:resident"}})
    command = (base, target, origin, (target, peer), (("old", origin),), "detached", False, False)
    code, wire = native_module.compile_model_mount_options(command)
    assert code == 0
    assert json.loads(wire) == {"vision": True, "compact_cache_marker_policy": {"empty_scope": "detached"},
                                "replay_bindings": [list(peer)], "replay_aliases": ["old"]}
    malformed = json.dumps({"compact_cache_marker_policy": {"empty_scope": 1}})
    assert native_module.compile_model_mount_options((malformed, *command[1:])) == (1, "")
    conflict = json.dumps({"replay_bindings": [["shape", "foreign", "model"]]})
    assert native_module.compile_model_mount_options((conflict, *command[1:])) == (2, "")
    assert native_module.compile_model_mount_options(("bad",)) == (1, "")


@pytest.mark.parametrize("provider,model,shape,url,assembly,levels,cache", [
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "default_assembly", ("low", "high"), {"mode": "explicit"}),
    ("openrouter", "openai/gpt-6.2-astra", "openai_response", "https://openrouter.ai/api/v1", "default_assembly", ("low", "high"), {"mode": "implicit"}),
    ("openai", "gpt-6.1-terra", "openai_completion", "https://api.openai.com/v1", "default_assembly", ("low", "high"), {"enabled": False}),
    ("zai", "glm-5.4", "openai_completion", "https://api.z.ai/api/paas/v4", "default_assembly", _GLM, {"mode": "implicit"}),
    ("anthropic", "claude-opus-5-5", "anthropic_messages", "https://api.anthropic.com", "default_assembly", ("low", "high"), {"mode": "explicit"}),
    ("deepseek", "deepseek-flash", "anthropic_messages", "https://api.deepseek.com/anthropic", "deepseek_assembly", _GLM, {"enabled": False}),
    ("google", "gemini-4-carbon", "gemini_interactions", "https://generativelanguage.googleapis.com/v1beta", "gemini_assembly", ("low", "medium", "high"), {"enabled": False}),
    ("chatgpt", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "chatgpt_assembly", ("low", "high"), {"enabled": False}),
])
def test_selected_cold_mount_matrix_no_submission(native_module, monkeypatch, tmp_path,
        provider, model, shape, url, assembly, levels, cache):
    """All shape bindings consume their selected declarations, not a Python reconstruction."""
    import json
    from dataclasses import replace
    from pal.llm.chatgpt import PROFILE
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import LLMRequestIR, GenerationPolicyIR
    from pal.llm.native_model_invocation import NativeProjectionBridge, _native_config, native_binding_policy
    from pal.llm.replay_compatibility import REPLAY_BINDINGS_KEY
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import endpoint

    def forbidden(*args, **kwargs):
        pytest.fail("cold mount preparation tried portable policy or live credential resolution")

    subscription = provider == "chatgpt"
    caps = {"prompt_cache": cache, "native_model": {"assembly": assembly, "replay_contract": "fixture.v1"}}
    if subscription:
        caps["access_profile"] = PROFILE
    spec = endpoint("mount", model, provider=provider, wire_shape=shape, base_url=url,
        auth_kind="oauth" if subscription else "api_key_ref",
        credential_ref="pal.chatgpt:fixture" if subscription else "MOUNT_FIXTURE_KEY",
        transport="websocket" if subscription else "http",
        thinking_levels_blob=levels, default_thinking_level=levels[0], capabilities_blob=caps)
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    try:
        invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
            native_model_host=host, native_model_auto=True, native_model_required=True,
            native_projection_bridge=NativeProjectionBridge(host, direct=True))
        binding = invoker._binding(spec)
        cold = native_binding_policy(host, binding, {}, observe_cold=True).cold
        assert cold is not None
        actual = []
        prepare = host.prepare_endpoint_plan
        def capture(config):
            actual.append(config)
            return prepare(config)
        monkeypatch.setattr(host, "prepare_endpoint_plan", capture)
        for name in ("binding_marker", "binding_affinity"):
            monkeypatch.setattr(f"pal.llm.cache_policy.{name}", forbidden)
        request = LLMRequestIR((), (), GenerationPolicyIR(128), logical_scope_id="resident")
        first = _native_config(host, binding, request)
        options = json.loads(actual[-1].options_wire)
        assert options == json.loads(cold.mount_options)
        assert actual[-1].model_assembly == assembly
        assert _native_config(host, binding, request) is first
        assert len(actual) == 1

        # The scope and replay values form a different immutable plan.
        peer = (shape, "peer", model)
        with_replay = replace(request, metadata={REPLAY_BINDINGS_KEY: [peer]})
        replay_plan = _native_config(host, binding, with_replay)
        assert replay_plan is not first
        replay_options = json.loads(actual[-1].options_wire)
        assert replay_options == {**options, "replay_bindings": [list(peer)]}
        assert _native_config(host, binding, with_replay) is replay_plan
        assert len(actual) == 2

        if provider == "deepseek":
            # This image does not declare an explicit marker mode. A
            # refused selected policy cannot replace its last valid plan.
            invalid = replace(request, metadata={
                "cache_policy_selection": {"mode": "explicit"},
            })
            with pytest.raises(CacheProfileError, match="cache mode unavailable"):
                _native_config(host, binding, invalid)
            assert _native_config(host, binding, with_replay) is replay_plan
            assert len(actual) == 2

        if cache.get("enabled") is not False:
            selection = {"cache_policy_selection": {"enabled": False}}
            selected = native_binding_policy(host, binding, selection, observe_cold=True).cold
            assert selected is not None
            changed = _native_config(host, binding, replace(request, metadata=selection))
            assert changed is not first
            assert json.loads(actual[-1].options_wire) == json.loads(selected.mount_options)
            # Per-endpoint pins retain only the current configuration.
            # Switching back must restore exact options, not the old pin.
            restored = _native_config(host, binding, request)
            assert json.loads(actual[-1].options_wire) == options
            assert _native_config(host, binding, request) is restored
    finally:
        host.close()


@pytest.mark.parametrize("provider,model,shape,url,assembly,capabilities,expected_error", [
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "default_assembly",
     {"continuation_mode": "unknown"}, "continuation mode"),
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "default_assembly",
     {"continuation_mode": None}, "continuation mode"),
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "default_assembly",
     {"request_instruction_mode": 1}, "instruction mode"),
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "default_assembly",
     {"request_instruction_mode": "unknown"}, "instruction mode"),
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "default_assembly",
     {"request_instruction_mode": "interaction"}, "instruction mode"),
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "default_assembly",
     {"request_instruction_mode": "turn_scoped"}, "instruction mode"),
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "default_assembly",
     {"sampling_policy": "unknown"}, "sampling policy"),
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "default_assembly",
     {"reasoning_context": "unknown"}, "reasoning context"),
    ("anthropic", "claude-opus-5-5", "anthropic_messages", "https://api.anthropic.com", "default_assembly",
     {"sampling_policy": "supported"}, "sampling policy"),
    ("anthropic", "claude-opus-5-5", "anthropic_messages", "https://api.anthropic.com", "default_assembly",
     {"request_instruction_mode": "turn_scoped"}, None),
    ("google", "gemini-4-carbon", "gemini_interactions", "https://generativelanguage.googleapis.com/v1beta", "gemini_assembly",
     {"request_instruction_mode": "interaction"}, None),
    ("google", "gemini-4-carbon", "gemini_interactions", "https://generativelanguage.googleapis.com/v1beta", "gemini_assembly",
     {"request_instruction_mode": "turn_scoped"}, "instruction mode"),
    ("openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "default_assembly",
     {"reasoning_context": None, "sampling_policy": None, "continuation_mode": "full"}, None),
    ("openai", "gpt-6.1-terra", "openai_completion", "https://api.openai.com/v1", "default_assembly",
     {"reasoning_context": None, "continuation_mode": "full", "compaction_strategy": "semantic_checkpoint"}, None),
    ("anthropic", "claude-opus-5-5", "anthropic_messages", "https://api.anthropic.com", "default_assembly",
     {"reasoning_context": None, "sampling_policy": None, "continuation_mode": "auto", "compaction_strategy": "semantic_checkpoint"}, None),
    ("google", "gemini-4-carbon", "gemini_interactions", "https://generativelanguage.googleapis.com/v1beta", "gemini_assembly",
     {"reasoning_context": None, "continuation_mode": "auto", "compaction_strategy": "semantic_checkpoint"}, None),
])
def test_strict_image_refuses_invalid_cold_strategy_declarations(native_module,
        provider, model, shape, url, assembly, capabilities, expected_error):
    from pal.llm.endpoint_spec import LLMEndpointSpec, LLMEndpointSpecError
    from tests.test_model_switch import endpoint

    host = NativeModelHost(native_module)
    caps = {"prompt_cache": {"enabled": False}, **capabilities}
    spec = endpoint("declaration", model, provider=provider, wire_shape=shape, base_url=url, capabilities_blob=caps)
    try:
        def describe():
            return host.binding_policy(assembly, provider=provider, model=model, shape=shape, url=url,
                capabilities=caps, minimum=1024, threshold=1024, strict_endpoint=True,
                credential_ref="DECLARATION_FIXTURE")
        if expected_error is not None:
            with pytest.raises(LLMEndpointSpecError):
                LLMEndpointSpec.from_value(spec)
            with pytest.raises(CacheProfileError, match=expected_error):
                describe()
            assert not host._binding_policies
        else:
            assert LLMEndpointSpec.from_value(spec)._validated
            assert describe().mode == "disabled"
    finally:
        host.close()


def test_native_explicit_turn_scope_does_not_require_the_legacy_gateway_allowlist(native_module):
    from pal.llm.endpoint_spec import LLMEndpointSpec, LLMEndpointSpecError
    from tests.test_model_switch import endpoint

    shape, url, model = "anthropic_messages", "https://gateway.invalid", "claude-opus-5-5"
    caps = {"prompt_cache": {"enabled": False}, "request_instruction_mode": "turn_scoped"}
    with pytest.raises(LLMEndpointSpecError):
        LLMEndpointSpec.from_value(endpoint("declaration", model, provider="anthropic", wire_shape=shape,
                                            base_url=url, capabilities_blob=caps))
    host = NativeModelHost(native_module)
    try:
        for mode, allowed in (("turn_scoped", True), ("auto", False), ("chronological", False)):
            policy = host.binding_policy("default_assembly", provider="anthropic", model=model, shape=shape,
                url=url, capabilities={**caps, "request_instruction_mode": mode}, minimum=1024, threshold=1024,
                strict_endpoint=True, credential_ref="DECLARATION_FIXTURE")
            assert policy.instruction_facts(shape)["supports_turn_scoped_instructions"] is allowed
    finally:
        host.close()
