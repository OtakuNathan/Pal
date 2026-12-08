"""History Owner is the authority for ordinary conversation timestamps."""
from __future__ import annotations

from dataclasses import replace
from datetime import datetime, timezone

import pytest

from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, TextPartIR
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnStore
from pal.memory.native_turn_storage import native_turn_table_factory
from tests.test_native_live_bridge import native_module  # noqa: F401


def memory_with_owner(module):
    if not getattr(module, "HISTORY_CONVERSATION_STAMPS_ENABLED", 0):
        pytest.skip("native conversation timestamp owner unavailable")
    return MemoryService(l1_store=InMemoryL1Store(
        L1TurnStore(table_factory=native_turn_table_factory(module))))


def assistant(identity, text, timestamp=None):
    return LLMMessageIR(
        MessageRole.ASSISTANT, (TextPartIR(text),), message_id=identity,
        state=MessageState.IN_PROGRESS,
        metadata={} if timestamp is None else {"conversation_timestamp": timestamp},
    )


def test_native_stream_timestamp_does_not_enter_python_cache(native_module, monkeypatch):
    memory = memory_with_owner(native_module)

    def forbidden(*args):
        pytest.fail("native streaming entered Python timestamp ledger or clock")

    monkeypatch.setattr(memory, "_conversation_timestamp", forbidden)
    memory.begin_l1_turn("tracked", user_text="input", metadata={"conversation_tracking": True})
    memory.begin_l1_turn("untracked", user_text="input")
    memory.stream_l1_assistant("tracked", assistant("a", "first", "original"))
    memory.stream_l1_assistant("tracked", assistant("a", "first more", "later"))
    memory.stream_l1_assistant("untracked", assistant("b", "plain"))
    assert memory.history.message("tracked", "a").metadata["conversation_timestamp"] == "original"
    assert "conversation_timestamp" not in memory.history.message("untracked", "b").metadata
    assert not memory._conversation_turns and not memory._conversation_times
    memory.soft_reset()
    memory.begin_l1_turn("tracked", user_text="new input", metadata={"conversation_tracking": True})
    memory.stream_l1_assistant("tracked", assistant("a", "new"))
    stamp = datetime.fromisoformat(memory.history.message("tracked", "a").metadata["conversation_timestamp"])
    assert stamp.tzinfo is not None and stamp.utcoffset() == timezone.utc.utcoffset(stamp)


def test_native_timestamp_ledger_preserves_authored_stream_body(native_module):
    memory = memory_with_owner(native_module)
    memory.begin_l1_turn("tracked", user_text="input", metadata={"conversation_tracking": True})
    first = assistant("a", "prefix", "first")
    memory.stream_l1_assistant("tracked", first)
    next_fragment = replace(first, parts=(TextPartIR("prefix suffix"),),
                            metadata={"conversation_timestamp": "later", "comment": "owner fixture"})
    memory.stream_l1_assistant("tracked", next_fragment)
    stored = memory.history.message("tracked", "a")
    assert stored.parts == next_fragment.parts
    assert stored.metadata == {**next_fragment.metadata, "conversation_timestamp": "first"}
    # Stamping never changes the offered DTO.
    assert next_fragment.metadata["conversation_timestamp"] == "later"


def test_native_stamp_preserves_truthy_legacy_annotation(native_module):
    memory = memory_with_owner(native_module)
    memory.begin_l1_turn("tracked", user_text="input", metadata={"conversation_tracking": True})
    first = assistant("a", "prefix", {"old": "undated"})
    memory.stream_l1_assistant("tracked", first)
    memory.stream_l1_assistant("tracked", assistant("a", "prefix suffix", "later"))
    assert memory.history.message("tracked", "a").metadata["conversation_timestamp"] == {"old": "undated"}
