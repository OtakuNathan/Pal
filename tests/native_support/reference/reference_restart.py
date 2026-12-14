"""Atomic publication of the restart readiness marker.

``python_edge.hpp`` fixes the content: the lowercase corpus SHA-256 plus LF in
``evidence_dir/restart-ready.v1``, written only after the durable round point and
its evidence cut are recoverable. The marker is not a final manifest, so it is
published with a same-directory rename and never appended to later.
"""
from __future__ import annotations

import os
from pathlib import Path

MARKER_NAME = "restart-ready.v1"
_HEX_DIGITS = frozenset("0123456789abcdef")


class RestartMarkerError(RuntimeError):
    """The readiness marker could not be published."""


def publish_restart_ready(evidence_dir: Path, corpus_sha256: str) -> Path:
    """Atomically publish the verified digest; return the marker path."""
    digest = str(corpus_sha256 or "")
    if len(digest) != 64 or any(character not in _HEX_DIGITS for character in digest):
        raise RestartMarkerError("restart marker requires the lowercase corpus SHA-256")
    directory = Path(evidence_dir)
    if not directory.is_dir():
        raise RestartMarkerError(f"evidence directory does not exist: {directory}")
    marker = directory / MARKER_NAME
    temporary = directory / f".{MARKER_NAME}.{os.getpid()}.tmp"
    try:
        with open(temporary, "wb") as handle:
            handle.write(digest.encode("ascii") + b"\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temporary, marker)
    except OSError as error:
        try:
            temporary.unlink(missing_ok=True)
        except OSError:
            pass
        raise RestartMarkerError(f"cannot publish restart marker: {error}") from error
    try:
        directory_fd = os.open(directory, os.O_RDONLY)
    except OSError:
        return marker
    try:
        os.fsync(directory_fd)
    except OSError:
        pass
    finally:
        os.close(directory_fd)
    return marker
