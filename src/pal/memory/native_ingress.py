"""Encode newly authored channel messages once for the native history owner."""
from __future__ import annotations

import json
from typing import Any, Mapping

from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, PromptRegionIR, TextPartIR
from pal.llm.serde import message_from_payload
from pal.memory.native_prompt_inputs import _encode_message
from pal.memory.turn_storage import L1TurnProtocolError
from pal.shared.json_values import freeze_json_mapping, thaw_json

InterjectionMemberWire = tuple[str, str] | tuple[str, str, str, str]

RegisteredMemberWire = InterjectionMemberWire | tuple[str, str, str, str, str] | tuple[()]


def _metadata_payload(value: Mapping[str, Any]) -> str:
    if not value:
        return "{}"
    payload = json.dumps(thaw_json(value), separators=(",", ":"), allow_nan=False)
    if freeze_json_mapping(json.loads(payload)) != freeze_json_mapping(value):
        raise L1TurnProtocolError("user input metadata is not a lossless canonical IR value")
    return payload


def _plain_user_text(message: LLMMessageIR) -> TextPartIR | None:
    parts = message.parts
    if (message.role == MessageRole.USER and message.state == MessageState.COMPLETE
            and message.prompt_region == PromptRegionIR.UNSPECIFIED and message.replay is None
            and len(parts) == 1 and type(parts[0]) is TextPartIR):
        return parts[0]
    return None


def _interjection_member(message: LLMMessageIR, created_at: str) -> InterjectionMemberWire:
    if (part := _plain_user_text(message)) is not None:
        return created_at, message.message_id, part.text, _metadata_payload(message.metadata)
    return created_at, _encode_message(message)


def registered_interjection_member(message: LLMMessageIR, created_at: str, *, include_kind: bool = False) -> RegisteredMemberWire:
    try:
        row = _interjection_member(message, created_at)
        if include_kind and len(row) == 4:
            return (*row, message.semantic_kind)
        return row
    except (L1TurnProtocolError, TypeError, ValueError, OverflowError):
        # Preserve the schema refusal until the ordered prefix reaches L1.
        # A canceled turn can leave this input to open a new turn instead.
        return ()


def restore_registered_message(body: InterjectionMemberWire, semantic_kind: str) -> LLMMessageIR:
    if len(body) == 2:
        return message_from_payload(json.loads(body[1]))
    _, message_id, text, metadata = body
    return LLMMessageIR(role=MessageRole.USER, parts=(TextPartIR(text),), message_id=message_id,
                        semantic_kind=semantic_kind, metadata=json.loads(metadata))
