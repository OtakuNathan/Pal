from __future__ import annotations

from dataclasses import replace

import pytest

from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, TextPartIR
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.turn_ir import L1TurnStore
from pal.memory.visibility_values import RoundSafetyKind
from pal.shared.tool_protocol import ToolResultIR, new_tool_call
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def native_store(native_module):
    if not getattr(native_module, "HISTORY_CONTEXT_FACTS_ENABLED", False):
        pytest.skip("native L1 visibility facts required")
    return lambda turns=(): L1TurnStore(turns, table_factory=native_turn_table_factory(native_module))


def test_native_visibility_is_exact_and_no_portable_scan(native_store, monkeypatch):
    portable = L1TurnStore()
    first = portable.begin("first", user_text="task")
    hidden = LLMMessageIR(MessageRole.USER, (TextPartIR("hidden"),), message_id="hidden")
    expired = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("expired"),), message_id="expired",
                           semantic_kind="pal_prompt_context", metadata={"pal_authored": True})
    call = new_tool_call("c", "read", {})
    first = first.append(hidden).append(expired).append(LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id="call"))
    first = first.append_tool_result(ToolResultIR("c", "read", "body"))
    result_id = first.messages[-1].message_id
    first = replace(first, metadata={"prompt_context_state": {"excluded": ["hidden"]},
        "observation_coverage": {"plugin": {"states": {"value": {"revision": 7, "message_id": result_id}}}}})
    first = first.settle()
    portable.replace(first)
    active = portable.begin("active", user_text="next")
    expected = portable.context_view("active", (first,))
    store = native_store(portable.turns)
    native_first = store.get("first")
    import pal.memory.context_view as compatibility
    monkeypatch.setattr(compatibility, "projected_messages", lambda *a, **kw: pytest.fail("native visibility fell back to Python scan"))
    actual = store.context_view("active", (native_first,))
    assert dict(actual.turns["first"].messages) == dict(expected.turns["first"].messages)
    assert dict(actual.turns["active"].messages) == dict(expected.turns["active"].messages)
    assert actual.state_proof("plugin", "value", 7) == expected.state_proof("plugin", "value", 7)
    assert actual.tool_result("first", "c") == result_id
    assert not actual.contains("first", "hidden") and not actual.contains("first", "expired")
    store.clear()
    assert actual.contains("first", result_id)  # detached old view remains immutable


def test_native_round_safety_reads_the_exact_live_draft_without_flattening(native_store, monkeypatch):
    store = native_store()
    assert store.round_safety("missing").kind is RoundSafetyKind.MISSING_ACTIVE
    store.begin("t", user_text="task")
    assert store.round_safety("t").kind is RoundSafetyKind.SAFE
    call = new_tool_call("c", "read", {})
    draft = LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id="a", state=MessageState.IN_PROGRESS)
    store._records.stream_assistant("t", draft)
    monkeypatch.setattr(store._records, "get", lambda *_: pytest.fail("round guard materialized Python history"))
    assert store.round_safety("t").kind is RoundSafetyKind.IN_PROGRESS
    store._records.stream_assistant("t", replace(draft, state=MessageState.COMPLETE))
    evidence = store.round_safety("t")
    assert evidence.kind is RoundSafetyKind.UNPAIRED and evidence.unpaired == ("c",)
    monkeypatch.undo()
    active = store.get("t")
    store.replace(active.append_tool_result(ToolResultIR("c", "read", "done")))
    assert store.round_safety("t").kind is RoundSafetyKind.SAFE
