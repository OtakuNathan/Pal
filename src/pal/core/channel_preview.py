"""The text a channel has already seen in the current generation."""
from __future__ import annotations

from typing import Protocol


class ChannelPreview(Protocol):
    def reserve(self, text: str) -> None: ...
    def append_reserved(self, text: str) -> None: ...
    def matched(self, accepted: str) -> int: ...
    def has_text(self) -> bool: ...
    def text(self) -> str: ...
    def clear(self) -> None: ...


class PortableChannelPreview:
    def __init__(self) -> None:
        self._text = ""

    def reserve(self, text: str) -> None:
        pass

    def append_reserved(self, text: str) -> None:
        self._text += text

    def matched(self, accepted: str) -> int:
        return len(self._text) if accepted.startswith(self._text) else 0

    def has_text(self) -> bool:
        return bool(self._text)

    def text(self) -> str:
        return self._text

    def clear(self) -> None:
        self._text = ""


class PreviewOwner(Protocol):
    channel_preview: ChannelPreview


class PreviewText:
    """Keep the turn's string constructor argument and explicit inspection API."""

    def __get__(self, owner: PreviewOwner | None, cls: type | None = None) -> str:
        return owner.channel_preview.text() if owner is not None else ""

    def __set__(self, owner: PreviewOwner, text: str) -> None:
        prefix = owner.channel_preview
        if text:
            prefix.reserve(text)
        prefix.clear()
        if text:
            prefix.append_reserved(text)
