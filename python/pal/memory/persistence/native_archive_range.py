"""Batch-level archive range receipts; no resident per-message index."""
from __future__ import annotations

from datetime import datetime, timezone
from enum import IntEnum
import hashlib
import json
from pathlib import Path
from typing import Callable, Any, Iterable, Mapping, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory, require_native_version
from pal.memory.persistence.conversation import ConversationTextJournal


class RangeCode(IntEnum):
    OK = 0
    INVALID = 1
    IO = 2
    BUSY = 3
    CONFLICT = 4
    DIGEST_UNAVAILABLE = 5
    UNAVAILABLE = 6
    INCOMPLETE = 7


class RangeExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


class BatchStage(IntEnum):
    COMPLETE = 0
    VALIDATION = 1
    DIRECTORY = 2
    RANGE = 3
    CURSOR = 4
    BOUNDARY = 5


Stamp = tuple[int, int, int, int, int, int, int]
Boundary = tuple[Stamp | None, str, bool]
Receipt = tuple[int, int, int, int, Boundary]
Partition = tuple[str, Boundary, str, bytes]
Proof = tuple[str, Boundary, int, str]
BatchReceipt = tuple[int, int, Receipt, int, tuple[Receipt, ...]]


MembershipQuery = tuple[str, tuple[tuple[str, tuple[tuple[str, str], ...]], ...]]


class MembershipModule(Protocol):
    ARCHIVE_MEMBERSHIP_ENABLED: int
    def verify_archive_membership(self, query: MembershipQuery) -> tuple[Receipt, bool]: ...


def contains_published_rows(verify: Callable[[MembershipQuery], tuple[Receipt, bool]], root: Path, writer: ConversationTextJournal,
                            rows: Iterable[Mapping[str, Any]]) -> bool:
    """Late-case proof; the date adapter contributes only selected keys."""
    if writer.directory.resolve() != (root / "data" / "conversation-history").resolve():
        raise ValueError("archive membership requires the resident daily directory")
    days: dict[str, list[tuple[str, str]]] = {}
    for row in rows:
        key = row["conversation_id"], row["message_id"]
        if any(type(value) is not str for value in key):
            raise ValueError("invalid archive membership identity")
        days.setdefault(writer.record_path(dict(row)).stem, []).append(key)
    return accept_membership(verify((str(root), tuple((day, tuple(keys)) for day, keys in days.items()))))


def accept_membership(value: tuple[Receipt, bool]) -> bool:
    receipt, covered = value
    raw_code, raw_extent, system, written, _ = receipt
    code, extent = RangeCode(raw_code), RangeExtent(raw_extent)
    if code is RangeCode.INVALID:
        raise ValueError("invalid daily conversation record or header")
    if code is not RangeCode.OK:
        raise ArchiveRangeError(code, extent, system, written)
    if extent is not RangeExtent.NOT_APPLIED or system or written or type(covered) is not bool:
        raise ValueError("invalid archive membership receipt")
    return covered


class RangeModule(Protocol):
    ARCHIVE_RANGE_ENABLED: int
    def probe_archive_range(self, value: tuple[str, str]) -> Receipt: ...
    def probe_archive_cursor(self, value: tuple[str, str]) -> tuple[Receipt, bool]: ...
    def publish_archive_batch(self, value: tuple[str, tuple[Partition, ...]]) -> BatchReceipt: ...


class ArchiveRangeError(OSError):
    def __init__(self, code: RangeCode, extent: RangeExtent, system: int, written: int, *,
                 stage: BatchStage | None = None, index: int = 0, cleanup: int = 0):
        self.code, self.extent, self.system, self.written = code, extent, system, written
        self.stage, self.index, self.cleanup = stage, index, cleanup
        prefix = "archive range" if stage is None else f"archive batch {stage.name.lower()} at partition {index}"
        super().__init__(f"{prefix} {code.name.lower()}; extent={extent.name.lower()}; "
                         f"errno={system}; written={written}; cleanup={cleanup}")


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


def _encode(rows: list[dict[str, Any]]) -> bytes:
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
        native = cast(RangeModule, module)
        failure = "native archive range contract unavailable"
        require_native_version(lambda: native.ARCHIVE_RANGE_ENABLED, 2, failure)
        self._probe_range = bind_native_factory(lambda: ((), native.probe_archive_range), (), failure)
        self._probe_cursor = bind_native_factory(lambda: ((), native.probe_archive_cursor), (), failure)
        self._publish_batch = bind_native_factory(lambda: ((), native.publish_archive_batch), (), failure)
        self.root = root
        self._cursors = root / "data" / "core" / "history-archive-cursors"

    def layout_ready(self) -> bool:
        path = self.root / "data" / "core" / "history-layout.json"
        if not path.exists():
            return False
        value = json.loads(path.read_text(encoding="utf-8"))
        return (isinstance(value, dict) and value.get("schema_version") == 1
                and value.get("phase") == "done")

    @staticmethod
    def _probe_receipt(receipt: Receipt) -> Boundary:
        code, extent, system, written, boundary = receipt
        if code != RangeCode.OK:
            raise ArchiveRangeError(RangeCode(code), RangeExtent(extent), system, written)
        if extent != RangeExtent.NOT_APPLIED or written:
            raise ValueError("invalid archive probe receipt")
        return _boundary(boundary)

    def _probe(self, day: str) -> Boundary:
        return self._probe_receipt(self._probe_range((str(self.root), day)))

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
        receipt, known = self._probe_cursor((str(self.root), day))
        current = self._probe_receipt(receipt)
        if not current[2]:
            raise ValueError("daily conversation has an unowned incomplete tail")
        if known:
            return current
        self._validate_existing(writer.directory / (day + ".jsonl"))
        if self._probe(day) != current:
            raise ValueError("daily conversation changed during cold validation")
        return current

    def _partitions(self, writer: ConversationTextJournal, batch: dict[str, Any]) -> dict[str, list[dict[str, Any]]]:
        if writer.directory != self.root / "data" / "conversation-history":
            raise ValueError("archive range writer directory mismatch")
        if batch["timezone"] != str(writer.timezone):
            raise ValueError("archive range writer timezone mismatch")
        partitions: dict[str, list[dict[str, Any]]] = {}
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
    def _content(writer: ConversationTextJournal, day: str, rows: list[dict[str, Any]], base: Boundary,
                 recorded_at: str) -> bytes:
        if base[0] is not None and base[0][2]:
            return _encode(rows)
        header = {"type": "header", "schema_version": 2, "kind": "daily_dialogue",
                  "date": day, "timezone": str(writer.timezone), "recorded_at": recorded_at,
                  "redaction": "recognizable_credentials"}
        return _encode([header, *rows])

    def prepare(self, writer: ConversationTextJournal, batch: dict[str, Any]) -> dict[str, Any]:
        if not self.layout_ready():
            raise ValueError("archive range publication requires the migrated daily layout")
        recorded_at = datetime.now(timezone.utc).isoformat()
        ranges = []
        for day, rows in self._partitions(writer, batch).items():
            base = self._prepare_boundary(writer, day)
            content = self._content(writer, day, rows, base, recorded_at)
            ranges.append({"day": day, "base": base, "size": len(content), "digest": _digest(content)})
        return {"recorded_at": recorded_at, "ranges": ranges}

    def commands(self, writer: ConversationTextJournal, batch: dict[str, Any], plan: dict[str, Any]) -> tuple[Partition, ...]:
        if not self.layout_ready():
            raise ValueError("archive range publication requires the migrated daily layout")
        if (not isinstance(plan, dict) or set(plan) != {"recorded_at", "ranges"}
                or not isinstance(plan["recorded_at"], str) or not plan["recorded_at"]
                or not isinstance(plan["ranges"], list)):
            raise ValueError("invalid archive range plan")
        partitions = self._partitions(writer, batch)
        if len(partitions) != len(plan["ranges"]):
            raise ValueError("archive range partition mismatch")
        commands: list[Partition] = []
        # Build one immutable typed command. Native validates every digest
        # and all date identities before opening the whole batch for I/O.
        for (day, rows), recorded in zip(partitions.items(), plan["ranges"], strict=True):
            if (not isinstance(recorded, dict) or set(recorded) != {"day", "base", "size", "digest"}
                    or recorded["day"] != day or type(recorded["size"]) is not int):
                raise ValueError("invalid archive range partition")
            base = _boundary(recorded["base"])
            content = self._content(writer, day, rows, base, plan["recorded_at"])
            digest = recorded["digest"]
            if not base[2] or not isinstance(digest, str) or recorded["size"] != len(content):
                raise ValueError("archive range content does not match prepared proof")
            commands.append((day, base, digest, content))
        return tuple(commands)

    def publish(self, writer: ConversationTextJournal, batch: dict[str, Any], plan: dict[str, Any]) -> None:
        commands = self.commands(writer, batch, plan)
        self.accept_receipt(writer, commands, self._publish_batch((str(self.root), commands)))

    @staticmethod
    def accept_receipt(writer: ConversationTextJournal, commands: tuple[Partition, ...], result: BatchReceipt) -> None:
        proofs = tuple((day, base, len(content), digest) for day, base, digest, content in commands)
        NativeArchiveBatchWriter._accept_proofs(writer, proofs, result)

    @staticmethod
    def accept_calendar_receipt(writer: ConversationTextJournal, proofs: tuple[Proof, ...], result: BatchReceipt) -> None:
        raw_stage, index, refusal, cleanup, joined = result
        stage = BatchStage(raw_stage)
        if stage in (BatchStage.VALIDATION, BatchStage.BOUNDARY):
            if proofs or joined or index < 0 or refusal[0] == RangeCode.OK:
                raise ValueError("invalid native daily archive preparation receipt")
            code, extent, system, written, _ = refusal
            raise ArchiveRangeError(RangeCode(code), RangeExtent(extent), system, written,
                                    stage=stage, index=index, cleanup=cleanup)
        previous = ""
        for day, raw, size, digest in proofs:
            base = _boundary(raw)
            date = (day == "undated" or (len(day) == 10 and day[4] == day[7] == "-"
                    and all(c in "0123456789" for i, c in enumerate(day) if i not in (4, 7))))
            if (not date or day <= previous or not base[2] or type(size) is not int or size <= 0
                    or not isinstance(digest, str) or len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest)):
                raise ValueError("invalid native daily archive proof")
            previous = day
        NativeArchiveBatchWriter._accept_proofs(writer, proofs, result)

    @staticmethod
    def _accept_proofs(writer: ConversationTextJournal, proofs: tuple[Proof, ...], result: BatchReceipt) -> None:
        writer.last_bytes = 0
        raw_stage, index, refusal, cleanup, joined = result
        stage = BatchStage(raw_stage)
        if stage is BatchStage.COMPLETE:
            valid = index == len(proofs) == len(joined) and refusal[0] == RangeCode.OK and not cleanup
        elif stage is BatchStage.VALIDATION:
            valid = 0 <= index < len(proofs) and not joined and refusal[0] != RangeCode.OK
        elif stage is BatchStage.DIRECTORY:
            valid = bool(proofs) and index == 0 and not joined and refusal[0] != RangeCode.OK
        else:
            valid = 0 <= index < len(proofs) and index == len(joined) and refusal[0] != RangeCode.OK
        if not valid:
            raise ValueError("invalid archive batch receipt")
        for (day, base, size, _), receipt in zip(proofs[:len(joined)], joined, strict=True):
            code, extent, _, written, raw = receipt
            boundary = _boundary(raw)
            end = (base[0][2] if base[0] is not None else 0) + size
            if (code != RangeCode.OK or extent != RangeExtent.COMMITTED or boundary[0] is None or boundary[0][2] < end
                    or not 0 <= written <= size
                    or (written and boundary[0][2] != end)
                    or (boundary[0][2] == end and not boundary[2])):
                raise ValueError("invalid archive publication receipt")
            writer.path = writer.directory / (day + ".jsonl")
            writer.last_bytes += written
        if stage is not BatchStage.COMPLETE:
            code, extent, system, written, _ = refusal
            raise ArchiveRangeError(RangeCode(code), RangeExtent(extent), system, written,
                                    stage=stage, index=index, cleanup=cleanup)
        writer.clear_cache()
