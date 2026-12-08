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
        try:
            admitted = (port.CONTROL_LEXER_ENABLED, port.is_control_candidate,
                        port.lex_control_text, port.lex_explicit_control)
        except AttributeError as error:
            raise RuntimeError("native human-control lexer unavailable") from error
        if admitted[0] != 1 or not all(callable(method) for method in admitted[1:]):
            raise RuntimeError("native human-control lexer unavailable")
        _, self._candidate, self._text, self._explicit = admitted

    def candidate(self, text: str, explicit_slash: bool) -> bool:
        return self._candidate(text, explicit_slash)

    def text(self, text: str) -> _Command | None:
        return self._text(text)

    def explicit(self, name: str, argv: tuple[str, ...], raw: str) -> _Command:
        return self._explicit((name, argv, raw))
