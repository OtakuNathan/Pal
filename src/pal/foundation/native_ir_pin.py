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
