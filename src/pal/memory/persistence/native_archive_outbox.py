"""Cold JSON value adapter for the native encrypted archive task ledger."""
from __future__ import annotations

from datetime import datetime, timezone
from enum import IntEnum
import json
from pathlib import Path
import time
from typing import Any, Protocol, cast

from pal.foundation.encryption import _load_or_create_runtime_master_key, _read_runtime_master_key


from pal.memory.persistence.native_archive_range import BatchReceipt, DailyPartition, Partition, Proof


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


Receipt = tuple[int, int, int, int]
ReadReceipt = tuple[Receipt, tuple[tuple[str, bytes], ...]]
TaskReceipt = tuple[int, Receipt, BatchReceipt]
DailyReceipt = tuple[TaskReceipt, tuple[Proof, ...]]


class OutboxBinding(Protocol):
    def status(self) -> Receipt: ...
    def read(self, name: str) -> ReadReceipt: ...
    def read_all(self) -> ReadReceipt: ...
    def write(self, value: tuple[str, bytes, int]) -> Receipt: ...
    def complete(self, value: tuple[str, bytes, str, int, tuple[Partition, ...]]) -> TaskReceipt: ...
    def complete_daily(self, value: tuple[str, bytes, str, str, int, tuple[DailyPartition, ...]]) -> DailyReceipt: ...


class OutboxModule(Protocol):
    ARCHIVE_OUTBOX_ENABLED: int
    def ArchiveOutbox(self, root: str, master: bytes) -> OutboxBinding: ...
    def archive_outbox_inventory(self, root: str) -> tuple[Receipt, tuple[str, ...]]: ...
    def archive_outbox_exists(self, value: tuple[str, str]) -> Receipt: ...
    def archive_outbox_sync(self, root: str) -> Receipt: ...
    def archive_outbox_retire(self, value: tuple[str, str]) -> Receipt: ...


class OutboxDataError(ValueError):
    def __init__(self, code: OutboxCode, extent: OutboxExtent, system: int, cleanup: int):
        self.code, self.extent, self.system, self.cleanup = code, extent, system, cleanup
        super().__init__(f"native history outbox {code.name.lower()}; extent={extent.name.lower()}; errno={system}; cleanup={cleanup}")


class OutboxIOError(OSError):
    def __init__(self, code: OutboxCode, extent: OutboxExtent, system: int, cleanup: int):
        self.code, self.extent, self.system, self.cleanup = code, extent, system, cleanup
        super().__init__(f"native history outbox {code.name.lower()}; extent={extent.name.lower()}; errno={system}; cleanup={cleanup}")


class NativeArchiveOutbox:
    def __init__(self, root: Path, module: object) -> None:
        if (getattr(module, "ARCHIVE_OUTBOX_ENABLED", 0) != 3
                or any(not callable(getattr(module, name, None)) for name in (
                    "ArchiveOutbox", "archive_outbox_inventory", "archive_outbox_exists",
                    "archive_outbox_sync", "archive_outbox_retire"))):
            raise RuntimeError("native archive outbox contract unavailable")
        self.root = root
        self._module = cast(OutboxModule, module)
        self._binding: OutboxBinding | None = None

    @staticmethod
    def _check(value: Receipt, *, committed: bool = False, missing: bool = False) -> bool:
        raw_code, raw_extent, system, cleanup = value
        code, extent = OutboxCode(raw_code), OutboxExtent(raw_extent)
        if code is OutboxCode.MISSING and missing and extent is OutboxExtent.NOT_APPLIED:
            return False
        if code is OutboxCode.MISSING:
            raise FileNotFoundError("native history outbox batch missing")
        if code in (OutboxCode.INVALID, OutboxCode.AUTHENTICATION, OutboxCode.LIMIT):
            raise OutboxDataError(code, extent, system, cleanup)
        if code is not OutboxCode.OK:
            raise OutboxIOError(code, extent, system, cleanup)
        if (extent is not (OutboxExtent.COMMITTED if committed else OutboxExtent.NOT_APPLIED)
                or system or cleanup):
            raise OutboxDataError(OutboxCode.INVALID, extent, system, cleanup)
        return True

    def inventory(self) -> tuple[str, ...]:
        receipt, names = self._module.archive_outbox_inventory(str(self.root))
        self._check(receipt)
        return names

    def exists(self, name: str) -> bool:
        return self._check(self._module.archive_outbox_exists((str(self.root), name)), missing=True)

    def _bind(self, *, write: bool) -> OutboxBinding:
        if self._binding is None:
            # Key provisioning remains the existing deployment boundary.
            # Merely inspecting an empty outbox must not create a key.
            key_path = self.root / "data" / "security" / "runtime_state.key"
            if write and not key_path.exists() and not self.inventory():
                master = _load_or_create_runtime_master_key(self.root)
            else:
                master = _read_runtime_master_key(key_path)
            owner = self._module.ArchiveOutbox(str(self.root), master)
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

    def complete(self, operation: str, expected: bytes, recorded_at: str,
                 commands: tuple[Partition, ...]) -> TaskReceipt:
        return self._bind(write=False).complete((operation, expected, recorded_at, int(time.time()), commands))

    def complete_daily(self, operation: str, expected: bytes, zone: str,
                       commands: tuple[DailyPartition, ...]) -> DailyReceipt:
        now = datetime.now(timezone.utc)
        return self._bind(write=False).complete_daily((operation, expected, now.isoformat(), zone, int(now.timestamp()), commands))

    def synchronize(self) -> None:
        self._check(self._module.archive_outbox_sync(str(self.root)), committed=True)

    def retire(self, name: str) -> None:
        self._check(self._module.archive_outbox_retire((str(self.root), name)), committed=True)
