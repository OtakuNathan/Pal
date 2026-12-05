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
        assert host.binding_policy("default_assembly", **query) is original
    finally:
        host.close()
