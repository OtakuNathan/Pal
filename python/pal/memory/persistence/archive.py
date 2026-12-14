"""Encrypted archive handoffs, reconciled only at compact/reset boundaries."""
from __future__ import annotations

import asyncio
import hashlib
import json
import os
from pathlib import Path
import threading
import time
from typing import Any, Sequence, Awaitable, Callable

from pal.foundation.encryption import EncryptedJsonEnvelopeCodec
from pal.memory.persistence.checkpoint import atomic_json
from pal.memory.persistence.journal_wire import JournalCode, MappedJournalError
from pal.memory.persistence.contracts import NativeCheckpointShell, ArchiveLaneJoin, ArchiveWriteJoin, AsyncResidentJournalPort
from pal.memory.persistence.conversation import ConversationTextJournal, records_from_memory_payload
from pal.memory.persistence.migration import migrate_history
from pal.memory.persistence.native_archive_plan import ArchiveDecision, ArchiveDisposition, NativeArchivePlanner, RecordKey
from pal.memory.persistence.native_archive_range import NativeArchiveBatchWriter, accept_membership
from pal.memory.persistence.native_archive_outbox import NativeArchiveOutbox, OutboxMode, OutboxState, TaskStage, ReconcileStage, DailyReceipt, PendingArchive, Checkpoint, Reconciliation


def _sync_directory(path: Path) -> None:
    # Unlike the portable convenience helper, a publication receipt may
    # not ignore a failed directory open or synchronization.
    descriptor = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def memory_payload(snapshot: dict | NativeCheckpointShell) -> dict:
    return snapshot.require_payload("memory") if isinstance(snapshot, NativeCheckpointShell) else snapshot["modules"]["memory"]["payload"]


def record_keys(payload: dict) -> set[tuple[str, str]]:
    incarnation = payload["history_root"]["incarnation"]
    return {(incarnation, row["message_id"]) for row in records_from_memory_payload(payload)}


def _portable_archive_plan(incarnation: str, live: set[RecordKey], compact_ids: frozenset[Any],
                           batches: Sequence[dict[str, Any]]) -> tuple[ArchiveDecision, ...]:
    def is_committed(batch: dict) -> bool:
        return (batch["state"] == "committed" or
                (batch["kind"] == "compact" and batch["source_incarnation"] == incarnation
                 and batch["operation_id"] in compact_ids) or
                (batch["kind"] == "reset" and batch.get("target_incarnation") == incarnation))

    covered = {(row["conversation_id"], row["message_id"])
               for batch in batches if is_committed(batch) for row in batch["records"]}
    decisions = []
    for index, batch in sorted(enumerate(batches), key=lambda pair: not is_committed(pair[1])):
        keys = {(row["conversation_id"], row["message_id"]) for row in batch["records"]}
        if is_committed(batch):
            disposition = ArchiveDisposition.OVERLAP if keys & live else ArchiveDisposition.PUBLISH
        elif (batch["source_incarnation"] == incarnation and keys <= live) or keys <= covered:
            disposition = ArchiveDisposition.RETIRE_COVERED
        else:
            disposition = ArchiveDisposition.VERIFY_PUBLISHED
        decisions.append((index, disposition))
    return tuple(decisions)


class HistoryArchiveStore:
    def __init__(self, root: Path, writer: ConversationTextJournal, *, planner: NativeArchivePlanner | None = None,
                 range_writer: NativeArchiveBatchWriter | None = None,
                 outbox: NativeArchiveOutbox | None = None):
        self.root = root
        self.writer = writer
        self.directory = root / "data" / "core" / "history-outbox"
        self.codec = EncryptedJsonEnvelopeCodec(root, "pal_resident_history_outbox_v1") if outbox is None else None
        self._outbox = outbox
        self._lock = threading.RLock()
        self._planner = planner
        self._range_writer = range_writer
        if outbox is not None and planner is None:
            raise ValueError("native archive outbox requires its native admission planner")

    def _path(self, operation_id: str) -> Path:
        return self.directory / (hashlib.sha256(operation_id.encode("utf-8")).hexdigest() + ".json")

    def _decrypt(self, path: Path) -> dict:
        if path.parent != self.directory:
            raise ValueError("invalid history outbox batch")
        if self._outbox is not None:
            return self._outbox.read(path.name)
        assert self.codec is not None
        envelope = json.loads(path.read_text(encoding="utf-8"))
        if set(envelope) != {"schema_version", "ciphertext"} or envelope["schema_version"] != 1:
            raise ValueError("unsupported history outbox envelope")
        return self.codec.decrypt(envelope["ciphertext"])

    def _read(self, path: Path) -> dict:
        batch = self._decrypt(path)
        if self._planner is not None:
            self._planner.admit(path.name, batch)
            return batch
        if (batch.get("kind") not in {"compact", "reset"}
                or batch.get("state") not in {"prepared", "committed"}
                or not isinstance(batch.get("operation_id"), str)
                or path != self._path(batch["operation_id"])
                or not isinstance(batch.get("source_incarnation"), str)
                or not isinstance(batch.get("records"), list)
                or not isinstance(batch.get("timezone"), str)):
            raise ValueError("invalid history outbox batch")
        for row in batch["records"]:
            if (row.get("type") != "message" or not isinstance(row.get("message_id"), str)
                    or row.get("conversation_id") != batch["source_incarnation"]):
                raise ValueError("invalid history outbox record")
        return batch

    def _write(self, batch: dict) -> bytes | None:
        if self._outbox is not None:
            return self._outbox.write(batch)
        assert self.codec is not None
        atomic_json(self._path(batch["operation_id"]),
                    {"schema_version": 1, "ciphertext": self.codec.encrypt(batch)})
        if batch.get("range_version") == 1:
            self._sync_outbox()
        return None

    def _sync_outbox(self) -> None:
        if self._outbox is not None:
            self._outbox.synchronize()
        else:
            _sync_directory(self.directory)
            _sync_directory(self.directory.parent)

    def stage(self, batch: dict) -> None:
        with self._lock:
            if self._outbox is not None:
                self._outbox.stage(batch, ranges=self._range_writer is not None)
                return
            path = self._path(batch["operation_id"])
            if any(key in batch for key in ("range_version", "range_plan", "range_task_version")):
                raise ValueError("archive stage cannot supply publication authority")
            prepared = {**batch, "state": "prepared"}
            if path.exists():
                previous = self._read(path)
                authored = {key: value for key, value in previous.items() if key not in {"range_version", "range_plan", "range_task_version"}}
                if {**authored, "state": "prepared"} != prepared:
                    raise ValueError("history archive operation already has a different batch")
                if previous.get("range_version") == 1:
                    self._sync_outbox()
                return
            # Explicit pre-native/legacy range writer.
            if self._range_writer is not None and self._range_writer.layout_ready():
                prepared["range_version"] = 1
            self._write(prepared)

    @property
    def native_preparation(self) -> bool:
        return self._outbox is not None

    def stage_prepared(self, prepared: object) -> None:
        with self._lock:
            if self._outbox is None:
                raise RuntimeError("native archive preparation has no native outbox owner")
            self._outbox.stage_prepared(prepared, ranges=self._range_writer is not None)

    @staticmethod
    def _join_transport(code: int, system: int, cancelled: bool) -> None:
        if code != JournalCode.OK:
            raise MappedJournalError(JournalCode(code), system=system)
        if cancelled:
            raise asyncio.CancelledError

    def _accept_archive_write(self, result: ArchiveWriteJoin) -> None:
        if self._outbox is None:
            raise RuntimeError("archive lane requires its native outbox contract")
        self._outbox._check(result.receipt, committed=True)
        self._join_transport(result.transport_code, result.system, result.cancelled)

    async def stage_async(self, lane: AsyncResidentJournalPort, batch: dict) -> None:
        if self._outbox is None:
            raise RuntimeError("archive lane requires its native outbox contract")
        command = self._outbox.stage_command(batch, ranges=self._range_writer is not None)
        self._accept_archive_write(await lane.stage_archive_async(command))

    async def stage_prepared_async(self, lane: AsyncResidentJournalPort, prepared: object) -> None:
        if self._outbox is None:
            raise RuntimeError("native archive preparation has no native outbox owner")
        self._accept_archive_write(await lane.stage_archive_prepared_async((prepared, self._range_writer is not None)))

    async def set_reset_target_async(self, lane: AsyncResidentJournalPort, operation: str, target: str) -> None:
        if self._outbox is None:
            raise RuntimeError("archive lane requires its native outbox contract")
        self._accept_archive_write(await lane.target_archive_async((operation, target, int(time.time()))))

    async def pending_count_async(self, lane: AsyncResidentJournalPort) -> int:
        if self._outbox is None:
            raise RuntimeError("archive lane requires its native outbox contract")
        joined = await lane.inventory_archive_async()
        receipt, names = joined.receipt
        self._outbox._check(receipt)
        self._join_transport(joined.transport_code, joined.system, joined.cancelled)
        return len(names)

    def set_reset_target(self, operation_id: str, incarnation: str) -> None:
        with self._lock:
            if self._outbox is not None:
                self._outbox.set_reset_target(operation_id, incarnation)
                return
            batch = self._read(self._path(operation_id))
            if batch["kind"] != "reset" or not incarnation or incarnation == batch["source_incarnation"]:
                raise ValueError("invalid reset archive target")
            batch["target_incarnation"] = incarnation
            self._write(batch)

    def pending_count(self) -> int:
        if self._outbox is not None:
            return len(self._outbox.inventory())
        return sum(1 for _ in self.directory.glob("*.json"))

    def _retire(self, path: Path) -> None:
        if self._outbox is not None:
            self._outbox.retire(path.name)
            return
        path.unlink()
        _sync_directory(self.directory)

    @staticmethod
    def _reconciliation_facts(snapshot: dict | NativeCheckpointShell, live_rows: list[dict] | None,
                              live_ids: frozenset[str] | None, compact_ids: frozenset[str] | None,
                              native_incarnation: str | None) -> tuple[str, set[RecordKey], frozenset[Any]]:
        payload = memory_payload(snapshot)
        if native_incarnation is not None:
            if "history_root" in payload or (live_rows is None and live_ids is None):
                raise ValueError("archive reconciliation has conflicting or incomplete native root facts")
            incarnation = native_incarnation
        else:
            incarnation = payload["history_root"]["incarnation"]
        if live_rows is not None and live_ids is not None:
            raise ValueError("archive reconciliation has conflicting live captures")
        if live_rows is None and live_ids is None:
            if compact_ids is not None:
                raise ValueError("archive summary index has no matching row capture")
            live = record_keys(payload)
            compact_ids = frozenset(
                message.get("metadata", {}).get("conversation_history", {}).get("compact_op_id")
                for turn in payload["l1_turns"] for message in turn["messages"]
                if message.get("semantic_kind") == "runtime_context_summary"
            )
        else:
            if compact_ids is None:
                raise ValueError("archive row capture has no matching summary index")
            live = ({(incarnation, identity) for identity in live_ids} if live_ids is not None else
                    {(incarnation, row["message_id"]) for row in live_rows or ()})
        assert compact_ids is not None
        return incarnation, live, compact_ids

    def reconcile(self, snapshot: dict | NativeCheckpointShell, *, live_rows: list[dict] | None = None,
                  live_ids: frozenset[str] | None = None,
                  compact_ids: frozenset[str] | None = None,
                  native_incarnation: str | None = None) -> None:
        """Use a successfully saved working state, never a speculative snapshot.

        A prepared batch may be abandoned only when its source is still in
        that working state. Unknown ownership fails closed instead of losing
        the only remaining copy. No caller runs this during ordinary saves.
        """
        with self._lock:
            incarnation, live, compact_ids = self._reconciliation_facts(
                snapshot, live_rows, live_ids, compact_ids, native_incarnation)
            if self._outbox is not None:
                self._reconcile_native(incarnation, live, compact_ids)
                return
            if self._planner is not None:
                batches = [(path, self._decrypt(path)) for path in sorted(self.directory.glob("*.json"))]
                decisions = self._planner.plan_authenticated(
                    incarnation, live, compact_ids, tuple((path.name, batch) for path, batch in batches))
            else:
                batches = [(path, self._read(path)) for path in sorted(self.directory.glob("*.json"))]
                decisions = _portable_archive_plan(incarnation, live, compact_ids, [batch for _, batch in batches])
            planned = []
            for index, (_, batch) in enumerate(batches):
                if "range_version" in batch:
                    if type(batch["range_version"]) is not int or batch["range_version"] != 1 or self._range_writer is None:
                        raise ValueError("unsupported archive range publication contract")
                if "range_task_version" in batch:
                    if (type(batch["range_task_version"]) is not int or batch["range_task_version"] != 1
                            or batch.get("range_version") != 1 or self._outbox is None):
                        raise ValueError("unsupported native archive task contract")
                if "range_plan" in batch:
                    if batch.get("range_version") != 1 or batch["state"] != "committed":
                        raise ValueError("invalid pending archive range authority")
                    planned.append(index)
            if len(planned) > 1:
                raise ValueError("multiple unfinished archive range plans")
            if planned:
                # A failed batch is still the one ordered writer task. Join
                # its original range before preparing a different batch.
                decisions = tuple(sorted(decisions, key=lambda item: item[0] != planned[0]))
            for index, decision in decisions:
                path, batch = batches[index]
                if decision is ArchiveDisposition.RETIRE_COVERED:
                    self._retire(path)
                    continue
                if decision is ArchiveDisposition.VERIFY_PUBLISHED:
                    writer = self.writer if batch["timezone"] == str(self.writer.timezone) else ConversationTextJournal(
                        self.root, batch["timezone"])
                    # A cancelled compact's staging thread can finish while
                    # reset archives the same source. The reset batch (or its
                    # published rows) is evidence that this late batch is safe
                    # to retire, not an unknown orphan that blocks forever.
                    if writer.contains_rows(batch["records"]):
                        self._retire(path)
                        continue
                    raise ValueError("history archive ownership cannot be established")
                if decision is ArchiveDisposition.OVERLAP:
                    raise ValueError("committed history archive still overlaps working dialogue")
                if batch["state"] != "committed":
                    batch["state"] = "committed"
                    self._write(batch)
                # Preserve the date interpretation used in the compact hint.
                writer = self.writer if batch["timezone"] == str(self.writer.timezone) else ConversationTextJournal(
                    self.root, batch["timezone"])
                if batch.get("range_version") == 1:
                    assert self._range_writer is not None
                    if "range_plan" not in batch:
                        batch["range_plan"] = self._range_writer.prepare(writer, batch)
                        # The encrypted outbox is the durable task ledger.
                        # No write can precede its exact immutable plan.
                        self._write(batch)
                    else:
                        # If the previous rename succeeded but its receipt
                        # failed, synchronize the still-visible immutable plan
                        # before any range I/O.
                        self._sync_outbox()
                    self._range_writer.publish(writer, batch, batch["range_plan"])
                else:
                    # Explicit pre-range batch / one-time layout migration.
                    migrate_history(self.root, writer, live, batch["records"])
                    writer.sync_rows(batch["records"])
                self.writer.clear_cache()
                self.writer.path = writer.path
                self.writer.last_bytes = writer.last_bytes
                self._retire(path)

    def _accept_calendar(self, daily: DailyReceipt) -> None:
        assert self._outbox is not None and self._range_writer is not None
        (raw_stage, receipt, ranges), proofs = daily
        stage = TaskStage(raw_stage)
        if stage in (TaskStage.BOUNDARY, TaskStage.VALIDATION, TaskStage.PUBLISH, TaskStage.RETIRE, TaskStage.COMPLETE):
            self._range_writer.accept_calendar_receipt(self.writer, proofs, ranges)
        if stage in (TaskStage.BOUNDARY, TaskStage.VALIDATION, TaskStage.PUBLISH):
            raise ValueError("native archive task failure returned a successful range receipt")
        self._outbox._check(receipt, committed=True)
        if stage is not TaskStage.COMPLETE:
            raise ValueError("native archive task failure returned a successful outbox receipt")

    def _accept_reconciliation(self, result: Reconciliation) -> PendingArchive | None:
        assert self._outbox is not None
        for daily in result.joined:
            self._accept_calendar(daily)
        stage = result.stage
        if stage is ReconcileStage.COMPLETE:
            self._outbox._check(result.receipt)
            return None
        if stage is ReconcileStage.LEGACY:
            self._outbox._check(result.receipt)
            assert result.legacy is not None
            return result.legacy
        if stage is ReconcileStage.OVERLAP:
            raise ValueError("committed history archive still overlaps working dialogue")
        if stage is ReconcileStage.RANGE_CONTRACT:
            raise ValueError("unsupported archive range publication contract")
        if stage is ReconcileStage.MEMBERSHIP:
            if not accept_membership(result.membership):
                raise ValueError("history archive ownership cannot be established")
            raise ValueError("native archive membership refusal returned success")
        if stage is ReconcileStage.CALENDAR:
            raise ValueError("native archive reconciliation returned a successful failed calendar receipt")
        self._outbox._check(result.receipt, committed=stage in (ReconcileStage.PROMOTION, ReconcileStage.RETIRE))
        raise ValueError("native archive reconciliation refusal returned success")

    def _reconcile_native(self, incarnation: str, live: set[RecordKey], compact_ids: frozenset[Any]) -> None:
        assert self._outbox is not None
        checkpoint = self._outbox.checkpoint(incarnation, live, compact_ids)
        while True:
            entry = self._accept_reconciliation(self._outbox.reconcile_current(checkpoint, ranges=self._range_writer is not None))
            if entry is None:
                return
            self._reconcile_legacy_entry(entry, checkpoint, live)

    async def reconcile_async(self, snapshot: dict | NativeCheckpointShell, *,
                              send: Callable[[Checkpoint, bool], Awaitable[ArchiveLaneJoin]],
                              live_rows: list[dict] | None = None, live_ids: frozenset[str] | None = None,
                              compact_ids: frozenset[str] | None = None, native_incarnation: str | None = None) -> None:
        if self._outbox is None:
            raise RuntimeError("archive lane requires the native outbox contract")
        incarnation, live, compact_ids = self._reconciliation_facts(
            snapshot, live_rows, live_ids, compact_ids, native_incarnation)
        checkpoint = self._outbox.checkpoint(incarnation, live, compact_ids)
        while True:
            joined = await send(checkpoint, self._range_writer is not None)
            entry = self._accept_reconciliation(self._outbox.decode_reconciliation(joined.receipt))
            self._join_transport(joined.transport_code, joined.system, joined.cancelled)
            if entry is None:
                return
            # Only an explicitly older durable record crosses this cold
            # adapter. The ordinary calendar operation does not use Python
            # worker threads. The existing outer checkpoint shield joins it.
            def legacy() -> None:
                with self._lock:
                    self._reconcile_legacy_entry(entry, checkpoint, live)
            task = asyncio.create_task(asyncio.to_thread(legacy))
            cancelled = False
            while True:
                try:
                    await asyncio.shield(task)
                    break
                except asyncio.CancelledError:
                    if task.cancelled():
                        raise
                    cancelled = True
            if cancelled:
                raise asyncio.CancelledError

    def _reconcile_legacy_entry(self, entry: PendingArchive, checkpoint: Checkpoint, live: set[RecordKey]) -> None:
        """Retained explicit on-disk migration for pre-calendar archive schemas."""
        assert self._outbox is not None and entry.mode is not OutboxMode.CALENDAR
        digest, batch = entry.digest, entry.cold_payload
        assert batch is not None
        writer = self.writer
        if entry.timezone != str(writer.timezone):
            writer = ConversationTextJournal(self.root, entry.timezone)
        if entry.disposition is ArchiveDisposition.VERIFY_PUBLISHED:
            if not self._outbox.contains_published(writer, batch["records"]):
                raise ValueError("history archive ownership cannot be established")
            self._outbox.retire_expected(entry.name, digest)
            return
        if entry.disposition is not ArchiveDisposition.PUBLISH:
            raise ValueError("invalid native legacy publication disposition")
        if entry.state is OutboxState.PREPARED:
            digest = self._outbox.promote(entry.name, digest, checkpoint)
            batch["state"] = "committed"
        elif entry.mode is OutboxMode.LEGACY:
            self._sync_outbox()
        if entry.mode is OutboxMode.RANGES:
            assert self._range_writer is not None
            if not entry.planned:
                batch["range_plan"] = self._range_writer.prepare(writer, batch)
                raw = self._write(batch)
                assert raw is not None
                digest = hashlib.sha256(raw).hexdigest()
            else:
                self._sync_outbox()
            self._range_writer.publish(writer, batch, batch["range_plan"])
        else:
            migrate_history(self.root, writer, live, batch["records"])
            writer.sync_rows(batch["records"])
        self._outbox.retire_expected(entry.name, digest)
        self.writer.clear_cache()
        self.writer.path = writer.path
        self.writer.last_bytes = writer.last_bytes
