"""Cold native model-image policy, compared with the independent Python oracle."""
import pytest

from pal.llm.cache_capabilities import (supports_effort_updates,supports_request_instructions,
    supports_suffix_instructions,supports_turn_scoped_instructions)
from pal.llm.cache_policy import (CacheProfileError,binding_affinity,binding_marker,binding_economic,
    native_cache_affinity,native_generation_marker_policy,native_anthropic_policy,resolve_mode,resolve_dialect,resolve_profile)
from pal.llm.ir import WireShape
from pal.llm.shapes.base import ShapeContext,request_parameter_declared,request_parameter_supported
from pal.llm.native_model_service import NativeModelHost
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
                host.binding_policy("default_assembly",provider=provider,model=model,shape=shape,url=url,capabilities=caps,minimum=111,threshold=222)
            return
        value=host.binding_policy("default_assembly",provider=provider,model=model,shape=shape,url=url,capabilities=caps,minimum=111,threshold=222)
        assert value.mode==mode and value.dialect==dialect.value
        assert value.profile_id==(legacy.profile_id if legacy else "")
        assert binding_affinity(value)==affinity
        assert binding_marker(value,WireShape(shape))==marker
        assert binding_economic(value)==economic
        options=value.wire_options
        assert options["instructions"]==supports_request_instructions(shape,model,url,caps)
        assert options["send_temperature"]==request_parameter_declared(context,"temperature")
        if shape=="openai_response":
            assert options["instructions_are_suffix"]==supports_suffix_instructions(shape,model,url)
            assert options["reasoning_context"]==request_parameter_supported(context,"reasoning.context")
            assert options["send_store"]==request_parameter_supported(context,"store")
            assert options["send_include"]==request_parameter_supported(context,"include")
        if shape in ("openai_response","anthropic_messages"):
            assert options["effort_updates"]==supports_effort_updates(shape,model,url,caps)
        if shape=="anthropic_messages":
            assert options["turn_scoped_instructions"]==supports_turn_scoped_instructions(shape,model,url,caps)
        if context.capabilities.get("sampling_policy") is not None:
            assert options["sampling_policy"]==context.capabilities["sampling_policy"]
    finally:
        host.close()


def test_native_binding_policy_uses_selected_assembly_image(native_module):
    host = NativeModelHost(native_module)
    query = dict(provider="openai", model="gpt-6.2-sol", shape="openai_response",
                 url="https://api.openai.com/v1", capabilities={"prompt_cache": {"mode": "explicit"}},
                 minimum=1024, threshold=1024)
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
                 context_window=endpoint.context_window, capabilities=caps, minimum=1024, threshold=1024)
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
    finally:
        runtime.close()
