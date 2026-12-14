"""Owner-issued raw native response-frame evidence, consumed only on failure."""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any


@dataclass(frozen=True, slots=True)
class NativeDiagnosticFrame:
    sequence: int
    original_bytes: int
    truncated: bool
    data: bytes = field(repr=False)


@dataclass(frozen=True, slots=True)
class NativeDiagnosticFrames:
    total: int
    dropped: int
    truncated: int
    frames: tuple[NativeDiagnosticFrame, ...] = field(repr=False)

    @classmethod
    def read(cls, value: Any) -> NativeDiagnosticFrames | None:
        # A malformed optional diagnostic must not replace the original
        # provider failure. None is explicitly marked incomplete by the sink.
        if type(value) is not tuple or len(value) != 4:
            return None
        total, dropped, truncated, records = value
        if (any(type(n) is not int or n < 0 for n in (total, dropped, truncated))
                or dropped > total or truncated > total or type(records) is not tuple
                or len(records) != total - dropped or len(records) > 8192):
            return None
        frames = []
        prior = -1
        retained_truncated = 0
        retained_bytes = 0
        for record in records:
            if type(record) is not tuple or len(record) != 4:
                return None
            sequence, original, clipped, data = record
            if (type(sequence) is not int or not prior < sequence < total
                    or type(original) is not int or original < 0
                    or type(clipped) is not bool or type(data) is not bytes
                    or (original <= len(data) if clipped else original != len(data))):
                return None
            prior = sequence
            retained_truncated += clipped
            retained_bytes += len(data)
            frames.append(NativeDiagnosticFrame(sequence, original, clipped, data))
        if (retained_truncated > truncated or truncated - retained_truncated > dropped
                or retained_bytes > 2 * 1024 * 1024):
            return None
        return cls(total, dropped, truncated, tuple(frames))
