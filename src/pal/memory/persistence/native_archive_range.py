"""Batch-level archive range receipts; no resident per-message index."""
from __future__ import annotations

from datetime import datetime, timezone
from enum import IntEnum
import hashlib
import json
from pathlib import Path
from typing import Any, Protocol, cast

from pal.memory.persistence.checkpoint import atomic_json
from pal.memory.persistence.conversation import ConversationTextJournal


class RangeCode(IntEnum):
    OK = 0
    INVALID = 1
    IO = 2
    BUSY = 3
    CONFLICT = 4
    DIGEST_UNAVAILABLE = 5


class RangeExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


Stamp = tuple[int, int, int, int, int, int, int]
Boundary = tuple[Stamp | None, str, bool]
Receipt = tuple[int, int, int, int, Boundary]


class RangeModule(Protocol):
    ARCHIVE_RANGE_ENABLED: int
    def probe_archive_range(self, value: tuple[str, str]) -> Receipt: ...
    def publish_archive_range(self, value: tuple[str, str, Boundary, str, bytes]) -> Receipt: ...


class ArchiveRangeError(OSError):
    def __init__(self, code: RangeCode, extent: RangeExtent, system: int, written: int):
        self.code, self.extent, self.system, self.written = code, extent, system, written
        super().__init__(f"archive range {code.name.lower()}; extent={extent.name.lower()}; "
                         f"errno={system}; written={written}")


def _digest(content: bytes) -> str:
    return hashlib.sha256(content).hexdigest()


def _boundary(value: Any) -> Boundary:
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError("invalid archive boundary")
    raw, anchor, complete = value
    if (not isinstance(anchor, str) or len(anchor) != 64 or any(c not in "0123456789abcdef" for c in anchor)
            or type(complete) is not bool):
        raise ValueError("invalid archive boundary")
    if raw is None:
        return None, anchor, complete
    if (not isinstance(raw, (list, tuple)) or len(raw) != 7
            or any(type(n) is not int for n in raw)
            or any(not 0 <= n < 2**64 for n in raw[:3])
            or any(not -(2**63) <= n < 2**63 for n in (raw[3], raw[5]))
            or any(not 0 <= n < 10**9 for n in (raw[4], raw[6]))):
        raise ValueError("invalid archive file stamp")
    return cast(Stamp, tuple(raw)), anchor, complete


def _encode(rows: list[dict]) -> bytes:
    # The encrypted outbox sorts object keys. Reconstruct exactly the same
    # bytes before and after a restart without persisting a second body copy.
    return "".join(json.dumps(row, ensure_ascii=False, sort_keys=True, separators=(",", ":")) + "\n"
                   for row in rows).encode("utf-8")


class NativeArchiveBatchWriter:
    """The existing outbox owns pending tasks; C++ owns append range I/O.

    The small per-day cursor is a cold-validation hint, not publication
    authority. Only an exact range receipt can complete a pending task.
    """

    def __init__(self, root: Path, module: object) -> None:
        if (getattr(module, "ARCHIVE_RANGE_ENABLED", 0) != 1
                or not callable(getattr(module, "probe_archive_range", None))
                or not callable(getattr(module, "publish_archive_range", None))):
            raise RuntimeError("native archive range contract unavailable")
        self.root = root
        self._native = cast(RangeModule, module)
        self._cursors = root / "data" / "core" / "history-archive-cursors"

    def layout_ready(self) -> bool:
        path = self.root / "data" / "core" / "history-layout.json"
        if not path.exists():
            return False
        value = json.loads(path.read_text(encoding="utf-8"))
        return (isinstance(value, dict) and value.get("schema_version") == 1
                and value.get("phase") == "done")

    def _probe(self, day: str) -> Boundary:
        code, extent, system, written, boundary = self._native.probe_archive_range((str(self.root), day))
        if code != RangeCode.OK:
            raise ArchiveRangeError(RangeCode(code), RangeExtent(extent), system, written)
        if extent != RangeExtent.NOT_APPLIED or written:
            raise ValueError("invalid archive probe receipt")
        return _boundary(boundary)

    def _cursor(self, day: str) -> Path:
        return self._cursors / (day + ".json")

    @staticmethod
    def _validate_existing(path: Path) -> None:
        # Cold adoption/changed-file validation only. No fingerprint table:
        # format and identity shape are the only required historical facts.
        with path.open("rb") as stream:
            for index, line in enumerate(stream):
                if not line.endswith(b"\n"):
                    raise ValueError("daily conversation has an unowned incomplete tail")
                record = json.loads(line)
                if not isinstance(record, dict):
                    raise ValueError("invalid daily conversation record")
                if not index:
                    if (record.get("type") != "header" or record.get("schema_version") != 2
                            or record.get("kind") != "daily_dialogue" or record.get("date") != path.stem):
                        raise ValueError("daily conversation header mismatch")
                elif record.get("type") == "message":
                    # Preserve the old reader's hashable identity contract.
                    hash((record["conversation_id"], record["message_id"]))
                else:
                    raise ValueError("invalid daily conversation record")

    def _prepare_boundary(self, writer: ConversationTextJournal, day: str) -> Boundary:
        current = self._probe(day)
        if not current[2]:
            raise ValueError("daily conversation has an unowned incomplete tail")
        if current[0] is None or not current[0][2]:
            return current
        cursor = self._cursor(day)
        if cursor.exists():
            prior = json.loads(cursor.read_text(encoding="utf-8"))
            if (not isinstance(prior, dict) or set(prior) != {"schema_version", "boundary"}
                    or prior["schema_version"] != 1):
                raise ValueError("invalid daily conversation cursor")
            if _boundary(prior["boundary"]) == current:
                return current
        self._validate_existing(writer.directory / (day + ".jsonl"))
        if self._probe(day) != current:
            raise ValueError("daily conversation changed during cold validation")
        return current

    def _partitions(self, writer: ConversationTextJournal, batch: dict) -> dict[str, list[dict]]:
        if writer.directory != self.root / "data" / "conversation-history":
            raise ValueError("archive range writer directory mismatch")
        if batch["timezone"] != str(writer.timezone):
            raise ValueError("archive range writer timezone mismatch")
        partitions: dict[str, list[dict]] = {}
        identities: set[tuple[str, str]] = set()
        for row in batch["records"]:
            key = (row["conversation_id"], row["message_id"])
            if key in identities:
                raise ValueError("duplicate identity in frozen archive batch")
            identities.add(key)
            day = writer.record_path(row).stem
            partitions.setdefault(day, []).append(row)
        return dict(sorted(partitions.items()))

    @staticmethod
    def _content(writer: ConversationTextJournal, day: str, rows: list[dict], base: Boundary,
                 recorded_at: str) -> bytes:
        if base[0] is not None and base[0][2]:
            return _encode(rows)
        header = {"type": "header", "schema_version": 2, "kind": "daily_dialogue",
                  "date": day, "timezone": str(writer.timezone), "recorded_at": recorded_at,
                  "redaction": "recognizable_credentials"}
        return _encode([header, *rows])

    def prepare(self, writer: ConversationTextJournal, batch: dict) -> dict:
        if not self.layout_ready():
            raise ValueError("archive range publication requires the migrated daily layout")
        recorded_at = datetime.now(timezone.utc).isoformat()
        ranges = []
        for day, rows in self._partitions(writer, batch).items():
            base = self._prepare_boundary(writer, day)
            content = self._content(writer, day, rows, base, recorded_at)
            ranges.append({"day": day, "base": base, "size": len(content), "digest": _digest(content)})
        return {"recorded_at": recorded_at, "ranges": ranges}

    def publish(self, writer: ConversationTextJournal, batch: dict, plan: dict) -> None:
        if not self.layout_ready():
            raise ValueError("archive range publication requires the migrated daily layout")
        if (not isinstance(plan, dict) or set(plan) != {"recorded_at", "ranges"}
                or not isinstance(plan["recorded_at"], str) or not plan["recorded_at"]
                or not isinstance(plan["ranges"], list)):
            raise ValueError("invalid archive range plan")
        partitions = self._partitions(writer, batch)
        if len(partitions) != len(plan["ranges"]):
            raise ValueError("archive range partition mismatch")
        commands = []
        # Validate the complete immutable plan before any publication.
        for (day, rows), recorded in zip(partitions.items(), plan["ranges"], strict=True):
            if (not isinstance(recorded, dict) or set(recorded) != {"day", "base", "size", "digest"}
                    or recorded["day"] != day or type(recorded["size"]) is not int):
                raise ValueError("invalid archive range partition")
            base = _boundary(recorded["base"])
            content = self._content(writer, day, rows, base, plan["recorded_at"])
            digest = _digest(content)
            if not base[2] or recorded["digest"] != digest or recorded["size"] != len(content):
                raise ValueError("archive range content does not match prepared proof")
            commands.append((day, base, digest, content))
        writer.last_bytes = 0
        for day, base, digest, content in commands:
            code, extent, system, written, raw = self._native.publish_archive_range(
                (str(self.root), day, base, digest, content))
            if code != RangeCode.OK:
                raise ArchiveRangeError(RangeCode(code), RangeExtent(extent), system, written)
            boundary = _boundary(raw)
            end = (base[0][2] if base[0] is not None else 0) + len(content)
            if (extent != RangeExtent.COMMITTED or boundary[0] is None or boundary[0][2] < end
                    or not 0 <= written <= len(content)
                    or (written and boundary[0][2] != end)
                    or (boundary[0][2] == end and not boundary[2])):
                raise ValueError("invalid archive publication receipt")
            # A resurrected receipt may precede a later range. Acknowledge
            # only its verified bytes; do not adopt or regress the later
            # file's cursor on that old task's authority.
            if boundary[0][2] == end:
                atomic_json(self._cursor(day), {"schema_version": 1, "boundary": boundary})
            writer.path = writer.directory / (day + ".jsonl")
            writer.last_bytes += written
        writer.clear_cache()
