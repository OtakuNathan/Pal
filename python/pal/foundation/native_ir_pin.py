"""Typed detached native IR values, not borrowed fd or stream authority."""
from __future__ import annotations

from dataclasses import dataclass, field
from enum import IntEnum
from functools import cache
from typing import Any, Callable


@cache
def _tool_value_reader() -> Callable[[object, int, str], tuple[int, str, object]] | None:
    """Bind the optional Facade ABI once on first native use."""
    import _pal_native_resident
    return _pal_native_resident.__dict__.get("read_response_tool_value")


class NativeIRPinKind(IntEnum):
    RESPONSE = 1
    ASSISTANT_DELTA = 2
    ASSISTANT_PREVIEW = 3
    COMPACT_OUTPUT = 4
    COMPACT_MARKER = 5
    WIRE_DESCRIPTION = 6


@dataclass(frozen=True, slots=True, eq=False)
class NativeRecoveryBindingPin:
    """A detached model-generation pin, never an fd or live stream handle.

    Only the originating native host can consume the exact once-issued
    receipt to create a recovery transaction. It cannot expose an fd.
    """

    handle: object = field(repr=False, compare=False)

    def __post_init__(self) -> None:
        if not self.is_detached():
            raise ValueError("invalid native recovery generation pin")

    def is_detached(self) -> bool:
        import _pal_native_resident
        return _pal_native_resident.verify_recovery_binding(self.handle) is True

    def release(self) -> None:
        import _pal_native_resident
        if _pal_native_resident.release_recovery_binding(self.handle) is not True:
            raise ValueError("invalid native recovery generation release")


@dataclass(frozen=True, slots=True, eq=False)
class NativeIRPin:
    """An opaque owning native value, checked by the exact native ABI kind.

    The native module recognizes only sealed IR capsules, never an arbitrary
    Python graph, fd capability, or stream. This is a narrow typed exception
    to the fd boundary's ordinary detached data policy.
    """

    kind: NativeIRPinKind
    handle: object = field(repr=False, compare=False)

    def __post_init__(self) -> None:
        if type(self.kind) is not NativeIRPinKind or not self.is_detached():
            raise ValueError("invalid detached native IR pin")

    def is_detached(self) -> bool:
        import _pal_native_resident
        return _pal_native_resident.verify_ir_pin(self.handle, int(self.kind)) is True

    def read_compact_output(self) -> str:
        import _pal_native_resident
        if self.kind is not NativeIRPinKind.COMPACT_OUTPUT:
            raise ValueError("invalid native compact output read")
        return _pal_native_resident.read_compact_output(self.handle)

    def read_response_replay(self, source: bool) -> str:
        """Read only the requested immutable replay member on a cold compatibility path."""
        import _pal_native_resident
        if self.kind is not NativeIRPinKind.RESPONSE or type(source) is not bool:
            raise ValueError("invalid native response replay read")
        code, diagnostic, payload = _pal_native_resident.read_response_replay(self.handle, source)
        if code != 0:
            raise RuntimeError(f"native replay read refused: {diagnostic}")
        return payload

    def response_replay_contains(self, source: bool, key: str) -> bool | None:
        """None denotes an image predating native replay key queries."""
        import _pal_native_resident
        if self.kind is not NativeIRPinKind.RESPONSE or type(source) is not bool or type(key) is not str:
            raise ValueError("invalid native response replay key query")
        query = _pal_native_resident.__dict__.get("response_replay_contains")
        if query is None:
            return None
        code, diagnostic, found = query(self.handle, source, key)
        if code != 0:
            raise RuntimeError(f"native replay key query refused: {diagnostic}")
        if type(found) is not bool:
            raise RuntimeError("invalid native replay key query result")
        return found

    def response_part_facts(self) -> tuple[bool, bool] | None:
        """Native image/reasoning admission facts, without a body read."""
        import _pal_native_resident
        if self.kind is not NativeIRPinKind.RESPONSE:
            raise ValueError("invalid native part query")
        query = _pal_native_resident.__dict__.get("response_part_facts")
        if query is None:
            return None
        code, diagnostic, facts = query(self.handle)
        if code != 0 or type(facts) is not tuple or len(facts) != 2 or any(type(value) is not bool for value in facts):
            raise RuntimeError(f"native response part query refused: {diagnostic}")
        return facts[0], facts[1]

    def response_has_image(self) -> bool | None:
        """Bounded admission fact; None only for an older native image."""
        import _pal_native_resident
        if self.kind is not NativeIRPinKind.RESPONSE:
            raise ValueError("invalid native image query")
        query = _pal_native_resident.__dict__.get("response_has_image")
        if query is None:
            return None
        code, diagnostic, found = query(self.handle)
        if code != 0 or type(found) is not bool:
            raise RuntimeError(f"native response image query refused: {diagnostic}")
        return found

    def read_response_parts(self) -> str:
        import _pal_native_resident
        if self.kind is not NativeIRPinKind.RESPONSE:
            raise ValueError("invalid native response parts read")
        code, diagnostic, payload = _pal_native_resident.read_response_parts(self.handle)
        if code != 0:
            raise RuntimeError(f"native response parts read refused: {diagnostic}")
        return payload

    def read_accepted_output(self, expected_bytes: int, terminal: bool) -> tuple[str, str]:
        import _pal_native_resident
        if (self.kind is not NativeIRPinKind.RESPONSE or type(expected_bytes) is not int
                or expected_bytes < 0 or type(terminal) is not bool):
            raise ValueError("invalid accepted output reference")
        code, diagnostic, text, reason = _pal_native_resident.read_accepted_output(self.handle, expected_bytes, terminal)
        if code == 2:
            raise MemoryError(diagnostic)
        if code != 0:
            raise ValueError(f"native accepted output read refused: {diagnostic}")
        return text, reason

    def read_response_text(self, reasoning: bool, expected_bytes: int) -> str:
        import _pal_native_resident
        if (self.kind is not NativeIRPinKind.RESPONSE or type(reasoning) is not bool
                or type(expected_bytes) is not int or expected_bytes < 0):
            raise ValueError("invalid native terminal text read")
        code, diagnostic, payload = _pal_native_resident.read_response_text(self.handle, reasoning, expected_bytes)
        if code != 0:
            raise RuntimeError(f"native terminal text read refused: {diagnostic}")
        return payload

    def read_tool_value(self, part_index: int, call_id: str) -> tuple[str, dict[str, Any]]:
        if self.kind is not NativeIRPinKind.RESPONSE or type(part_index) is not int or part_index < 0 or type(call_id) is not str:
            raise ValueError("invalid native response tool locator")
        reader = _tool_value_reader()
        if reader is None:
            import json
            part = json.loads(self.read_response_tool_call(part_index, call_id))
            if part["kind"] != "tool_call" or part["call_id"] != call_id:
                raise ValueError("invalid legacy native tool identity")
            fields = (part["name"], part["arguments"])
        else:
            code, diagnostic, fields = reader(self.handle, part_index, call_id)
            if code != 0:
                raise RuntimeError(f"native response tool read refused: {diagnostic}")
        if type(fields) is not tuple or len(fields) != 2 or type(fields[0]) is not str or type(fields[1]) is not dict:
            raise ValueError("invalid native tool value")
        return fields

    def read_response_tool_call(self, part_index: int, call_id: str) -> str:
        import _pal_native_resident
        if self.kind is not NativeIRPinKind.RESPONSE or type(part_index) is not int or part_index < 0 or type(call_id) is not str:
            raise ValueError("invalid native response tool locator")
        code, diagnostic, payload = _pal_native_resident.read_response_tool_call(self.handle, part_index, call_id)
        if code != 0:
            raise RuntimeError(f"native response tool read refused: {diagnostic}")
        return payload
