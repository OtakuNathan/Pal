"""Model-image lifetime descriptors and native reminder observations."""
from dataclasses import replace
from types import SimpleNamespace

import pytest

from pal.llm import cache_reminder
from pal.llm.cache_capabilities import keepalive_profile
from pal.llm.cache_reminder import CacheReminderBasis, CacheReminderTracker, NativeCacheReminderTracker, reminder_ttl
from pal.llm.ir import LLMUsageIR
from pal.llm.native_model_service import NativeModelHost
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_cache_keepalive import usage
from tests.declared_endpoint_policy import paid_cache


@pytest.mark.parametrize("provider,model,shape,url,assembly", [
    ("openai","gpt-6.2-sol","openai_response","https://api.openai.com/v1/","default_assembly"),
    ("openrouter","openai/gpt-6.2-astra","openai_response","https://openrouter.ai/api/v1","default_assembly"),
    ("openai","gpt-6.1-terra","openai_response","https://api.openai.com/v1","default_assembly"),
    ("openai","gpt-6-luna","openai_response","https://api.openai.com/v1","default_assembly"),
    ("openai","gpt-6-astra","openai_response","https://api.openai.com/v1","default_assembly"),
    ("anthropic","claude-opus-5-5","anthropic_messages","https://api.anthropic.com","default_assembly"),
    ("openrouter","anthropic/claude-opus-5.5-20260102","anthropic_messages","https://openrouter.ai/api","default_assembly"),
    ("deepseek","deepseek-v4","openai_completion","https://api.deepseek.com","deepseek_assembly"),
    ("gemini","gemini-3","gemini_interactions","https://generativelanguage.googleapis.com","gemini_assembly"),
    ("chatgpt","gpt-6.2-sol","openai_response","https://chatgpt.com/backend-api/codex","chatgpt_assembly"),
    ("unknown","fictional","openai_response","https://api.openai.com/v1","default_assembly"),
])
@pytest.mark.parametrize("ttls,override,general", [
    ((),None,False),((),None,True),(("30m",),None,False),(("5m","1h"),None,False),
    (("1h",),180,False),(("5m",),900,False),
])
def test_model_lifetime_descriptor_matches_portable(native_module, provider, model, shape, url, assembly, ttls, override, general):
    host=NativeModelHost(native_module)
    try:
        spec=SimpleNamespace(auth_kind="api_key_ref",transport="http",base_url=url,model_id=model,wire_shape=shape,capabilities_blob={})
        profile=keepalive_profile(spec,ttls)
        expected=None if profile is None else (profile.read_multiplier, profile.write_multiplier, profile.output_multiplier,
            profile.input_price, profile.ttl_seconds, profile.output_limit)
        value=host.cache_lifetime(assembly,provider=provider,model=model,shape=shape,url=url,auth="api_key_ref",transport="http",
            requested_ttls=ttls,reminder_ttl=override,general=general,cache_options=paid_cache(model,shape,url))
        assert (value.ttl_seconds,value.ttl_source)==reminder_ttl(provider,model,requested_ttls=ttls,ttl_seconds=override,general=general)
        assert value.paid==expected
    finally:
        host.close()


def test_native_reminder_deduplicates_exact_epochs_and_evicts_by_recency(native_module, monkeypatch):
    host=NativeModelHost(native_module)
    clock=[100.]
    monkeypatch.setattr(cache_reminder,"time",SimpleNamespace(monotonic=lambda:clock[0]))
    native,portable=NativeCacheReminderTracker(host),CacheReminderTracker()
    stores=(native,portable)
    def basis(scope,epoch,planned):
        return CacheReminderBasis(scope,"binding","ep","model","provider",1800,"request_cache_ttl",51,planned,epoch)
    def record(value,usage_value):
        for store in stores: store.record_success(value,usage_value,maximum=2)
    def snapshot(scope):
        values=[store.snapshot(logical_scope_id=scope,binding="binding") for store in stores]
        for value in values:
            value.pop("response_returned_at",None)
        assert values[0]==values[1]
        return values[0]
    try:
        record(basis("a","one",100.),usage(40000))
        assert snapshot("a")["tokens_source"]=="provider_usage"
        clock[0]=110.
        record(basis("a","one",100.),LLMUsageIR())
        record(basis("a","older",99.),LLMUsageIR())
        assert snapshot("a")["anchor_epoch"]=="one"
        record(basis("b","two",110.),LLMUsageIR())
        assert snapshot("b")["context_tokens"]==51
        clock[0]=200.
        for store in stores:
            store.renew("one",started_at=clock[0])
            store.renew("unknown",started_at=clock[0])
        clock[0]=1950.
        assert snapshot("a")["eligible"]
        assert not snapshot("b")["eligible"]
        record(basis("c","three",1950.),LLMUsageIR())
        assert snapshot("a")["reason"]=="no_successful_response"
        assert snapshot("b")["reason"]=="estimated_lifetime_elapsed"
        assert snapshot("c")["eligible"]
        clock[0]=3751.
        assert not snapshot("c")["eligible"]
    finally:
        host.close()


def test_model_cache_descriptor_replacement_is_data_not_resident_dispatch(native_module):
    host=NativeModelHost(native_module)
    query=dict(provider="openai",model="gpt-6.2-sol",shape="openai_response",url="https://api.openai.com/v1",
        auth="api_key_ref",transport="http",requested_ttls=("30m",),reminder_ttl=None,general=False)
    try:
        assert host.cache_lifetime("default_assembly",**query).paid is None
        query["cache_options"] = paid_cache()
        original=host.cache_lifetime("default_assembly",**query)
        replacement=host.cache_lifetime("fixture_cache_assembly",**query)
        assert original.ttl_seconds==1800 and original.paid is not None
        assert replacement.ttl_seconds==77 and replacement.ttl_source=="model_policy"
        assert replacement.paid==(.125,2.,3.,1.5,77,4)
        assert host.cache_lifetime("default_assembly",**query) is original
        query["cache_options"]["paid_terms"]["30m"]["price"] = 7.25
        changed = host.cache_lifetime("default_assembly", **query)
        assert changed.paid == (.05, 1.25, 5., 7.25, 1800, 16)
        assert original.paid == (.05, 1.25, 5., 2., 1800, 16)
    finally:
        host.close()
