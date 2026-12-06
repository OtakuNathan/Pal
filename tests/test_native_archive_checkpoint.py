"""Capture the full checkpoint and visible archive facts from the same L1 owner."""
from __future__ import annotations

import asyncio
from types import SimpleNamespace

import pytest

from pal.core.runtime_state import RuntimeSnapshotCoordinator, RuntimeSnapshotIdentity
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.memory.native_turn_storage import NativeTurnTable
from pal.memory.persistence.archive import HistoryArchiveStore
from pal.memory.persistence.contracts import NativeArchiveRows
from pal.memory.persistence.conversation import (
    ConversationTextJournal, finalize_native_archive_rows, records_from_memory_payload,
)
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore

from tests.test_native_live_bridge import native_module
from tests.test_native_turn_table import table_factory
from tests.test_resident_history import app, begin


def _memory(table_factory, *, malformed=False):
    source = L1TurnIR(
        "turn",
        (LLMMessageIR(MessageRole.USER, (TextPartIR("中文\nAuthorization: Bearer secret-value"),),
                      message_id="user", semantic_kind="user_request"),
         LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("visible"),), message_id="answer")),
        L1TurnState.SETTLED,
        metadata={"conversation_replies": {"bad": True} if malformed else []},
    )
    store = L1TurnStore((source,), table_factory=table_factory)
    return MemoryService(l1_store=InMemoryL1Store(store))


def test_native_archive_capture_is_bound_to_complete_snapshot_without_ir(
    native_module, table_factory, monkeypatch, tmp_path,
):
    assert native_module.HISTORY_ARCHIVE_CHECKPOINT_ENABLED
    memory = _memory(table_factory)
    memory.history_root.owner_state()
    port = MemoryRuntimeStatePort(memory)
    expected_payload = port.snapshot_state()
    expected_rows = records_from_memory_payload(expected_payload)
    registry = SimpleNamespace(modules={"memory": SimpleNamespace(runtime_state_port=port)})
    coordinator = RuntimeSnapshotCoordinator(registry)
    identity = RuntimeSnapshotIdentity("pal:resident", "pal:resident", "resident_compact", 1, 1, "spec")

    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "get", lambda *args: pytest.fail("archive re-read native history"))
        patch.setattr("pal.memory.runtime_state.message_to_payload",
                      lambda *args: pytest.fail("archive materialized Python IR"))
        snapshot, archive = asyncio.run(coordinator.snapshot_archive(identity))
    assert snapshot["modules"]["memory"]["payload"] == expected_payload
    assert archive is not None
    rows = finalize_native_archive_rows(archive.require_rows())
    assert rows == expected_rows
    assert "secret-value" not in repr(rows)
    writer = HistoryArchiveStore(tmp_path, ConversationTextJournal(tmp_path))
    # The captured rows, not a second read/reconstitution of L1, supply the
    # archive's live keys. No staged batches are needed for this assertion.
    monkeypatch.setattr("pal.memory.persistence.archive.records_from_memory_payload",
                        lambda *args: pytest.fail("reconciliation materialized payload"))
    writer.reconcile(snapshot, live_rows=rows)


def test_archive_projection_refusal_retains_complete_checkpoint(
    native_module, table_factory,
):
    assert native_module.HISTORY_ARCHIVE_CHECKPOINT_ENABLED
    port = MemoryRuntimeStatePort(_memory(table_factory, malformed=True))
    expected = port.snapshot_state()
    payload, archive = port.snapshot_archive_state()
    assert payload == expected
    assert archive is not None
    with pytest.raises(ValueError, match="invalid conversation reply ledger"):
        archive.require_rows()


def test_archive_refusal_is_not_a_checkpoint_save_failure(tmp_path, monkeypatch):
    instance = app(tmp_path)
    begin(instance)
    original = instance.history._capture_archive

    async def refused(reason):
        snapshot, _ = await original(reason)
        return snapshot, NativeArchiveRows(10, "invalid archive facts", None)

    monkeypatch.setattr(instance.history, "_capture_archive", refused)
    assert asyncio.run(instance.history.checkpoint_async("compact"))
    assert instance.history.store.sequence == 1
    assert instance.history.status == "degraded"
    assert instance.history.archive_error == "ValueError: resident history archive failed"
