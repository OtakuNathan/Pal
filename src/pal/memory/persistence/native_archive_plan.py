"""Read-only archive reconciliation classification through the native contract."""
from __future__ import annotations

from enum import IntEnum
from typing import Any, Protocol, Sequence, cast


class ArchiveDisposition(IntEnum):
    PUBLISH = 0
    RETIRE_COVERED = 1
    VERIFY_PUBLISHED = 2
    OVERLAP = 3


RecordKey = tuple[str, str]
ArchiveDecision = tuple[int, ArchiveDisposition]
BatchValue = tuple[str, str, str, str, str | None, tuple[str, ...]]
PlanQuery = tuple[str, tuple[RecordKey, ...], tuple[str, ...], tuple[BatchValue, ...]]
PlanReceipt = tuple[int, tuple[tuple[int, int], ...]]


class ArchivePlanModule(Protocol):
    def plan_archive_reconciliation(self, value: PlanQuery) -> PlanReceipt: ...


class NativeArchivePlanner:
    def __init__(self, module: object) -> None:
        if not callable(getattr(module, "plan_archive_reconciliation", None)):
            raise RuntimeError("native archive reconciliation contract unavailable")
        self._module = cast(ArchivePlanModule, module)

    def plan(self, incarnation: str, live: set[RecordKey], compact_ids: frozenset[Any],
             batches: Sequence[dict[str, Any]]) -> tuple[ArchiveDecision, ...]:
        # _read authenticated and admitted each batch. Only detached IDs
        # cross here; no text, timestamps, paths or authority to do I/O.
        commands: tuple[BatchValue, ...] = tuple(
            (batch["kind"], batch["state"], batch["operation_id"], batch["source_incarnation"],
             target if isinstance(target := batch.get("target_incarnation"), str) else None,
             tuple(row["message_id"] for row in batch["records"]))
            for batch in batches)
        code, rows = self._module.plan_archive_reconciliation((
            incarnation, tuple(live), tuple(item for item in compact_ids if isinstance(item, str)), commands))
        if code != 0:
            raise ValueError("native archive reconciliation refused")
        decisions = tuple((index, ArchiveDisposition(disposition)) for index, disposition in rows)
        if len(decisions) != len(batches) or {index for index, _ in decisions} != set(range(len(batches))):
            raise ValueError("native archive reconciliation returned an invalid receipt")
        return decisions
