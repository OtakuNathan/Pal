"""Offline migration fixtures for the former model-name based policy tests.

Only the Python comparison harness knows the old defaults. Materialise the
same facts into endpoint declarations, then exercise the real strategy image.
These declarations are synthetic and must never be used to provision Pal.
"""
from __future__ import annotations

import json
from types import SimpleNamespace

from pal.llm.cache_capabilities import (
    keepalive_profile, supports_effort_updates, supports_suffix_instructions, supports_turn_scoped_instructions,
)
from pal.llm.context_budget import counting_shape, physical_window, provider_input_maximum, standard_input_limit
from pal.llm.ir import WireShape
from pal.llm.model_adapter import supports_native_compaction
from pal.llm.request_capabilities import bind_request_capabilities
from scripts.native.model.migrate_endpoint_policy import migrate_caps


def migrated(model, shape, url, capabilities, *, auth="api_key_ref", transport="http", window=0, levels=None):
    ep = SimpleNamespace(auth_kind=auth, transport=transport, model_id=model, wire_shape=shape, base_url=url,
                         capabilities_blob=capabilities, context_window=window)
    wire = {}
    if shape == "openai_response":
        wire["instructions_are_suffix"] = supports_suffix_instructions(shape, model, url)
    if shape == "anthropic_messages":
        wire["turn_scoped_instructions"] = supports_turn_scoped_instructions(shape, model, url, capabilities)
    if shape in ("openai_response", "anthropic_messages"):
        wire["effort_updates"] = supports_effort_updates(shape, model, url, capabilities)
    sampling = bind_request_capabilities(WireShape(shape), model, capabilities).get("sampling_policy")
    if sampling:
        wire["sampling_policy"] = sampling
    compact = capabilities.get("compaction_strategy", "auto")
    if compact == "auto":
        compact = "openai_responses" if supports_native_compaction(ep) else "semantic_checkpoint"
    route = {"counter": counting_shape(ep), "compact": compact, "window": physical_window(ep),
             "max_input": provider_input_maximum(ep) or 0, "standard": standard_input_limit(ep) or 0}
    old = {"route": route, "wire_options": wire, "cold_options": {}, "effort_allowed": levels}
    return json.loads(migrate_caps(json.dumps(capabilities), old))


def paid_cache(model="gpt-6.2-sol", shape="openai_response", url="https://api.openai.com/v1"):
    # Export the legacy prices for all admissible durations independently
    # of which TTL(s) the test request chooses.
    ep = SimpleNamespace(auth_kind="api_key_ref", transport="http", model_id=model, wire_shape=shape,
                         base_url=url, capabilities_blob={})
    result = {}
    for ttl in ("5m", "30m", "1h"):
        if (price := keepalive_profile(ep, (ttl,))) is not None:
            result[ttl] = dict(read=price.read_multiplier, write=price.write_multiplier, output=price.output_multiplier,
                               price=price.input_price, output_limit=price.output_limit)
    return {"paid_terms": result} if result else {}
