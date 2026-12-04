"""Authored message shells and detached native semantic owner slots.

Neither history nor model invocation should read an owned response body merely
because a Python message carries its identity, region or local metadata.
"""
from __future__ import annotations

from dataclasses import dataclass, replace

from pal.foundation.native_ir_pin import NativeIRPinKind
from pal.llm.ir import LLMMessageIR, NativeCompactPayload, NativePreviewParts, NativeReplayPayload, NativeTerminalParts


class NativeMessageEnvelopeError(ValueError):
    """An owner pin cannot be used for this authored message shell."""


MessageBodyPins = tuple[object | None, object | None, object | None]


@dataclass(frozen=True, slots=True)
class NativeMessageShell:
    message: LLMMessageIR
    pins: MessageBodyPins


def native_message_shell(message: LLMMessageIR) -> NativeMessageShell | None:
    if isinstance(message.parts, NativePreviewParts):
        raise NativeMessageEnvelopeError("in-progress native preview cannot be an inline message")
    response = message.native_response_pin
    parts = message.parts.receipt.pin if isinstance(message.parts, NativeTerminalParts) else response
    replay = message.replay
    replay_pin = None
    compact = None
    shell_replay = replay
    if replay is not None and isinstance(replay.payload, NativeReplayPayload):
        replay_pin = replay.payload.receipt.pin
        shell_replay = replace(replay, payload={}, source_payload={} if replay.source_payload is not None else None)
    elif replay is not None and isinstance(replay.payload, NativeCompactPayload):
        marker, compact = replay.payload.seed_fields(prefix_pins=True)
        shell_replay = replace(replay, payload={"_pal_compaction": marker})
    elif replay is not None and response is not None:
        replay_pin = response
        shell_replay = replace(replay, payload={}, source_payload={} if replay.source_payload is not None else None)
    if parts is None and replay_pin is None and compact is None:
        return None
    if any(pin is not None and pin.kind is not NativeIRPinKind.RESPONSE for pin in (parts, replay_pin)):
        raise NativeMessageEnvelopeError("native message requires response authority")
    shell = replace(message, parts=() if parts is not None else message.parts, replay=shell_replay)
    return NativeMessageShell(shell, (parts.handle if parts is not None else None,
                                      replay_pin.handle if replay_pin is not None else None, compact))
