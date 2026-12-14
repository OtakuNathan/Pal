"""Opaque continuation contracts. These windows are history, never tool effects."""
from __future__ import annotations

import hashlib
import json
import re
from typing import Any, Mapping

from pal.llm.ir import LLMMessageIR, LLMRequestIR, NativeRightMessages, NativeCompactPayload, NativeSealedCompactMarker, ReplayEnvelope, WireShape
from pal.shared.json_values import thaw_json

NATIVE_WINDOW_KEY = "_pal_compaction"


def compact_covered_preamble(source: list[dict[str, Any]],
                            successor: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Match the logical preamble, not leading items echoed by older windows.

    During retirement of the dated preamble, dropping its trailing date is
    not a substantive instruction change. The existing native output remains
    opaque and unchanged; suppress the regenerated successor preamble.
    """
    without_date = []
    for item in source:
        content = item.get("content")
        if item.get("role") == "developer" and isinstance(content, list) and len(content) == 1:
            block = content[0]
            if isinstance(block, Mapping) and block.get("type") == "input_text" and isinstance(block.get("text"), str):
                original = block.get("text", "")
                text = re.sub(r"(?:\n\n|^)UTC context date: \d{4}-\d{2}-\d{2}$", "", original)
                if text != original:
                    if text:
                        without_date.append({**item, "content": [{**block, "text": text}]})
                    continue
        without_date.append(item)
    return successor if source == successor or without_date == successor else source


class PremiumCompactionError(RuntimeError):
    """The single allowed above-tier compact call was already submitted."""


def is_native_window(message: LLMMessageIR) -> bool:
    return message.replay is not None and NATIVE_WINDOW_KEY in message.replay.payload


def request_has_native_window(request: LLMRequestIR) -> bool:
    recipe = request.native_history_projection
    messages = request.messages
    if recipe is not None and recipe.source_messages is messages:
        if recipe.prefix_has_native_window:
            return True
        messages = recipe.right_messages()
    if isinstance(messages, NativeRightMessages):
        if messages.batch.facts and messages.batch.facts.has_native_window:
            return True
        messages = messages.tail
    return any(is_native_window(message) for message in messages)


def native_origin(endpoint: Any) -> str:
    identity = [endpoint.model_id, endpoint.wire_shape, endpoint.base_url.rstrip("/"),
                endpoint.auth_kind, endpoint.credential_ref,
                endpoint.capabilities_blob.get("access_profile", "")]
    native = endpoint.capabilities_blob.get("native_model")
    if isinstance(native, Mapping):
        identity.append(native.get("replay_contract", ""))
    return hashlib.sha256(json.dumps(identity).encode()).hexdigest()


def validate_native_window(replay: ReplayEnvelope) -> None:
    if type(replay.payload) is NativeCompactPayload and type(replay.payload.marker) is NativeSealedCompactMarker:
        marker = replay.payload.marker
        if (replay.wire_shape != WireShape.OPENAI_RESPONSE or marker.endpoint != replay.endpoint_id or marker.model != replay.model_id):
            raise ValueError("invalid native compaction window")
        return  # The sealed marker and output were validated at native construction.
    marker = replay.payload.get(NATIVE_WINDOW_KEY)
    if (replay.wire_shape != WireShape.OPENAI_RESPONSE or not isinstance(marker, Mapping)
            or marker.get("version") != 1 or not marker.get("origin")):
        raise ValueError("invalid native compaction window")
    if type(replay.payload) is NativeCompactPayload:
        return  # Its native pin already certifies the output.
    output = replay.payload.get("output")
    if (not isinstance(output, (list, tuple)) or not output
            or any(not isinstance(item, Mapping) for item in output)
            or not any(item.get("type") == "compaction" and item.get("encrypted_content") for item in output)):
        raise ValueError("invalid native compaction window")


def token_count_payload(payload: Mapping[str, Any]) -> dict[str, Any]:
    # /responses/input_tokens has its own schema; generation controls and
    # cache hints are not input-token parameters.
    fields = {"model", "input", "instructions", "tools", "tool_choice", "text",
              "reasoning", "parallel_tool_calls", "truncation"}
    return {key: thaw_json(value) for key, value in payload.items() if key in fields}
