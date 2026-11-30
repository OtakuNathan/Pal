"""Shared observation vocabulary for actual offline provider sends."""
from __future__ import annotations

import base64
import dataclasses
import enum
from collections.abc import Mapping
from pathlib import Path
from typing import Any

JSON = Any

def jsonable(value: Any) -> JSON:
    """Convert one observed production value to the writer's JSON vocabulary."""
    if value is None or isinstance(value, (bool, int, float, str)):
        return value
    if isinstance(value, (bytes, bytearray)):
        return {"bytes": base64.b64encode(bytes(value)).decode("ascii")}
    if isinstance(value, Path):
        return str(value)
    if isinstance(value, enum.Enum):
        return value.value
    if isinstance(value, Mapping):
        return {str(key): jsonable(item) for key, item in value.items()}
    if isinstance(value, (list, tuple, set, frozenset)):
        return [jsonable(item) for item in value]
    if dataclasses.is_dataclass(value) and not isinstance(value, type):
        return {
            field.name: jsonable(getattr(value, field.name))
            for field in dataclasses.fields(value)
        }
    if hasattr(value, "model_dump"):
        try:
            return jsonable(value.model_dump(mode="json"))
        except Exception:
            pass
    return repr(value)


def provider_prefix(payload: Any) -> list[Any]:
    """Provider-visible stable prefix items of the actual encoded request."""
    if not isinstance(payload, dict):
        return []
    messages = payload.get("messages")
    if isinstance(messages, (list, tuple)):
        prefix: list[Any] = []
        for item in messages:
            role = item.get("role") if isinstance(item, Mapping) else None
            if role not in {"system", "developer"}:
                break
            prefix.append(jsonable(item))
        if prefix:
            return prefix
    system = payload.get("system")
    if isinstance(system, str):
        return [{"type": "text", "text": system}]
    if isinstance(system, (list, tuple)):
        return [jsonable(item) for item in system]
    return []


def replay_observation(request_ir: Any, request: Any, endpoint: Any) -> dict[str, Any]:
    """The replay inputs the actual request carried, in canonical request order."""
    messages = tuple(getattr(request_ir, "messages", ()) or ())
    envelopes = [
        jsonable(message.replay)
        for message in messages
        if getattr(message, "replay", None) is not None
    ]
    return {
        "wire_shape": str(getattr(getattr(request, "wire_shape", None), "value", "")),
        "endpoint_id": str(endpoint or ""),
        "replayed_messages": len(envelopes),
        "envelopes": envelopes,
    }


def provider_observation(request_ir: Any, request: Any, endpoint: Any) -> dict[str, Any]:
    payload = jsonable(request.payload)
    return {
        "body": payload,
        "prefix": provider_prefix(payload),
        "tools": jsonable(getattr(request_ir, "tools", ()) or ()),
        "replay": replay_observation(request_ir, request, endpoint),
        "route": {
            "request_id": str(getattr(request, "request_id", "")),
            "operation": str(getattr(request, "operation", "generate")),
            "stream": bool(getattr(request, "stream", False)),
            "wire_shape": str(getattr(getattr(request, "wire_shape", None), "value", "")),
        },
    }
