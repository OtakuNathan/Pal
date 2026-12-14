"""Portal conversion for newly authored prompt-context inputs.

This module has no access to native history state. It preserves the portable
canonical semantic spelling and converts plugin-authored message parts into
the typed IR contract; ordering, revision, coverage, rendering and publication
are the native history owner's responsibility.
"""
from __future__ import annotations

import json
from html import unescape
from typing import Any, Mapping, Sequence

from pal.llm.ir import LLMMessageIR, MessageRole
from pal.llm.serde import message_from_payload, message_to_payload
from pal.shared.json_values import thaw_json


BodyPartWire = tuple[int, str, str | None]
CandidateWire = tuple[int, str, str, str, str, str, bool, bool, int | None, str | None, str, str, str, tuple[BodyPartWire, ...]]
ChecklistWire = tuple[bool, tuple[str, ...]]
PromptPlanWire = tuple[str, str, str | tuple[str, int, int], tuple[CandidateWire, ...], ChecklistWire | None, tuple[object, ...], tuple[str, ...]]


def _encode_message(message: LLMMessageIR) -> str:
    payload = json.dumps(message_to_payload(message), separators=(",", ":"), allow_nan=False)
    if message_from_payload(json.loads(payload)) != message:
        raise ValueError("prompt context input is not a lossless canonical IR value")
    return payload


def encode_stable(messages: Sequence[LLMMessageIR]) -> str:
    return "[" + ",".join(_encode_message(message) for message in messages) + "]"


def encode_candidate(candidate: Mapping[str, Any], *, native_text_digest: bool = False) -> CandidateWire:
    item = thaw_json(candidate)
    kind = item.get("kind", "state")
    if kind not in {"state", "event"}:
        raise ValueError("unknown prompt context kind")
    key = item["key"]
    role = item.get("role", "developer")
    if not isinstance(key, str) or role not in {"user", "developer"}:
        raise ValueError("invalid prompt context source or role")
    role = str(role)
    parts = (item.get("ir_message") or {}).get("parts") or item.get("parts") or [{"type": "text", "text": item.get("content", "")}]
    if isinstance(parts, str):
        parts = [{"type": "text", "text": parts}]
    withdrawn = bool(item.get("withdrawn"))
    instruction = bool(item.get("instruction"))
    # Ordinary text candidates already cross the boundary as typed parts.
    # Select the exact native semantic spelling only when it can reproduce
    # every authored part, including the singular canonical empty text.
    canonical_text = (native_text_digest and not item.get("ir_message") and isinstance(parts, list) and bool(parts)
        and all(isinstance(part, Mapping) and set(part) == {"type", "text"} and part["type"] == "text"
                and isinstance(part["text"], str) and (len(parts) == 1 or bool(part["text"])) for part in parts))
    semantic = None if canonical_text else json.dumps(
        {"parts": parts, "role": role, "withdrawn": withdrawn, "instruction": instruction},
        sort_keys=True, ensure_ascii=False, allow_nan=False)
    revision = item.get("source_revision") if kind == "state" else None
    if revision is not None and (type(revision) is not int or not 1 <= revision < 2**64):
        raise ValueError("source revision must be a positive integer")
    body_parts: list[BodyPartWire] = []
    body_payload = ""
    if item.get("ir_message"):
        # A plugin may author complete canonical IR, including artifact
        # references. Keep its original typed role/replay/scope exactly.
        body = message_from_payload({**item["ir_message"], "message_id": "prompt-context:authored"})
        if body.role not in {MessageRole.USER, MessageRole.DEVELOPER}:
            raise ValueError("invalid prompt context role")
        body_payload = _encode_message(body)
    else:
        # Apply the authored legacy-parts conversion directly into Portal's
        # typed values, without constructing or serializing a Python IR
        # message for every unchanged source.
        for part in parts:
            if not isinstance(part, Mapping):
                continue
            part_type = str(part.get("type") or "")
            if part_type in {"text", "input_text", "output_text"}:
                text = str(part.get("text") or "")
                if text:
                    body_parts.append((1, text, None))
            elif part_type in {"image", "image_url", "input_image"}:
                source = part.get("image_url") or part.get("url") or part.get("source")
                if isinstance(source, Mapping):
                    source = source.get("url")
                if source:
                    body_parts.append((2, str(source), str(part.get("media_type") or "").strip() or None))
            elif part_type == "artifact_image":
                raise ValueError("artifact_image must be resolved before LLM IR construction")
    coverage = item.get("coverage_kind", "")
    if not isinstance(coverage, str):
        raise ValueError("invalid prompt context coverage kind")
    checklist_content = unescape(item.get("content", "")) if coverage == "checklist" and not withdrawn else ""
    title = str(item.get("title") or ("Context event" if kind == "event" else "")).strip()
    event_id = str(item["event_id"]) if kind == "event" else ""
    event_key = json.dumps([key, event_id]) if kind == "event" else ""
    return (1 if kind == "state" else 2, key, role, title, coverage, checklist_content, withdrawn, instruction,
            revision, semantic, body_payload, event_id, event_key, tuple(body_parts))


def encode_checklist(checklist: Mapping[str, Any] | None) -> ChecklistWire | None:
    if checklist is None:
        return None
    remaining = tuple(checklist.get("remaining", ()))
    if not all(isinstance(step, str) for step in remaining):
        raise ValueError("invalid checklist remaining steps")
    return bool(checklist.get("active")), remaining
