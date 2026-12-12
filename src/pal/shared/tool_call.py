"""Immutable call carried by both transport updates and the tool protocol."""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Mapping

from pal.shared.json_values import freeze_json_mapping, thaw_json


@dataclass(frozen=True, init=False)
class ToolCallIR:
    """A well-formed tool invocation. Received calls must already have an id."""

    call_id: str
    name: str
    arguments: Mapping[str, Any] = field(default_factory=dict)

    def __init__(
        self,
        call_id: str,
        name: str,
        arguments: Mapping[str, Any] | None = None,
        *,
        args: Mapping[str, Any] | None = None,
    ) -> None:
        if arguments is not None and args is not None:
            raise TypeError("provide tool arguments once, using arguments or args")
        if not str(call_id or "").strip():
            raise ValueError("tool call id must be non-empty")
        if not str(name or "").strip():
            raise ValueError("tool call name must be non-empty")
        payload = arguments if arguments is not None else args
        if payload is not None and not isinstance(payload, Mapping):
            raise TypeError("tool call arguments must be an object")
        object.__setattr__(self, "call_id", str(call_id))
        object.__setattr__(self, "name", str(name))
        object.__setattr__(self, "arguments", freeze_json_mapping(payload or {}))

    @property
    def args(self) -> dict[str, Any]:
        return thaw_json(self.arguments)
