"""Native revision and tombstone owner; lexical text adapter only."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
import json
from pathlib import Path
from typing import Any, Protocol, cast

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory


class Operation(IntEnum):
    DELETED_REFS = 0
    IS_DELETED = 1
    INHERIT = 2
    FORGET = 3
    HISTORY = 4
    PENDING = 5
    UNARCHIVED = 6
    FLUSH = 7
    SEARCH = 8


class Stage(IntEnum):
    COMPLETE = 0
    INPUT = 1
    OPEN = 2
    BEGIN = 3
    SOURCE = 4
    LEASE = 5
    READ = 6
    STALE = 7
    WRITE = 8
    COMMIT = 9
    CLEANUP = 10


class Extent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


@dataclass(frozen=True, slots=True)
class Receipt:
    stage: Stage
    system: int
    sqlite: int
    cleanup: int
    extent: Extent
    rows: tuple[str, ...]


class NativeRevisionArchiveError(RuntimeError):
    def __init__(self, receipt: Receipt) -> None:
        self.receipt = receipt
        super().__init__(f"native revision archive refused at {receipt.stage.name.lower()} "
                         f"(system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"extent={receipt.extent.name.lower()})")


_Wire = tuple[int, int, int, int, int, tuple[str, ...]]
Revision = tuple[str, int, str, str, str]


class _Module(Protocol):
    MEMORY_REVISION_ARCHIVE_ENABLED: int
    def memory_revision_archive(self, root: str, operation: int, generation: str, payload: str, stamp: str) -> _Wire: ...


def _revision(raw: str) -> Revision:
    row = json.loads(raw)
    if (not isinstance(row, list) or len(row) != 5 or type(row[1]) is not int
            or any(not isinstance(row[at], str) for at in (0, 2, 3, 4))):
        raise RuntimeError("native revision archive returned an invalid row")
    return cast(Revision, tuple(row))


def _lexical_text(row: Revision) -> str | None:
    try:
        doc = json.loads(row[2])
        if not isinstance(doc, dict):
            return None
        return "\n".join(str(doc.get(key) or "") for key in ("title", "summary", "search_text", "rendered"))
    except (TypeError, ValueError):
        # The native writer can skip an already archived or tombstoned
        # identity, but must refuse an unrepresentable new revision.
        return None


def _historical(row: Revision) -> dict[str, Any]:
    document = json.loads(row[2])
    document.pop("original_index", None)
    return {"document": document, "historical": True, "successors": json.loads(row[3]), "reason": row[4]}


class NativeRevisionArchive:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        self._call = bind_native_factory(
            lambda: ((declared.MEMORY_REVISION_ARCHIVE_ENABLED,), declared.memory_revision_archive),
            (1,), "native memory revision archive contract unavailable")

    def perform(self, root: Path, operation: Operation, generation: str = "", payload: object = None) -> tuple[str, ...]:
        stage, system, code, cleanup, extent, rows = self._call(
            str(root.resolve()), int(operation), generation, json.dumps(payload, ensure_ascii=False), utc_now())
        receipt = Receipt(Stage(stage), system, code, cleanup, Extent(extent), rows)
        write = operation in (Operation.INHERIT, Operation.FORGET, Operation.FLUSH)
        if (receipt.stage is not Stage.COMPLETE or system or code or cleanup
                or receipt.extent is not (Extent.COMMITTED if write else Extent.NOT_APPLIED)):
            raise NativeRevisionArchiveError(receipt)
        if operation in (Operation.INHERIT, Operation.FLUSH) and rows:
            raise NativeRevisionArchiveError(receipt)
        return rows

    def deleted_refs(self, root: Path) -> set[str]:
        return set(self.perform(root, Operation.DELETED_REFS))

    def is_deleted(self, root: Path, ref: str) -> bool:
        result = self.perform(root, Operation.IS_DELETED, payload=ref)
        if result not in ((), (ref,)):
            raise RuntimeError("native tombstone owner returned an invalid identity")
        return bool(result)

    def inherit(self, root: Path, refs: set[str]) -> None:
        self.perform(root, Operation.INHERIT, payload=sorted(refs))

    def forget(self, root: Path, generation: str, ref: str) -> set[str]:
        result = set(self.perform(root, Operation.FORGET, generation, ref))
        if ref not in result:
            raise RuntimeError("native tombstone owner omitted the forgotten identity")
        return result

    def snapshot(self, root: Path, generation: str, *, unarchived: bool) -> tuple[Revision, ...]:
        return tuple(_revision(raw) for raw in self.perform(
            root, Operation.UNARCHIVED if unarchived else Operation.PENDING, generation))

    def tokenized_revisions(self, root: Path, generation: str) -> list[list[object]]:
        from pal.shared.text_search import jieba_fts_text

        rows: list[list[object]] = []
        for row in self.snapshot(root, generation, unarchived=True):
            text = _lexical_text(row)
            rows.append([*row, jieba_fts_text(text) if text is not None else None])
        return rows

    def flush(self, root: Path, generation: str) -> None:
        self.perform(root, Operation.FLUSH, generation, self.tokenized_revisions(root, generation))

    def history(self, root: Path, generation: str, ref: str, external: set[str]) -> list[dict[str, Any]]:
        return [_historical(_revision(raw)) for raw in self.perform(
            root, Operation.HISTORY, generation, {"ref": ref, "deleted": sorted(external)})]

    def search(self, root: Path, generation: str, query: str, limit: int, external: set[str]) -> list[dict[str, Any]]:
        from pal.shared.text_search import compile_jieba_fts_queries, jieba_search_terms

        rows: list[list[object]] = []
        if generation:
            for row in self.snapshot(root, generation, unarchived=False):
                text = _lexical_text(row)
                rows.append([*row, jieba_search_terms(text) if text is not None else None])
        payload = {"queries": [text for text, _ in compile_jieba_fts_queries(query)],
                   "terms": jieba_search_terms(query), "rows": rows, "limit": limit, "deleted": sorted(external)}
        return [_historical(_revision(raw)) for raw in self.perform(root, Operation.SEARCH, generation, payload)]
