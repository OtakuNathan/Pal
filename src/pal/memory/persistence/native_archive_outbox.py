"""Cold JSON value adapter for the native encrypted archive task ledger."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
import json
from pathlib import Path
import time
from typing import Any, Iterable, Mapping, Protocol, cast



from pal.foundation.native_contracts import bind_native_factory, require_native_version
from pal.memory.persistence.native_archive_range import BatchReceipt, Proof, MembershipModule, Receipt as RangeReceipt, contains_published_rows
from pal.memory.persistence.conversation import ConversationTextJournal
from pal.memory.persistence.native_archive_plan import ArchiveDisposition, RecordKey


class OutboxCode(IntEnum):
    OK = 0
    MISSING = 1
    INVALID = 2
    IO = 3
    BUSY = 4
    AUTHENTICATION = 5
    LIMIT = 6
    UNAVAILABLE = 7
    STALE = 8
    CONFLICT = 9
    INVALID_TIMEZONE = 10
    CALENDAR_RANGE = 11
    MASTER_KEY = 12


class OutboxExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


class TaskStage(IntEnum):
    COMPLETE = 0
    ADMISSION = 1
    VALIDATION = 2
    PERSIST = 3
    PUBLISH = 4
    RETIRE = 5
    BOUNDARY = 6
    CALENDAR = 7


class ReconcileStage(IntEnum):
    COMPLETE = 0
    ADMISSION = 1
    OVERLAP = 2
    MEMBERSHIP = 3
    PROMOTION = 4
    CALENDAR = 5
    RETIRE = 6
    LEGACY = 7
    RANGE_CONTRACT = 8


class OutboxState(IntEnum):
    PREPARED = 0
    COMMITTED = 1


class OutboxMode(IntEnum):
    LEGACY = 0
    RANGES = 1
    CALENDAR = 2


Checkpoint = tuple[str, tuple[RecordKey, ...], tuple[str, ...]]
ExpectedRecord = tuple[str, str]
PendingValue = tuple[str, str, str, str, int, int, bool, int, bytes | None]


@dataclass(frozen=True)
class PendingArchive:
    name: str
    operation: str
    timezone: str
    digest: str
    state: OutboxState
    mode: OutboxMode
    planned: bool
    disposition: ArchiveDisposition
    cold_payload: dict[str, Any] | None


Receipt = tuple[int, int, int, int]
ReadReceipt = tuple[Receipt, tuple[tuple[str, bytes], ...]]
TaskReceipt = tuple[int, Receipt, BatchReceipt]
DailyReceipt = tuple[TaskReceipt, tuple[Proof, ...]]
MembershipReceipt = tuple[RangeReceipt, bool]
PlanReceipt = tuple[Receipt, tuple[PendingValue, ...]]
ReconcileReceipt = tuple[int, Receipt, tuple[DailyReceipt, ...], PlanReceipt, MembershipReceipt]


@dataclass(frozen=True)
class Reconciliation:
    stage: ReconcileStage
    receipt: Receipt
    joined: tuple[DailyReceipt, ...]
    legacy: PendingArchive | None
    membership: MembershipReceipt



class OutboxBinding(Protocol):
    def status(self) -> Receipt: ...
    def read(self, name: str) -> ReadReceipt: ...
    def read_all(self) -> ReadReceipt: ...
    def write(self, value: tuple[str, bytes, int]) -> Receipt: ...
    def stage(self, value: tuple[str, bytes, int, bool]) -> Receipt: ...
    def stage_prepared(self, value: tuple[object, bool]) -> Receipt: ...
    def set_reset_target(self, value: tuple[str, str, int]) -> Receipt: ...
    def classify(self, value: Checkpoint) -> tuple[Receipt, tuple[PendingValue, ...]]: ...
    def reconcile_current(self, value: tuple[Checkpoint, bool]) -> ReconcileReceipt: ...
    def promote(self, value: tuple[ExpectedRecord, Checkpoint, int]) -> tuple[Receipt, str]: ...
    def retire_expected(self, value: ExpectedRecord) -> Receipt: ...
    def complete_calendar(self, value: tuple[str, str]) -> DailyReceipt: ...


class OutboxModule(MembershipModule, Protocol):
    ARCHIVE_OUTBOX_ENABLED: int
    def ArchiveOutbox(self, root: str, write: bool) -> OutboxBinding: ...
    def archive_outbox_inventory(self, root: str) -> tuple[Receipt, tuple[str, ...]]: ...
    def archive_outbox_exists(self, value: tuple[str, str]) -> Receipt: ...
    def archive_outbox_sync(self, root: str) -> Receipt: ...
    def archive_outbox_retire(self, value: tuple[str, str]) -> Receipt: ...


class OutboxDataError(ValueError):
    def __init__(self, code: OutboxCode, extent: OutboxExtent, system: int, cleanup: int):
        self.code, self.extent, self.system, self.cleanup = code, extent, system, cleanup
        label = "master key" if code is OutboxCode.MASTER_KEY else code.name.lower()
        super().__init__(f"native history outbox {label}; extent={extent.name.lower()}; errno={system}; cleanup={cleanup}")


class OutboxIOError(OSError):
    def __init__(self, code: OutboxCode, extent: OutboxExtent, system: int, cleanup: int):
        self.code, self.extent, self.system, self.cleanup = code, extent, system, cleanup
        super().__init__(f"native history outbox {code.name.lower()}; extent={extent.name.lower()}; errno={system}; cleanup={cleanup}")


class NativeArchiveOutbox:
    def __init__(self, root: Path, module: object) -> None:
        native = cast(OutboxModule, module)
        failure = "native archive outbox contract unavailable"
        require_native_version(lambda: native.ARCHIVE_OUTBOX_ENABLED, 11, failure)
        require_native_version(lambda: native.ARCHIVE_MEMBERSHIP_ENABLED, 1, failure)
        self._factory = bind_native_factory(lambda: ((), native.ArchiveOutbox), (), failure)
        self._inventory = bind_native_factory(lambda: ((), native.archive_outbox_inventory), (), failure)
        self._exists = bind_native_factory(lambda: ((), native.archive_outbox_exists), (), failure)
        self._sync = bind_native_factory(lambda: ((), native.archive_outbox_sync), (), failure)
        self._retire = bind_native_factory(lambda: ((), native.archive_outbox_retire), (), failure)
        self._verify = bind_native_factory(lambda: ((), native.verify_archive_membership), (), failure)
        self.root = root.resolve()
        self._binding: OutboxBinding | None = None

    @staticmethod
    def _check(value: Receipt, *, committed: bool = False, missing: bool = False) -> bool:
        raw_code, raw_extent, system, cleanup = value
        code, extent = OutboxCode(raw_code), OutboxExtent(raw_extent)
        if code is OutboxCode.MISSING and missing and extent is OutboxExtent.NOT_APPLIED:
            return False
        if code is OutboxCode.MISSING:
            raise FileNotFoundError("native history outbox batch missing")
        if code in (OutboxCode.INVALID, OutboxCode.AUTHENTICATION, OutboxCode.LIMIT, OutboxCode.CONFLICT, OutboxCode.INVALID_TIMEZONE, OutboxCode.CALENDAR_RANGE, OutboxCode.MASTER_KEY):
            raise OutboxDataError(code, extent, system, cleanup)
        if code is not OutboxCode.OK:
            raise OutboxIOError(code, extent, system, cleanup)
        if (extent is not (OutboxExtent.COMMITTED if committed else OutboxExtent.NOT_APPLIED)
                or system or cleanup):
            raise OutboxDataError(OutboxCode.INVALID, extent, system, cleanup)
        return True

    def inventory(self) -> tuple[str, ...]:
        receipt, names = self._inventory(str(self.root))
        self._check(receipt)
        return names

    def exists(self, name: str) -> bool:
        return self._check(self._exists((str(self.root), name)), missing=True)

    def _bind(self, *, write: bool) -> OutboxBinding:
        if self._binding is None:
            # The native owner binds its key directly. No key bytes cross
            # Portal, and inspection never provisions an empty ledger.
            owner = self._factory(str(self.root), write)
            self._check(owner.status())
            self._binding = owner
        return self._binding

    @staticmethod
    def _decode(data: bytes) -> dict[str, Any]:
        # No new schema/normalization of arbitrary historical JSON values.
        try:
            value = json.loads(data.decode("utf-8"))
        except (UnicodeError, ValueError) as exc:
            raise ValueError("encrypted history outbox JSON is invalid") from exc
        if not isinstance(value, dict):
            raise ValueError("encrypted history outbox must contain an object")
        return value

    def read(self, name: str) -> dict[str, Any]:
        if self._binding is None and not self.exists(name):
            raise FileNotFoundError("native history outbox batch missing")
        receipt, records = self._bind(write=False).read(name)
        self._check(receipt)
        if len(records) != 1 or records[0][0] != name:
            raise ValueError("native outbox returned the wrong authenticated record")
        return self._decode(records[0][1])

    def read_inventory(self) -> list[tuple[str, dict[str, Any], bytes]]:
        if self._binding is None and not self.inventory():
            return []
        receipt, records = self._bind(write=False).read_all()
        self._check(receipt)
        names = tuple(name for name, _ in records)
        if names != tuple(sorted(set(names))):
            raise ValueError("native outbox returned an invalid inventory receipt")
        return [(name, self._decode(data), data) for name, data in records]

    def read_all(self) -> list[tuple[str, dict[str, Any]]]:
        return [(name, batch) for name, batch, _ in self.read_inventory()]

    def write(self, batch: dict[str, Any]) -> bytes:
        payload = json.dumps(batch, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode("utf-8")
        self._check(self._bind(write=True).write((batch["operation_id"], payload, int(time.time()))), committed=True)

        return payload

    @staticmethod
    def stage_command(batch: dict[str, Any], *, ranges: bool) -> tuple[str, bytes, int, bool]:
        payload = json.dumps(batch, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode("utf-8")
        return batch["operation_id"], payload, int(time.time()), ranges

    def stage(self, batch: dict[str, Any], *, ranges: bool) -> None:
        self._check(self._bind(write=True).stage(self.stage_command(batch, ranges=ranges)), committed=True)

    def stage_prepared(self, prepared: object, *, ranges: bool) -> None:
        self._check(self._bind(write=True).stage_prepared((prepared, ranges)), committed=True)

    def set_reset_target(self, operation: str, target: str) -> None:
        if self._binding is None and not self.inventory():
            raise FileNotFoundError("native history outbox batch missing")
        self._check(self._bind(write=False).set_reset_target((operation, target, int(time.time()))), committed=True)

    @staticmethod
    def checkpoint(incarnation: str, live: set[RecordKey], compact_ids: frozenset[Any]) -> Checkpoint:
        return incarnation, tuple(live), tuple(item for item in compact_ids if isinstance(item, str))

    @staticmethod
    def _valid_digest(digest: str) -> bool:
        return len(digest) == 64 and all(char in "0123456789abcdef" for char in digest)

    def classify(self, checkpoint: Checkpoint) -> tuple[PendingArchive, ...]:
        if self._binding is None and not self.inventory():
            return ()
        return self._pending(self._bind(write=False).classify(checkpoint))

    def _pending(self, plan: PlanReceipt) -> tuple[PendingArchive, ...]:
        receipt, rows = plan
        self._check(receipt)
        entries = []
        seen: set[str] = set()
        for name, operation, zone, digest, raw_state, raw_mode, planned, raw_disposition, payload in rows:
            state, mode = OutboxState(raw_state), OutboxMode(raw_mode)
            disposition = ArchiveDisposition(raw_disposition)
            needs_payload = disposition is ArchiveDisposition.VERIFY_PUBLISHED or (
                disposition is ArchiveDisposition.PUBLISH and mode is not OutboxMode.CALENDAR)
            if name in seen or not self._valid_digest(digest) or needs_payload != (payload is not None):
                raise ValueError("invalid native outbox reconciliation receipt")
            seen.add(name)
            entries.append(PendingArchive(name, operation, zone, digest, state, mode, planned, disposition,
                                          self._decode(payload) if payload is not None else None))
        return tuple(entries)

    def reconcile_current(self, checkpoint: Checkpoint, *, ranges: bool) -> Reconciliation:
        if self._binding is None and not self.inventory():
            return Reconciliation(ReconcileStage.COMPLETE, (0, 0, 0, 0), (), None,
                                  ((0, 0, 0, 0, (None, "", False)), False))
        return self.decode_reconciliation(self._bind(write=False).reconcile_current((checkpoint, ranges)))

    def decode_reconciliation(self, value: ReconcileReceipt) -> Reconciliation:
        raw_stage, receipt, joined, pending, membership = value
        stage = ReconcileStage(raw_stage)
        entries = self._pending(pending)
        if (stage is ReconcileStage.LEGACY) != (len(entries) == 1) or len(entries) > 1:
            raise ValueError("invalid native archive legacy boundary receipt")
        legacy = entries[0] if entries else None
        if legacy is not None and legacy.mode is OutboxMode.CALENDAR:
            raise ValueError("native calendar task cannot cross the legacy boundary")
        return Reconciliation(stage, receipt, joined, legacy, membership)

    def contains_published(self, writer: ConversationTextJournal, rows: Iterable[Mapping[str, Any]]) -> bool:
        return contains_published_rows(self._verify, self.root, writer, rows)

    def promote(self, name: str, digest: str, checkpoint: Checkpoint) -> str:
        receipt, revised = self._bind(write=False).promote(((name, digest), checkpoint, int(time.time())))
        self._check(receipt, committed=True)
        if not self._valid_digest(revised):
            raise ValueError("invalid native outbox promotion receipt")
        return revised

    def retire_expected(self, name: str, digest: str) -> None:
        self._check(self._bind(write=False).retire_expected((name, digest)), committed=True)

    def complete_calendar(self, operation: str, expected: str) -> DailyReceipt:
        return self._bind(write=False).complete_calendar((operation, expected))

    def synchronize(self) -> None:
        self._check(self._sync(str(self.root)), committed=True)

    def retire(self, name: str) -> None:
        self._check(self._retire((str(self.root), name)), committed=True)
