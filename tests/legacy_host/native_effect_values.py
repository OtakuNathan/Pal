"""Typed Portal terminal values for the resident effect algebra.

The business Facade still authors mappings; this is the one explicit DTO
boundary. No JSON string is built or parsed in the ordinary native terminal.
"""
from __future__ import annotations

from collections.abc import Mapping
from enum import IntEnum
from typing import Any, TypeAlias

from tests.legacy_host.native_event_owner import OwnerDispatchResult, OwnerEventBatch, OwnerEventReference
from pal.foundation.native_ir_pin import NativeIRPin, NativeIRPinKind


class ReceiptKind(IntEnum):
    FAULT = 0
    POINT = 1
    PREPARED = 2
    NEEDS_COMPACTION = 3
    TERMINAL_FAILURE = 4
    MERGED = 5
    DRAFT = 6
    COMPACTION_INSTALLED = 7
    COMPACTION_REFUSED = 8
    BATCH = 9
    ANSWER = 10
    RECORDED_RESULT = 11
    PRESENTED = 12
    OUTBOX = 13
    STREAM = 14
    DELIVERY_REJECTED = 15
    CLOSE = 16
    NATIVE_BATCH = 17
    NATIVE_ACCEPTED = 18


Receipt: TypeAlias = tuple[int, tuple[Any, ...]]
_FAULTS = ("schema", "stale", "unavailable", "revoked", "cancelled", "outbox_rejected", "closure_pending", "transport", "unsupported")
_EXTENTS = ("not_applied", "applied", "uncertain")
_POINTS = ("saved", "degraded", "not_required")
_CLOSE_POINTS = ("not_attempted", "saved", "degraded", "unconfirmed")
_MEMORIES = ("closed", "pending", "unconfirmed")


def _receipt(kind: ReceiptKind, *values: Any) -> Receipt:
    return int(kind), values


def _text(value: object, name: str) -> str:
    if not isinstance(value, str):
        raise ValueError(f"invalid resident receipt field {name}")
    text = str(value)
    # A Python str may contain lone surrogates, which cannot be transferred
    # as a Portal UTF-8 string. Reject before consuming the pending attempt.
    if not text.isascii():
        text.encode("utf-8")
    return text


def _diagnostic(value: object) -> str:
    if not isinstance(value, str):
        raise ValueError("invalid resident fault diagnostic")
    text = str(value)
    # Preserve diagnostic evidence, including invalid code points as their
    # explicit escapes. Never strand a receipt while reporting a fault.
    if not text.isascii():
        text = text.encode("utf-8", errors="backslashreplace").decode("utf-8")
    return text


def _bool(value: object, name: str) -> bool:
    if type(value) is not bool:
        raise ValueError(f"invalid resident receipt field {name}")
    return value


def _count(value: object, name: str) -> int:
    if type(value) is not int or not 0 <= value < (1 << 63):
        raise ValueError(f"invalid resident receipt field {name}")
    return value


def _handle(value: object, name: str) -> int:
    text = _text(value, name)
    if not text or not text.isascii() or not text.isdecimal() or len(text) > 20:
        raise ValueError(f"invalid resident receipt handle {name}")
    number = int(text)
    if not 0 < number < (1 << 64):
        raise ValueError(f"invalid resident receipt handle {name}")
    return number


def _tag(values: tuple[str, ...], value: object, name: str) -> int:
    text = _text(value, name)
    try:
        return values.index(text)
    except ValueError as error:
        raise ValueError(f"invalid resident receipt tag {name}") from error


def fault_receipt(kind: str, extent: str, diagnostic: str) -> Receipt:
    return _receipt(ReceiptKind.FAULT, _tag(_FAULTS, kind, "kind"), _tag(_EXTENTS, extent, "extent"), _diagnostic(diagnostic))


def read_accepted_output(value: object, *, terminal: bool) -> tuple[str, str]:
    """Decode a presentation from the typed mailbox or its JSON compatibility image."""
    if type(value) is tuple and len(value) == 2:
        handle, size = value
        return NativeIRPin(NativeIRPinKind.RESPONSE, handle).read_accepted_output(size, terminal)
    if type(value) is list and len(value) == 2 and all(type(v) is str for v in value):
        return value[0], value[1]
    if type(value) is dict and type(value.get("error")) is str:
        if value.get("kind") == "unavailable":
            raise MemoryError(value["error"])
        raise ValueError(value["error"])
    raise ValueError("invalid accepted output")


def effect_receipt(operation: str, terminal: Mapping[str, Any]) -> Receipt:
    if not isinstance(terminal, Mapping):
        raise ValueError("resident terminal must be an authored mapping")
    status = terminal.get("status")
    if status == "fault":
        return fault_receipt(terminal.get("kind"), terminal.get("extent"), terminal.get("diagnostic"))
    if operation == "close_turn":
        if status != "close":
            raise ValueError("invalid close terminal status")
        diagnostic = terminal["diagnostic"]
        if diagnostic is not None:
            if not isinstance(diagnostic, Mapping):
                raise ValueError("invalid close diagnostic")
            diagnostic = (_tag(_FAULTS, diagnostic.get("kind"), "kind"), _text(diagnostic.get("diagnostic"), "diagnostic"))
        return _receipt(ReceiptKind.CLOSE, _tag(_MEMORIES, terminal.get("memory"), "memory"),
                        _tag(_CLOSE_POINTS, terminal.get("checkpoint"), "checkpoint"), diagnostic)
    if status != "ok":
        raise ValueError("invalid effect terminal status")
    if operation in {"open", "open_background", "seal_round"}:
        return _receipt(ReceiptKind.POINT, _tag(_POINTS, terminal.get("point"), "point"))
    if operation in {"preflight", "generate"}:
        if operation == "generate":
            if sum(key in terminal for key in ("draft", "advice", "failure_text")) != 1:
                raise ValueError("invalid generate alternative")
            if "draft" in terminal:
                return _receipt(ReceiptKind.DRAFT, _handle(terminal["draft"], "draft"))
            if "failure_text" in terminal:
                return _receipt(ReceiptKind.TERMINAL_FAILURE, _handle(terminal["failure_text"], "failure_text"))
        advice = terminal.get("advice")
        if operation == "preflight" and advice == "prepared":
            return _receipt(ReceiptKind.PREPARED)
        if operation == "preflight" and advice == "terminal_failure":
            return _receipt(ReceiptKind.TERMINAL_FAILURE, _handle(terminal.get("text"), "text"))
        if advice == "needs_compaction":
            return _receipt(ReceiptKind.NEEDS_COMPACTION, _count(terminal.get("target_input_budget"), "input"),
                            _count(terminal.get("reserved_output_tokens"), "output"))
        raise ValueError("invalid preflight/generate advice")
    if operation == "interject":
        return _receipt(ReceiptKind.MERGED, _count(terminal.get("acknowledged_prefix"), "prefix"))
    if operation == "compact":
        if terminal.get("kind") == "installed":
            return _receipt(ReceiptKind.COMPACTION_INSTALLED)
        if terminal.get("kind") == "refused":
            return _receipt(ReceiptKind.COMPACTION_REFUSED, _handle(terminal.get("text"), "text"))
        raise ValueError("invalid compact terminal alternative")
    if operation == "accept":
        kind = terminal.get("kind")
        if kind == "answer":
            return _receipt(ReceiptKind.ANSWER, _handle(terminal.get("text"), "text"))
        if kind == "native_accepted":
            pin = terminal.get("response_pin")
            if (type(pin) is not NativeIRPin or pin.kind is not NativeIRPinKind.RESPONSE
                    or set(terminal) != {"status", "kind", "reference", "response_pin", "stream_active"}):
                raise ValueError("invalid accepted response pin")
            return _receipt(ReceiptKind.NATIVE_ACCEPTED, _handle(terminal.get("reference"), "reference"),
                            pin.handle, _bool(terminal.get("stream_active"), "stream_active"))
        if kind == "native_batch":
            pin = terminal.get("response_pin")
            if type(pin) is not NativeIRPin or pin.kind is not NativeIRPinKind.RESPONSE or "calls" in terminal:
                raise ValueError("invalid native accepted batch pin")
            mid = terminal["mid_text"]
            return _receipt(ReceiptKind.NATIVE_BATCH, _handle(terminal.get("batch"), "batch"),
                            pin.handle, 0 if mid is None else _handle(mid, "mid_text"))
        if kind != "batch" or not isinstance(terminal.get("calls"), (list, tuple)) or "response_pin" in terminal:
            raise ValueError("invalid accepted batch")
        calls = tuple(_text(value, "call_id") for value in terminal["calls"])
        mid = terminal["mid_text"]
        return _receipt(ReceiptKind.BATCH, _handle(terminal.get("batch"), "batch"), calls,
                        0 if mid is None else _handle(mid, "mid_text"))
    if operation == "invoke":
        fields = (_text(terminal.get("call_id"), "call_id"),
                  _bool(terminal.get("tool_ok"), "tool_ok"), _bool(terminal.get("stop_after_batch", False), "stop_after_batch"))
        if "finalization_required" in terminal:
            return _receipt(ReceiptKind.RECORDED_RESULT, *fields, _bool(terminal["finalization_required"], "finalization_required"))
        return _receipt(ReceiptKind.RECORDED_RESULT, *fields)
    if operation == "present_update":
        if _bool(terminal.get("presented"), "presented"):
            return _receipt(ReceiptKind.PRESENTED)
        raise ValueError("presentation not accepted")
    if operation == "reply":
        keys = [(key, kind) for key, kind in (("reply_id", ReceiptKind.OUTBOX), ("stream_update_id", ReceiptKind.STREAM),
                                             ("delivery_rejected", ReceiptKind.DELIVERY_REJECTED)) if key in terminal]
        if len(keys) != 1:
            raise ValueError("invalid reply terminal alternative")
        key, kind = keys[0]
        return _receipt(kind, _text(terminal[key], key))
    raise ValueError("unknown resident effect operation")


class OwnerReceiptKind(IntEnum):
    FAULT = 0
    BATCH = 1
    DISPATCH = 2
    TIMER = 3


def _owner_batch(batch: OwnerEventBatch) -> tuple[tuple[tuple[int, int], ...], bool, bool]:
    if not isinstance(batch, OwnerEventBatch):
        raise ValueError("invalid owner event batch")
    events = []
    for event in batch.events:
        if not isinstance(event, OwnerEventReference):
            raise ValueError("invalid owner event")
        events.append((_handle(event.reference, "reference"),
                       _tag(("user", "control", "ordinary"), event.kind, "kind")))
    return tuple(events), _bool(batch.more, "more"), _bool(batch.unscanned_users_possible, "unscanned_users_possible")


def owner_receipt(operation: str, result: OwnerEventBatch | OwnerDispatchResult | None) -> Receipt:
    if operation == "scan_sources" and isinstance(result, OwnerEventBatch):
        return int(OwnerReceiptKind.BATCH), _owner_batch(result)
    if operation == "dispatch_event" and isinstance(result, OwnerDispatchResult):
        return int(OwnerReceiptKind.DISPATCH), (
            _tag(("settled", "retry", "refused"), result.disposition, "disposition"),
            _owner_batch(result.derived),
        )
    if operation == "timer_callback" and result is None:
        return int(OwnerReceiptKind.TIMER), ()
    raise ValueError("owner work result does not match its operation")
