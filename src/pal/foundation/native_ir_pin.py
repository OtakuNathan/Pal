"""Typed detached native IR values, not borrowed fd or stream authority."""
from __future__ import annotations

from dataclasses import dataclass, field
from enum import IntEnum


class NativeIRPinKind(IntEnum):
    RESPONSE = 1
    ASSISTANT_DELTA = 2
    ASSISTANT_PREVIEW = 3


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

    def has_nonblank_answer(self, expected_bytes: int) -> bool:
        import _pal_native_resident
        if self.kind is not NativeIRPinKind.RESPONSE:
            raise ValueError("invalid answer classification pin")
        query = getattr(_pal_native_resident, "response_has_nonblank_answer", None)
        if query is None:  # The older terminal-index ABI only exposes a full text read.
            return bool(self.read_response_text(False, expected_bytes).strip())
        return query(self.handle)

    def read_response_text(self, reasoning: bool, expected_bytes: int) -> str:
        import _pal_native_resident
        if (self.kind is not NativeIRPinKind.RESPONSE or type(reasoning) is not bool
                or type(expected_bytes) is not int or expected_bytes < 0):
            raise ValueError("invalid native terminal text read")
        code, diagnostic, payload = _pal_native_resident.read_response_text(self.handle, reasoning, expected_bytes)
        if code != 0:
            raise RuntimeError(f"native terminal text read refused: {diagnostic}")
        return payload

    def read_response_tool_call(self, part_index: int, call_id: str) -> str:
        import _pal_native_resident
        if self.kind is not NativeIRPinKind.RESPONSE or type(part_index) is not int or part_index < 0 or type(call_id) is not str:
            raise ValueError("invalid native response tool locator")
        code, diagnostic, payload = _pal_native_resident.read_response_tool_call(self.handle, part_index, call_id)
        if code != 0:
            raise RuntimeError(f"native response tool read refused: {diagnostic}")
        return payload
