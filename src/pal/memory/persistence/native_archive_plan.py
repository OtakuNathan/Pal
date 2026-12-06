"""Read-only archive reconciliation classification through the native contract."""
from __future__ import annotations

from enum import IntEnum
from typing import Any, Protocol, cast


class ArchiveDisposition(IntEnum):
    PUBLISH = 0
    RETIRE_COVERED = 1
    VERIFY_PUBLISHED = 2
    OVERLAP = 3


RecordKey = tuple[str, str]
ArchiveDecision = tuple[int, ArchiveDisposition]
BatchValue = tuple[str, str, str, str, str | None, tuple[str, ...]]
PlanQuery = tuple[str, tuple[RecordKey, ...], tuple[str, ...], tuple[BatchValue, ...]]
AuthenticatedPlanQuery = tuple[str, tuple[RecordKey, ...], tuple[str, ...], tuple[tuple[str, dict[str, Any]], ...]]
PlanReceipt = tuple[int, tuple[tuple[int, int], ...]]
AdmissionReceipt = tuple[int, BatchValue | None]


class ArchiveAdmissionCode(IntEnum):
    OK = 0
    INVALID_BATCH = 1
    INVALID_RECORD = 2
    HASH_UNAVAILABLE = 3


class ArchivePlanCode(IntEnum):
    OK = 0
    INVALID = 1
    INVALID_BATCH = 2
    INVALID_RECORD = 3
    HASH_UNAVAILABLE = 4


class ArchivePlanModule(Protocol):
    def plan_archive_reconciliation(self, value: PlanQuery) -> PlanReceipt: ...
    def admit_archive_batch(self, value: tuple[str, dict[str, Any]]) -> AdmissionReceipt: ...
    def plan_authenticated_archive_reconciliation(self, value: AuthenticatedPlanQuery) -> PlanReceipt: ...


class NativeArchivePlanner:
    def __init__(self, module: object) -> None:
        if (not callable(getattr(module, "plan_archive_reconciliation", None))
                or not callable(getattr(module, "admit_archive_batch", None))
                or not callable(getattr(module, "plan_authenticated_archive_reconciliation", None))):
            raise RuntimeError("native archive reconciliation contract unavailable")
        self._module = cast(ArchivePlanModule, module)

    def admit(self, filename: str, payload: dict[str, Any]) -> BatchValue:
        code, batch = self._module.admit_archive_batch((filename, payload))
        status = ArchiveAdmissionCode(code)
        if status is ArchiveAdmissionCode.INVALID_BATCH:
            raise ValueError("invalid history outbox batch")
        if status is ArchiveAdmissionCode.INVALID_RECORD:
            raise ValueError("invalid history outbox record")
        if status is ArchiveAdmissionCode.HASH_UNAVAILABLE:
            raise ValueError("history outbox identity digest unavailable")
        if status is not ArchiveAdmissionCode.OK or batch is None:
            raise ValueError("native archive admission returned an invalid receipt")
        return batch

    def plan_admitted(self, incarnation: str, live: set[RecordKey], compact_ids: frozenset[Any],
                      commands: tuple[BatchValue, ...]) -> tuple[ArchiveDecision, ...]:
        return self._decisions(self._module.plan_archive_reconciliation((
            incarnation, tuple(live), tuple(item for item in compact_ids if isinstance(item, str)), commands)), len(commands))

    def plan_authenticated(self, incarnation: str, live: set[RecordKey], compact_ids: frozenset[Any],
                           batches: tuple[tuple[str, dict[str, Any]], ...]) -> tuple[ArchiveDecision, ...]:
        return self._decisions(self._module.plan_authenticated_archive_reconciliation((
            incarnation, tuple(live), tuple(item for item in compact_ids if isinstance(item, str)), batches)), len(batches))

    @staticmethod
    def _decisions(receipt: PlanReceipt, count: int) -> tuple[ArchiveDecision, ...]:
        code, rows = receipt
        status = ArchivePlanCode(code)
        if status is ArchivePlanCode.INVALID_BATCH:
            raise ValueError("invalid history outbox batch")
        if status is ArchivePlanCode.INVALID_RECORD:
            raise ValueError("invalid history outbox record")
        if status is ArchivePlanCode.HASH_UNAVAILABLE:
            raise ValueError("history outbox identity digest unavailable")
        if status is not ArchivePlanCode.OK:
            raise ValueError("native archive reconciliation refused")
        decisions = tuple((index, ArchiveDisposition(disposition)) for index, disposition in rows)
        if len(decisions) != count or {index for index, _ in decisions} != set(range(count)):
            raise ValueError("native archive reconciliation returned an invalid receipt")
        return decisions
