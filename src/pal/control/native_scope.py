"""Typed scalar codec for Native human control scope identity."""
from __future__ import annotations

import json
from enum import IntEnum
from typing import Any, Protocol, cast

Field = tuple[str, str]
Input = tuple[str, tuple[Field, ...], tuple[Field, ...], tuple[Field, ...] | None]
_IDENTITY_KEYS = ("conversation_id", "session_id", "room_id", "channel_id", "user_id", "account_id")
_TARGET_KEYS = ("control_scope_key", "scope_key", *_IDENTITY_KEYS)


class ScopeCode(IntEnum):
    OK = 0
    INVALID = 1
    DIGEST = 2
    NEEDS_SCALARS = 3


class _Module(Protocol):
    CONTROL_SCOPE_ENABLED: int
    def derive_human_scope(self, value: Input) -> tuple[int, str]: ...


def _facts(mapping: dict[str, Any], keys: tuple[str, ...]) -> tuple[Field, ...]:
    # Only the fixed named identity spellings cross the ordinary path.
    return tuple((key, str(mapping[key] or "")) for key in keys if key in mapping)


def _scalars(target: dict[str, Any], payload: dict[str, Any]) -> tuple[Field, ...]:
    # Only invoked after Native asks for the scalar fallback. Merge original
    # Python keys before spelling them, preserving the legacy key codec.
    merged = {**target, **payload}
    encoded = {str(key): json.dumps(value, ensure_ascii=True, separators=(",", ":"))
               for key, value in merged.items() if isinstance(value, (str, int, float, bool))}
    return tuple(encoded.items())


class NativeControlScope:
    def __init__(self, module: object) -> None:
        port = cast(_Module, module)
        try:
            version, derive = port.CONTROL_SCOPE_ENABLED, port.derive_human_scope
        except AttributeError as error:
            raise RuntimeError("native human control scope unavailable") from error
        if version != 1 or not callable(derive):
            raise RuntimeError("native human control scope unavailable")
        self._derive = derive

    def __call__(self, *, endpoint_id: str, channel_kind: str,
                 reply_target: dict[str, Any] | None = None,
                 payload: dict[str, Any] | None = None) -> str:
        _ = channel_kind
        target, data = dict(reply_target or {}), dict(payload or {})
        endpoint, target_facts, data_facts = str(endpoint_id or ""), _facts(target, _TARGET_KEYS), _facts(data, _IDENTITY_KEYS)
        status, scope = self._derive((endpoint, target_facts, data_facts, None))
        if ScopeCode(status) is ScopeCode.NEEDS_SCALARS:
            status, scope = self._derive((endpoint, target_facts, data_facts, _scalars(target, data)))
        if ScopeCode(status) is not ScopeCode.OK or not scope:
            raise RuntimeError(f"native human control scope refused (code={status})")
        return scope
