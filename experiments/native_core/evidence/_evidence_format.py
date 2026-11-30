"""Private on-disk encoding of comparable evidence v1.

Only python_boundary_evidence reads or writes these names; consumers pass the
run's `evidence_dir` to the shared reader. Layout of one run::

    <evidence_dir>/run.v1        identity, incarnation count, completion, counts
    <evidence_dir>/owner.v1      exclusive writer marker while a writer is open
    <evidence_dir>/aborted.v1    incompleteness marker written by abort()
    <evidence_dir>/inc-000001/   one directory per incarnation, 1-based
    <evidence_dir>/inc-000001/cut.v1      sealed restart cut with prefix counts
    <evidence_dir>/inc-000001/<lane>.v1   one streaming record file per lane

Lane files are lane-major, so the reader yields (incarnation, lane declaration
order, ordinal) without reordering or buffering a long run. A record line is::

    R1 <lane> <incarnation> <ordinal> <causes> <payload-bytes> <crc32>

<causes> is ``-`` or comma separated ``<incarnation>:<lane>:<ordinal>`` pairs
sorted in stream order. <crc32> is the lowercase zero padded IEEE CRC-32 of
every byte before its separating space, so a corrupted or truncated tail is a
diagnostic instead of a shorter comparable stream.
"""

from __future__ import annotations

import os
import zlib
from pathlib import Path

FORMAT = "pal-native-evidence/v1"
HEADER_NAME = "run.v1"
LOCK_NAME = "owner.v1"
ABORT_NAME = "aborted.v1"
CUT_NAME = "cut.v1"
LANE_SUFFIX = ".v1"
RECORD_PREFIX = "R1"

# Declaration order of python_edge.hpp EvidenceLane; also the reader's order.
LANES: tuple[str, ...] = ("resident", "history", "provider", "tool", "outbox", "delivery", "closure")
LANE_ORDINAL = {lane: ordinal for ordinal, lane in enumerate(LANES)}

COMPLETE_KEY = "complete"
INCARNATIONS_KEY = "incarnations"
FORMAT_KEY = "format"
COUNT_PREFIX = "count"
CUT_COUNT_PREFIX = "cut"


class EvidenceError(Exception):
    """Diagnostic failure of an evidence write, finalization or read."""


def incarnation_dir_name(incarnation: int) -> str:
    return f"inc-{incarnation:06d}"


def lane_file_name(lane: str) -> str:
    return f"{lane}{LANE_SUFFIX}"


def crc32_hex(data: bytes) -> str:
    return format(zlib.crc32(data) & 0xFFFFFFFF, "08x")


def causes_text(causes: list[tuple[int, str, int]]) -> str:
    if not causes:
        return "-"
    return ",".join(f"{incarnation}:{lane}:{ordinal}" for incarnation, lane, ordinal in causes)


def encode_record(
    lane: str,
    incarnation: int,
    ordinal: int,
    causes: list[tuple[int, str, int]],
    payload: str,
) -> bytes:
    body = (
        f"{RECORD_PREFIX} {lane} {incarnation} {ordinal} {causes_text(causes)} "
        f"{len(payload.encode('utf-8'))} {payload}"
    )
    return f"{body} {crc32_hex(body.encode('utf-8'))}\n".encode("utf-8")


def render_pairs(values: list[tuple[str, str]]) -> str:
    return "".join(f"{key}={value}\n" for key, value in values)


def parse_pairs(text: str, what: str) -> dict[str, str]:
    pairs: dict[str, str] = {}
    for line in text.splitlines():
        if not line:
            continue
        key, separator, value = line.partition("=")
        if not separator or not key:
            raise EvidenceError(f"{what}: malformed line {line!r}")
        if key in pairs:
            raise EvidenceError(f"{what}: duplicate key {key!r}")
        pairs[key] = value
    return pairs


def write_atomic(path: Path, text: str) -> None:
    """Replace `path` with `text` so a torn write never looks finalized."""
    temporary = path.with_name(f".{path.name}.tmp-{os.getpid()}")
    with open(temporary, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
        handle.flush()
        os.fsync(handle.fileno())
    os.replace(temporary, path)


def read_text(path: Path, what: str) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except OSError as exc:
        raise EvidenceError(f"{what}: unreadable {path.name}: {exc.strerror or exc}") from exc
    except UnicodeDecodeError as exc:
        raise EvidenceError(f"{what}: {path.name} is not UTF-8") from exc


def count_records(path: Path) -> int:
    """Count complete record lines; a torn tail or stray byte is a diagnostic."""
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise EvidenceError(f"record file {path.name}: unreadable: {exc.strerror or exc}") from exc
    if not data:
        return 0
    if not data.endswith(b"\n"):
        raise EvidenceError(f"record file {path.name}: truncated tail without newline")
    count = 0
    for line in data.split(b"\n")[:-1]:
        if not line.startswith(b"R1 "):
            raise EvidenceError(f"record file {path.name}: line {count + 1} is not a v1 record")
        count += 1
    return count
