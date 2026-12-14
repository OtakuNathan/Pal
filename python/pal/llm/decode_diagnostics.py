"""Bounded, private failure captures of the transport-to-codec boundary.

Response text, reasoning and tool arguments are retained for reproduction,
along with the owner's pre-submission R snapshot when available. Full requests,
authentication credentials and HTTP headers are never captured. Accepted native
response payloads are retained as bounded raw frame bytes until a failure; valid
JSON frames then use the same replayable format as decoded SDK frames. Invalid
or clipped native bytes are explicitly incomplete. Successful attempts never
write a capture.
"""
from __future__ import annotations

import json
import logging
import os
import tempfile
import threading
import time
import traceback
from collections import deque
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable

from pal.foundation.log_paths import pal_log_root
from pal.foundation.diagnostics import diagnostic_text
from pal.llm.native_diagnostic_values import NativeDiagnosticFrames
from pal.shared.json_values import thaw_json

logger = logging.getLogger(__name__)
_WRITE_LOCK = threading.Lock()
MAX_CAPTURE_BYTES = 2 * 1024 * 1024
MAX_CAPTURES = 20
MAX_CONTEXT_BYTES = 2 * 1024 * 1024


class DecodeFailureCapture:
    def __init__(self, *, max_bytes: int = MAX_CAPTURE_BYTES) -> None:
        self.max_bytes = max(1024, max_bytes)
        self.frames: deque[bytes] = deque()
        self.retained_bytes = 0
        self.total_frames = 0
        self.dropped_frames = 0
        self.truncated_frames = 0
        self.capture_errors = 0

    def observe(self, frame: Any) -> None:
        self.total_frames += 1
        try:
            self._observe(frame)
        except Exception:
            # Diagnostics must not turn an otherwise usable response into a failure.
            self.capture_errors += 1

    def _observe(self, frame: Any) -> None:
        self._observe_payload(frame.sequence, frame.payload)

    def _observe_payload(self, sequence: int, payload: Any) -> None:
        encoded = json.dumps({
            "sequence": sequence, "payload": thaw_json(payload),
        }, ensure_ascii=False).encode("utf-8")
        if len(encoded) > self.max_bytes:
            # Preserve the tail of an oversized event, explicitly non-replayable.
            self.truncated_frames += 1
            encoded = json.dumps({
                "sequence": sequence, "truncated": True,
                "original_bytes": len(encoded),
                "payload_tail": encoded[-self.max_bytes // 8:].decode("utf-8", errors="replace"),
            }, ensure_ascii=False).encode("utf-8")
        self._retain(encoded)

    def _retain(self, encoded: bytes) -> None:
        while self.frames and self.retained_bytes + len(encoded) > self.max_bytes:
            self.retained_bytes -= len(self.frames.popleft())
            self.dropped_frames += 1
        if len(encoded) > self.max_bytes:
            self.dropped_frames += 1
            return
        self.frames.append(encoded)
        self.retained_bytes += len(encoded)

    def observe_native_failure(self, captured: NativeDiagnosticFrames | None) -> None:
        """Import only a failed native attempt's detached bounded tail.

        Reconstruct the portable JSON frame format on this cold path; raw
        malformed bytes are explicitly incomplete and are never replayable.
        """
        if captured is None or self.total_frames or self.frames:
            self.capture_errors += 1
            return
        self.total_frames = captured.total
        self.dropped_frames = captured.dropped
        self.truncated_frames = captured.truncated
        for frame in captured.frames:
            if not frame.truncated:
                try:
                    payload = json.loads(frame.data.decode("utf-8"), parse_constant=_invalid_json_constant,
                                         object_pairs_hook=_unique_json_object)
                    if not isinstance(payload, dict):
                        raise ValueError("native response frame is not an object")
                    self._observe_payload(frame.sequence, payload)
                    continue
                except Exception:
                    self.capture_errors += 1
            tail = frame.data[-self.max_bytes // 8:].decode("utf-8", errors="replace")
            marker = {"truncated": True} if frame.truncated else {"invalid_json": True}
            self._retain(json.dumps({
                "sequence": frame.sequence, **marker,
                "original_bytes": frame.original_bytes,
                "payload_tail": tail,
            }, ensure_ascii=False).encode("utf-8"))

    def save(
        self, exc: BaseException, *, request_context: Any = None,
        request_context_reader: Callable[[], Any] | None = None, **metadata: Any,
    ) -> Path | None:
        """Best effort: persistence must never replace the original failure."""
        temporary: str | None = None
        try:
            root = pal_log_root() / "llm-decode-failures"
            document = {
                "version": 1,
                "created_at": datetime.now(timezone.utc).isoformat(),
                "boundary": "transport_to_codec_json_frames",
                **metadata,
                "error_type": type(exc).__name__,
                "error": str(exc)[:4096],
                "traceback": "".join(traceback.TracebackException.from_exception(
                    exc, capture_locals=False,
                ).format())[-32768:],
                "total_frames": self.total_frames,
                "dropped_frames": self.dropped_frames,
                "truncated_frames": self.truncated_frames,
                "capture_errors": self.capture_errors,
                "complete_capture": not (self.dropped_frames or self.truncated_frames or self.capture_errors),
                "frames": [json.loads(frame) for frame in self.frames],
                "request_context": _read_context(request_context, request_context_reader),
            }
            with _WRITE_LOCK:
                root.mkdir(parents=True, exist_ok=True, mode=0o700)
                root.chmod(0o700)
                # Filesystem mtimes may tie even for sequential writes. Include
                # the wall-clock creation timestamp for deterministic retention.
                fd, temporary = tempfile.mkstemp(
                    prefix=f"decode-{time.time_ns():020d}-", suffix=".tmp", dir=root,
                )
                with os.fdopen(fd, "w", encoding="utf-8") as output:
                    json.dump(document, output, ensure_ascii=False)
                target = Path(temporary).with_suffix(".json")
                os.replace(temporary, target)
                temporary = None
                captures = sorted(root.glob("decode-*.json"), key=_capture_order)
                for expired in captures[:-MAX_CAPTURES]:
                    expired.unlink(missing_ok=True)
            return target
        except Exception as capture_error:
            logger.warning("Could not save LLM decode capture: %s", type(capture_error).__name__)
            return None
        finally:
            if temporary is not None:
                try:
                    Path(temporary).unlink(missing_ok=True)
                except OSError:
                    pass


def _invalid_json_constant(value: str) -> Any:
    raise ValueError(f"invalid JSON constant: {value}")


def _unique_json_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("ambiguous duplicate native JSON field")
        result[key] = value
    return result


def _capture_order(path: Path) -> tuple[int, str]:
    timestamp = path.name.split("-", 2)[1]
    # Older captures used random-only filenames; retain their filesystem time.
    if len(timestamp) == 20 and timestamp.isascii() and timestamp.isdecimal():
        return int(timestamp), path.name
    return path.stat().st_mtime_ns, path.name


def _read_context(identity: Any, reader: Callable[[], Any] | None) -> dict[str, Any] | None:
    if reader is None:
        return _bounded_context(identity)
    try:
        return _bounded_context(reader())
    except Exception as exc:
        # The native snapshot reader is diagnostic, not another business
        # operation. Preserve the original failure and frame capture even
        # if this optional read fails; explicitly mark the snapshot absent.
        return {
            "complete_capture": False,
            "snapshot_identity": thaw_json(identity),
            "capture_error": f"{type(exc).__name__}: {diagnostic_text(exc, limit=500)}",
        }


def _bounded_context(context: Any) -> dict[str, Any] | None:
    if context is None:
        return None
    value = thaw_json(context)
    encoded = json.dumps(value, ensure_ascii=False).encode("utf-8")
    if len(encoded) <= MAX_CONTEXT_BYTES:
        return {"complete_capture": True, "snapshot": value}
    return {
        "complete_capture": False,
        "original_bytes": len(encoded),
        "snapshot_identity": {
            key: value[key]
            for key in ("turn_id", "llm_round_index", "history_incarnation", "history_cut")
            if isinstance(value, dict) and key in value
        },
        "snapshot_tail": encoded[-MAX_CONTEXT_BYTES:].decode("utf-8", errors="replace"),
    }
