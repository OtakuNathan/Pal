"""Detached, strictly routed text generation without history or tools."""
from __future__ import annotations

from dataclasses import dataclass
from typing import Protocol


@dataclass(frozen=True, slots=True)
class TextEndpoint:
    endpoint_id: str
    max_output_tokens: int | None
    thinking_levels: tuple[str, ...]
    # Stable, non-secret configuration facts for persisted cache identity.
    configuration_json: str


@dataclass(frozen=True, slots=True)
class TextPolicy:
    max_output_tokens: int
    thinking_level: str | None
    timeout_seconds: float


@dataclass(frozen=True, slots=True)
class IsolatedTextRequest:
    endpoint: TextEndpoint
    scope: str
    purpose: str
    system: str
    user: str
    policy: TextPolicy


@dataclass(frozen=True, slots=True)
class TextMeasurement:
    ready: bool
    estimated_input_tokens: int | None


@dataclass(frozen=True, slots=True)
class TextCompletion:
    text: str
    finish_reason: str
    input_tokens: int
    output_tokens: int
    cost: float
    diagnostic: str = ""


class IsolatedTextModel(Protocol):
    """Use the selected endpoint only, with no output recovery or tool calls.

    An absent preference selects the current default for initial capture.
    Measure and generate must honor the captured endpoint. Transport errors
    propagate separately from capacity refusals and completed text.
    """

    def capture(self, preferred: str | None = None) -> TextEndpoint: ...
    async def measure(self, request: IsolatedTextRequest) -> TextMeasurement: ...
    async def generate(self, request: IsolatedTextRequest) -> TextCompletion: ...
