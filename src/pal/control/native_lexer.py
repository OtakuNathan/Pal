"""Typed Portal adapter for the native human-control grammar.

No runtime route lookup, model tool exposure, or fallback on parse failure.
"""
from __future__ import annotations

from typing import Protocol, cast


_Command = tuple[str, tuple[str, ...], str]


class _NativeLexerPort(Protocol):
    CONTROL_LEXER_ENABLED: int

    def is_control_candidate(self, text: str, explicit_slash: bool) -> bool: ...
    def lex_control_text(self, text: str) -> _Command | None: ...
    def lex_explicit_control(self, value: tuple[str, tuple[str, ...], str]) -> _Command: ...


class NativeCommandLexer:
    def __init__(self, module: object) -> None:
        port = cast(_NativeLexerPort, module)
        if port.CONTROL_LEXER_ENABLED != 1:
            raise RuntimeError("native human-control lexer unavailable")
        self._port = port

    def candidate(self, text: str, explicit_slash: bool) -> bool:
        return self._port.is_control_candidate(text, explicit_slash)

    def text(self, text: str) -> _Command | None:
        return self._port.lex_control_text(text)

    def explicit(self, name: str, argv: tuple[str, ...], raw: str) -> _Command:
        return self._port.lex_explicit_control((name, argv, raw))
