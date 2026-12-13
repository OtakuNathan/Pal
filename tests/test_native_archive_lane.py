"""Typed archive jobs on the existing FF journal lane; only detached local data."""
from __future__ import annotations

import asyncio
from types import SimpleNamespace

import pytest

from pal.memory.persistence.contracts import NativeArchiveRows
from pal.memory.persistence.journal_wire import JournalCode, MappedJournalError
from pal.memory.persistence.native_archive_outbox import ReconcileStage
from pal.memory.persistence.native_journal import NativeMappedJournalStore
from pal.memory.persistence.owner import ResidentHistory
from tests.test_native_archive_outbox import store as archive_store
from tests.test_native_archive_plan import batch
from tests.test_native_live_bridge import native_module


def snapshot():
    return {"modules": {"memory": {"payload": {"history_root": {"incarnation": "current"}}}}}


def ready_layout(root):
    path = root / "data/core/history-layout.json"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text('{"schema_version":1,"phase":"done"}')


def forbid(*args, **kwargs):
    pytest.fail("ordinary native archive entered a Python worker or synchronous archive operation")


def test_archive_lane_serializes_exact_join_with_journal_and_cancellation(tmp_path, native_module, monkeypatch):
    async def scenario():
        journal = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
        owner = archive_store(tmp_path, native_module)
        ready_layout(tmp_path)
        owner.stage(batch("task", "current", ["archived"]))
        try:
            loop = asyncio.get_running_loop()
            add_reader = loop.add_reader
            deferred = []
            with monkeypatch.context() as patch:
                patch.setattr(asyncio, "to_thread", forbid)
                patch.setattr(owner._outbox, "reconcile_current", forbid)
                patch.setattr(owner, "_reconcile_legacy_entry", forbid)
                patch.setattr(loop, "add_reader", lambda fd, cb: deferred.append((fd, cb)))
                task = asyncio.create_task(owner.reconcile_async(snapshot(), send=journal.reconcile_archive_async,
                    live_rows=[], compact_ids=frozenset({"task"})))
                await asyncio.sleep(0)
                assert len(deferred) == 1 and not task.done()
                binding = journal._async_binding
                assert binding is not None
                assert binding.submit_read()[0] == JournalCode.BUSY
                with pytest.raises(MappedJournalError) as busy:
                    journal.close()
                assert busy.value.code is JournalCode.BUSY
                with pytest.raises(MappedJournalError) as concurrent:
                    await journal.read_async()
                assert concurrent.value.code is JournalCode.BUSY
                task.cancel()
                await asyncio.sleep(0)
                task.cancel()
                await asyncio.sleep(0)
                assert not task.done()
                add_reader(*deferred[0])
                with pytest.raises(asyncio.CancelledError):
                    await task
            assert owner.pending_count() == 0
            assert owner.writer.path is not None and owner.writer.path.exists()
            assert owner.writer.contains_rows(batch("task", "current", ["archived"])["records"])
            assert await journal.read_async() is None
        finally:
            journal.close()
    asyncio.run(scenario())


def test_resident_history_joins_current_archive_without_python_worker(tmp_path, native_module, monkeypatch):
    async def scenario():
        journal = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
        owner = archive_store(tmp_path, native_module)
        ready_layout(tmp_path)
        context = SimpleNamespace(execution_runtime=SimpleNamespace(result_snapshots=SimpleNamespace(new_owner=object)))
        resident = ResidentHistory(tmp_path, context, [], coordinator=SimpleNamespace(), spec_hash=lambda: "spec",
            journal_store=journal, native_history_store=journal, native_async_store=journal,
            archive_planner=owner._planner, archive_range_writer=owner._range_writer, archive_outbox=owner._outbox)
        resident.archives.stage(batch("task", "current", ["archived"]))
        # The acknowledged native capture supplies only same-capture facts,
        # as in the ordinary current checkpoint path.
        source = {"modules": {"memory": {"payload": {}}}}
        facts = NativeArchiveRows(0, "", None, frozenset({"task"}), (), True)
        try:
            with monkeypatch.context() as patch:
                patch.setattr(asyncio, "to_thread", forbid)
                patch.setattr(resident.archives, "reconcile", forbid)
                patch.setattr(resident.archives._outbox, "reconcile_current", forbid)
                patch.setattr("pal.memory.persistence.archive.record_keys", forbid)
                assert await resident._publish_pending(source, archive=facts, native_incarnation="current")
            assert resident.archives.pending_count() == 0
            assert resident.status == "saved" and resident.text_store.path.exists()
        finally:
            journal.close()
    asyncio.run(scenario())


def test_archive_lane_empty_inventory_and_read_only_refusal(tmp_path, native_module):
    async def scenario():
        journal = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
        try:
            joined = await journal.reconcile_archive_async(("current", (), ()), True)
            assert joined.transport_code == JournalCode.OK
            assert joined.receipt[0] == ReconcileStage.COMPLETE
            assert not (tmp_path / "data/core/history-outbox").exists()
        finally:
            journal.close()
        read_only = NativeMappedJournalStore(tmp_path, native_module, read_only=True, async_mode=True)
        try:
            with pytest.raises(MappedJournalError) as refused:
                await read_only.reconcile_archive_async(("current", (), ()), True)
            assert refused.value.code is JournalCode.UNAVAILABLE
            assert read_only._async_binding.submit_archive((("current", (), ()), True))[0] == JournalCode.UNAVAILABLE
        finally:
            read_only.close()
    asyncio.run(scenario())


def test_archive_lane_yields_only_the_explicit_older_record(tmp_path, native_module, monkeypatch):
    async def scenario():
        journal = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
        owner = archive_store(tmp_path, native_module)
        # Absence of the layout marker makes this a genuine earlier schema.
        owner.stage(batch("legacy", "current", ["first"]))
        calls = []
        to_thread = asyncio.to_thread

        async def count_worker(fn, *args, **kwargs):
            calls.append(1)
            return await to_thread(fn, *args, **kwargs)

        try:
            with monkeypatch.context() as patch:
                patch.setattr(asyncio, "to_thread", count_worker)
                await owner.reconcile_async(snapshot(), send=journal.reconcile_archive_async,
                    live_rows=[], compact_ids=frozenset({"legacy"}))
                assert calls == [1]
                owner.stage(batch("modern", "current", ["second"]))
                await owner.reconcile_async(snapshot(), send=journal.reconcile_archive_async,
                    live_rows=[], compact_ids=frozenset({"modern"}))
                assert calls == [1]
            assert owner.pending_count() == 0
            assert owner.writer.contains_rows(batch("fixture", "current", ["first", "second"])["records"])
        finally:
            journal.close()
    asyncio.run(scenario())


def test_archive_transport_refusal_does_not_discard_joined_calendar_receipts(tmp_path, native_module):
    from dataclasses import replace
    async def scenario():
        journal = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
        owner = archive_store(tmp_path, native_module)
        ready_layout(tmp_path)
        owner.stage(batch("task", "current", ["archived"]))

        async def broken_wake(checkpoint, ranges):
            joined = await journal.reconcile_archive_async(checkpoint, ranges)
            return replace(joined, transport_code=JournalCode.IO, system=5)

        try:
            with pytest.raises(MappedJournalError) as failed:
                await owner.reconcile_async(snapshot(), send=broken_wake, live_rows=[], compact_ids=frozenset({"task"}))
            assert failed.value.code is JournalCode.IO
            assert owner.pending_count() == 0
            assert owner.writer.path is not None and owner.writer.path.exists()
            assert owner.writer.last_bytes > 0
        finally:
            journal.close()
    asyncio.run(scenario())


def test_native_archive_lane_required_at_composition(tmp_path, native_module):
    journal = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
    owner = archive_store(tmp_path, native_module)
    try:
        journal.archive_lane_enabled = False
        context = SimpleNamespace(execution_runtime=SimpleNamespace(result_snapshots=SimpleNamespace(new_owner=object)))
        with pytest.raises(RuntimeError, match="archive storage lane contract"):
            ResidentHistory(tmp_path, context, [], coordinator=SimpleNamespace(), spec_hash=lambda: "spec",
                journal_store=journal, native_history_store=journal, native_async_store=journal,
                archive_planner=owner._planner, archive_range_writer=owner._range_writer, archive_outbox=owner._outbox)
    finally:
        journal.close()


def test_archive_stage_cancel_retains_exact_durable_preparation(tmp_path, native_module, monkeypatch):
    async def scenario():
        journal = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
        owner = archive_store(tmp_path, native_module)
        ready_layout(tmp_path)
        authored = batch("staged", "current", ["archived"])
        try:
            loop = asyncio.get_running_loop()
            add_reader = loop.add_reader
            deferred = []
            with monkeypatch.context() as patch:
                patch.setattr(asyncio, "to_thread", forbid)
                patch.setattr(owner._outbox, "stage", forbid)
                patch.setattr(loop, "add_reader", lambda fd, cb: deferred.append((fd, cb)))
                stage = asyncio.create_task(owner.stage_async(journal, authored))
                await asyncio.sleep(0)
                assert len(deferred) == 1 and not stage.done()
                stage.cancel()
                await asyncio.sleep(0)
                stage.cancel()
                await asyncio.sleep(0)
                assert not stage.done()
                add_reader(*deferred[0])
                with pytest.raises(asyncio.CancelledError):
                    await stage
            assert await owner.pending_count_async(journal) == 1
            name, = owner._outbox.inventory()
            stored = owner._outbox.read(name)
            assert stored["state"] == "prepared" and stored["records"] == authored["records"]
            assert not list(owner.writer.directory.glob("*.jsonl"))
            ciphertext = (owner.directory / name).read_bytes()
            await owner.stage_async(journal, authored)
            assert (owner.directory / name).read_bytes() == ciphertext
        finally:
            journal.close()
    asyncio.run(scenario())


def test_read_only_archive_inventory_is_explicit_and_never_mutates(tmp_path, native_module):
    async def scenario():
        writer = NativeMappedJournalStore(tmp_path, native_module, async_mode=True)
        owner = archive_store(tmp_path, native_module)
        ready_layout(tmp_path)
        try:
            await owner.stage_async(writer, batch("one", "current", ["archived"]))
        finally:
            writer.close()
        reader = NativeMappedJournalStore(tmp_path, native_module, read_only=True, async_mode=True)
        try:
            assert await owner.pending_count_async(reader) == 1
            with pytest.raises(MappedJournalError) as denied:
                await owner.stage_async(reader, batch("two", "current", ["other"]))
            assert denied.value.code is JournalCode.UNAVAILABLE
            with pytest.raises(MappedJournalError):
                await owner.set_reset_target_async(reader, "one", "replacement")
            assert await owner.pending_count_async(reader) == 1
        finally:
            reader.close()
    asyncio.run(scenario())
