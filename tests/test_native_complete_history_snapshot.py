"""Full native checkpoint export must not instantiate Python turn/message IR."""
from __future__ import annotations

from dataclasses import replace

import pytest

from pal.llm.ir import LLMMessageIR, MessageRole, ReasoningPartIR, TextPartIR
from pal.memory.native_turn_storage import NativeTurnTable
from pal.memory.persistence.contracts import NativeHistoryCapture
from pal.memory.persistence.journal_wire import (
    MappedJournalError, _pack_native, _unpack_native, unpack_complete_history,
)
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
from tests.test_native_live_bridge import native_module
from tests.test_native_turn_table import table_factory


def _fixture_turns():
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("中文🌚\0"),), message_id="left-user",
                        semantic_kind="user_request",
                        metadata={"conversation_timestamp": "2000-01-01T00:00:00+00:00"})
    answer = LLMMessageIR(MessageRole.ASSISTANT,
                         (ReasoningPartIR("historical reasoning"), TextPartIR("visible")),
                         message_id="left-answer", metadata={"nested": {"integer": 2**62}})
    return (
        L1TurnIR("left", (user, answer), L1TurnState.SETTLED, revision=4,
                 metadata={"conversation_tracking": True, "conversation_replies": [
                     {"source_message_id": "left-answer", "message_id": "reply", "text": "visible"},
                 ]}),
        L1TurnIR("right", (LLMMessageIR(MessageRole.USER, (TextPartIR("R"),), message_id="right-user"),)),
    )


def test_full_native_checkpoint_matches_portable_dto_without_materializing(table_factory, monkeypatch):
    records = _fixture_turns()
    native_store = L1TurnStore(records, table_factory=table_factory)
    portable_store = L1TurnStore(records)
    native = MemoryRuntimeStatePort(MemoryService(l1_store=InMemoryL1Store(native_store)))
    portable = MemoryRuntimeStatePort(MemoryService(l1_store=InMemoryL1Store(portable_store)))
    draft = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("streamed draft"),), message_id="right-answer")
    for store in (native_store, portable_store):
        store.stream_assistant("right", draft)
    expected = portable.snapshot_state()
    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "get", lambda *args: pytest.fail("full checkpoint materialized a native turn"))
        patch.setattr("pal.memory.runtime_state.message_to_payload",
                      lambda *args: pytest.fail("full checkpoint serialized Python IR"))
        actual = native.snapshot_state()
        assert actual == expected
        assert native.snapshot_state() == expected
    updated = replace(draft, parts=(TextPartIR("updated draft"),))
    for store in (native_store, portable_store):
        store.stream_assistant("right", updated)
    assert native.snapshot_state() == portable.snapshot_state()


def test_full_native_capture_empty_and_strict_receipt_binding(table_factory):
    empty = L1TurnStore(table_factory=table_factory)
    capture = empty.capture_complete_native_history()
    assert capture is not None
    assert unpack_complete_history(capture) == []
    store = L1TurnStore(_fixture_turns(), table_factory=table_factory)
    complete = store.capture_complete_native_history()
    assert isinstance(complete, NativeHistoryCapture)
    wire = _unpack_native(complete.read_payload())
    assert [row["turn_id"] for row in unpack_complete_history(complete)] == ["left", "right"]
    for edited in (
        {**wire, "prior_table": wire["table"]},
        {**wire, "table": wire["table"] + 1},
        {**wire, "changed": list(reversed(wire["changed"]))},
        {**wire, "changed": wire["changed"][:1]},
        {**wire, "keys": list(reversed(wire["keys"]))},
    ):
        with pytest.raises(MappedJournalError):
            unpack_complete_history(replace(complete, payload=_pack_native(edited)))
    delta = store.checkpoint_native(complete.cursor)
    with pytest.raises(MappedJournalError):
        unpack_complete_history(delta)


def test_native_checkpoint_pin_retains_exact_payload_after_history_owner_destruction(table_factory):
    store = L1TurnStore(_fixture_turns(), table_factory=table_factory)
    capture = store.capture_complete_native_history()
    assert isinstance(capture, NativeHistoryCapture)
    assert not isinstance(capture.storage_payload(), bytes)
    expected = capture.read_payload()
    store.stream_assistant("right", LLMMessageIR(
        MessageRole.ASSISTANT, (TextPartIR("new draft"),), message_id="right-answer"))
    changed = store.capture_complete_native_history()
    assert isinstance(changed, NativeHistoryCapture)
    assert changed.read_payload() != expected
    del store
    assert capture.read_payload() == expected
    assert capture.read_payload() == expected
    assert [row["turn_id"] for row in unpack_complete_history(capture)] == ["left", "right"]
