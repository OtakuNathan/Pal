"""Typed Portal adapter for the native human-control grammar.

No runtime route lookup, model tool exposure, or fallback on parse failure.
"""
from __future__ import annotations

from enum import IntEnum
from typing import Any, Protocol, cast

from pal.control.contracts import ControlAction, ControlRoute


_Command = tuple[str, tuple[str, ...], str]
_DispatchInput = tuple[str, str, str, str, bool, bool, tuple[str, ...]]
_DispatchOutput = tuple[str, str, str, str, bool, bool, tuple[int, ...]]


class InteractionKind(IntEnum):
    UNKNOWN = 0
    COMMAND = 1
    DISPATCH = 2


class _NativeLexerPort(Protocol):
    CONTROL_LEXER_ENABLED: int
    CONTROL_EVENT_GRAMMAR_ENABLED: int
    CONTROL_INTERACTION_GRAMMAR_ENABLED: int

    def is_control_candidate(self, text: str, explicit_slash: bool) -> bool: ...
    def lex_control_text(self, text: str) -> _Command | None: ...
    def lex_explicit_control(self, value: tuple[str, tuple[str, ...], str]) -> _Command: ...
    def lex_human_event(self, value: tuple[str, str, str, str, str, bool, tuple[str, ...]]) -> _Command | None: ...
    def lex_interaction_key(self, value: str) -> tuple[int, str]: ...
    def decode_interaction_dispatch(self, value: _DispatchInput) -> _DispatchOutput | None: ...


class NativeCommandLexer:
    def __init__(self, module: object) -> None:
        port = cast(_NativeLexerPort, module)
        try:
            admitted = (port.CONTROL_LEXER_ENABLED, port.is_control_candidate,
                        port.lex_control_text, port.lex_explicit_control,
                        port.CONTROL_EVENT_GRAMMAR_ENABLED, port.lex_human_event,
                        port.CONTROL_INTERACTION_GRAMMAR_ENABLED, port.lex_interaction_key,
                        port.decode_interaction_dispatch)
        except AttributeError as error:
            raise RuntimeError("native human-control lexer unavailable") from error
        if (admitted[0] != 1 or admitted[4] != 1 or admitted[6] != 1
                or not all(callable(method) for method in (*admitted[1:4], admitted[5], *admitted[7:]))):
            raise RuntimeError("native human-control lexer unavailable")
        _, self._candidate, self._text, self._explicit, _, self._event, _, self._interaction, self._dispatch = admitted

    def candidate(self, text: str, explicit_slash: bool) -> bool:
        return self._candidate(text, explicit_slash)

    def text(self, text: str) -> _Command | None:
        return self._text(text)

    def explicit(self, name: str, argv: tuple[str, ...], raw: str) -> _Command:
        return self._explicit((name, argv, raw))

    def event(self, event_kind: str, source_kind: str, payload: dict[str, Any]) -> _Command | None:
        name = str(payload.get("command_name") or payload.get("command") or "")
        argv = payload.get("argv")
        arguments = tuple(str(value) for value in list(argv or [])) if argv is not None and name.strip() else ()
        return self._event((str(event_kind), str(source_kind), name, str(payload.get("text") or ""),
                            str(payload.get("raw_text") or ""), argv is not None, arguments))

    def interaction_key(self, key: str) -> tuple[InteractionKind, str]:
        kind, normalized = self._interaction(key)
        return InteractionKind(kind), normalized

    def dispatch(self, payload: dict[str, Any], route: ControlRoute | None) -> ControlAction | None:
        # Values are not serialized or inspected by the grammar. Only the
        # fixed header spellings and ASCII field names are protocol facts.
        args = payload.get("args")
        nested = isinstance(args, dict)
        items = () if nested else tuple(payload.items())
        names = tuple(key if isinstance(key, str) and key.isascii() else "" for key, _ in items)
        decoded = self._dispatch((
            str(payload.get("action_kind") or ""), str(payload.get("target_scope") or ""),
            str(payload.get("target_id") or ""), str(payload.get("notes") or ""),
            bool(payload.get("requires_user_confirmation")), nested, names,
        ))
        if decoded is None:
            return None
        action, scope, target, notes, confirmation, use_nested, retained = decoded
        if use_nested != nested or (nested and retained):
            raise RuntimeError("native interaction argument projection mismatch")
        if any(index < 0 or index >= len(items) for index in retained) or tuple(sorted(set(retained))) != retained:
            raise RuntimeError("native interaction argument projection invalid")
        values = dict(args) if nested else dict(items[index] for index in retained)
        return ControlAction(action_kind=action, target_scope=scope, target_id=target or None,
                             requires_user_confirmation=confirmation, args=values, route=route, notes=notes)
