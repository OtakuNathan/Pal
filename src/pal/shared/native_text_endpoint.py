"""Public catalogue receipts for text clients, independent of the model runtime."""
from __future__ import annotations

import json
from typing import Any

from pal.shared.isolated_text import TextEndpoint


PUBLIC_INSTRUCTION_FACTS = (
    "supports_request_instructions", "supports_response_instructions",
    "supports_suffix_instructions", "supports_turn_scoped_instructions",
    "supports_interaction_instructions",
)


def decode_public_metadata(payload: str, expected: str | None) -> dict[str, Any]:
    """Decode a committed presentation receipt without consulting live settings."""
    try:
        facts = json.loads(payload)
    except (TypeError, ValueError) as error:
        raise ValueError("invalid native model metadata receipt") from error
    if (not isinstance(facts, dict)
            or facts.get("endpoint_id") != expected
            or any(type(facts.get(name)) is not str or not facts[name] for name in ("endpoint_id", "model_id", "wire_shape", "route_origin"))
            or any(type(facts.get(name)) is not bool for name in (*PUBLIC_INSTRUCTION_FACTS, "supports_effort_updates"))
            or not isinstance(facts.get("replay_compatible_bindings"), list)
            or any(not isinstance(row, list) or len(row) != 3 or any(type(item) is not str for item in row)
                   for row in facts["replay_compatible_bindings"])):
        raise ValueError("invalid native model metadata receipt")
    if "effort_append_from" in facts:
        relation = facts["effort_append_from"]
        if (not isinstance(relation, dict) or any(not isinstance(levels, list) or any(type(level) is not str for level in levels)
                for levels in relation.values())):
            raise ValueError("invalid native model metadata effort receipt")
        facts["effort_append_from"] = {key: tuple(levels) for key, levels in relation.items()}
    for field in ("context_window", "max_output_tokens", "max_output_tokens_upper_limit"):
        if field not in facts:
            raise ValueError("missing native model presentation limit")
        raw = facts[field]
        if raw is not None:
            if type(raw) is not str or not raw or raw[0] not in "123456789" or not raw.isascii() or not raw.isdecimal():
                raise ValueError("invalid native model presentation limit")
            try:
                facts[field] = int(raw)
            except ValueError as error:
                raise ValueError("invalid native model presentation limit") from error
    if (any(type(facts.get(field)) is not bool for field in (
            "supports_streaming", "supports_tools", "supports_vision", "direct_projection"))
            or any(not isinstance(facts.get(field), list) or any(type(item) is not str for item in facts[field])
                   for field in ("input_modalities", "output_modalities", "thinking_levels"))
            or "default_thinking_level" not in facts
            or (facts["default_thinking_level"] is not None and type(facts["default_thinking_level"]) is not str)):
        raise ValueError("invalid native model presentation facts")
    try:
        capabilities = json.loads(facts.pop("capabilities_wire"))
    except (KeyError, TypeError, ValueError) as error:
        raise ValueError("invalid native model presentation capabilities") from error
    if not isinstance(capabilities, dict):
        raise ValueError("invalid native model presentation capabilities")
    if facts.pop("direct_projection"):
        capabilities["_pal_native_direct_projection"] = True
    facts["capabilities"] = capabilities
    return facts


def text_endpoint_from_capture(endpoint_id: str, payload: str) -> TextEndpoint:
    facts = decode_public_metadata(payload, endpoint_id)
    return TextEndpoint(endpoint_id, facts["max_output_tokens"], tuple(facts["thinking_levels"]),
                        json.dumps(facts, sort_keys=True, ensure_ascii=False))
