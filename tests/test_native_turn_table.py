"""Native base-table values, detached publication and Python compatibility views."""
from __future__ import annotations

from dataclasses import replace
import gc
import json
from types import SimpleNamespace
import threading
import weakref

import pytest

from pal.memory.native_turn_storage import (
    NativeTurnTable, NativeTurnTableError, TableCode, native_turn_table_factory,
)
from pal.memory.turn_ir import L1TurnIR, L1TurnProtocolError, L1TurnStore
from pal.memory.turn_storage import TurnChange
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def table_factory(native_module):
    if not getattr(native_module, "HISTORY_PAYLOAD_ENABLED", False):
        pytest.skip("payload-enabled native extension required")
    return native_turn_table_factory(native_module)


def test_native_table_only_holds_weak_python_views(table_factory):
    store = L1TurnStore(table_factory=table_factory)
    turn = store.begin("t", user_text="retained exclusively by native values")
    assert store.get("t") is turn
    old = weakref.ref(turn)
    del turn
    gc.collect()
    assert old() is None
    assert not store._records._views
    restored = store.get("t")
    assert restored.messages[0].text == "retained exclusively by native values"
    assert store.get("t") is restored
    other = replace(restored, revision=restored.revision + 1, metadata={"fresh": True})
    store.replace(other)
    assert store.get("t") is other and restored.metadata == {}
    store.restore_turn(restored, expected=other)
    assert store.get("t") is restored
    assert isinstance(store.new_like()._records, NativeTurnTable)


def test_native_lossy_python_value_is_not_cached_as_authority(table_factory):
    store = L1TurnStore(table_factory=table_factory)
    turn = L1TurnIR.begin("noncanonical", metadata={"set": {1, 2}})
    with pytest.raises(L1TurnProtocolError, match="lossless canonical"):
        store.append(turn)
    assert store.turns == ()


def test_native_detached_reentrant_publication(table_factory):
    table = table_factory()
    one = L1TurnIR.begin("one", user_text="one")
    two = L1TurnIR.begin("two", user_text="two")
    with table.prepare(TurnChange.REPLACE_ALL, (one,)) as outer:
        assert table.ids() == ()
        with table.prepare(TurnChange.APPEND, (two,)) as inner:
            inner.publish()
        with pytest.raises(NativeTurnTableError) as error:
            outer.publish()
        assert error.value.code is TableCode.STALE
    assert table.ids() == ("two",)
    assert table.get("two") is two


def test_portal_table_rejects_malformed_and_stale_receipts(native_module, table_factory):
    table = native_module.HistoryTable(0)
    payload = json.dumps({"turn_id": "x", "state": "active", "revision": 0,
                          "metadata": {}, "messages": []})
    bad = table.prepare(3, (payload, "bad json"))
    assert bad[0] == TableCode.SYNTAX
    assert table.index() == (0, "", ())
    first = table.prepare(1, (payload,))
    assert first[0] == 0 and table.index()[2] == ()
    assert table.publish(first[2])[0] == 0
    assert table.publish(first[2])[0] == TableCode.WRONG_TICKET
    token = first[3][0]
    assert table.read("x", token)[0] == 0
    assert table.read("x", token + 1)[0] == TableCode.STALE
    with pytest.raises((TypeError, RuntimeError, ValueError)):
        table.read("x", -1)
    assert table.prepare(1, (payload,))[0] == TableCode.DUPLICATE
    statuses = []
    thread = threading.Thread(target=lambda: statuses.extend([table.index()[0], table.checkpoint((0, ()))[0]]))
    thread.start()
    thread.join(2)
    assert statuses == [TableCode.WRONG_OWNER, TableCode.WRONG_OWNER]


def test_missing_payload_capability_is_explicit():
    with pytest.raises(RuntimeError, match="payload-enabled"):
        native_turn_table_factory(SimpleNamespace())


def test_native_direct_protocol_guard(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.llm.serde import message_to_payload
    from pal.shared.tool_protocol import ToolResultIR, new_tool_call

    table = native_module.HistoryTable(0)
    call = LLMMessageIR(MessageRole.ASSISTANT, (new_tool_call("c", "read", {}),))
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("c", "read", "done"),))

    def payload(state, messages):
        return json.dumps({"turn_id": "x", "state": state, "revision": 0,
                           "metadata": {}, "messages": [message_to_payload(m) for m in messages]})

    assert table.prepare(1, (payload("active", (result,)),))[0] == TableCode.SCHEMA
    assert table.prepare(1, (payload("settled", (call,)),))[0] == TableCode.SCHEMA
    assert table.prepare(1, (payload("active", (call, call)),))[0] == TableCode.SCHEMA
    assert table.index()[2] == ()
    ready = table.prepare(1, (payload("settled", (call, result)),))
    assert ready[0] == 0 and table.publish(ready[2])[0] == 0


def test_native_round_owns_stream_and_only_snapshots_on_read(table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from unittest.mock import patch

    store = L1TurnStore(table_factory=table_factory)
    base = store.begin("t", user_text="stable prefix")
    message = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("first"),), message_id="stream")
    store.stream_assistant("t", message)
    first = store.get("t")
    assert store.has_open_round("t") and "_rounds" not in store.__dict__
    assert first.messages[0] is base.messages[0]
    with patch.object(NativeTurnTable, "get", side_effect=AssertionError("full turn read")):
        for i in range(100):
            fragment = replace(message, parts=(TextPartIR(str(i)),))
            store.stream_assistant("t", fragment)
        assert store.message("t", "stream") is fragment
    latest = store.get("t")
    assert latest.messages[0] is first.messages[0]
    assert latest.messages[-1].text == "99" and first.messages[-1].text == "first"
    assert latest.revision == first.revision + 100

    # Native draft must survive release of every Python snapshot/message view.
    first_ref, latest_ref = weakref.ref(first), weakref.ref(latest)
    del first, latest, base, message, fragment
    gc.collect()
    assert first_ref() is None and latest_ref() is None
    assert not store._records._round_views and not store._records._message_views
    restored = store.get("t")
    assert restored.messages[-1].text == "99"
    store.replace(restored.settle())
    assert not store.has_open_round("t")


def test_native_round_update_invalidates_detached_table_candidate(table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR

    store = L1TurnStore(table_factory=table_factory)
    store.begin("t", user_text="prefix")
    message = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("first"),), message_id="draft")
    store.stream_assistant("t", message)
    before = store.get("t")
    with store._records.prepare(TurnChange.REPLACE_ALL, ()) as prepared:
        store.stream_assistant("t", replace(message, parts=(TextPartIR("second"),)))
        with pytest.raises(NativeTurnTableError) as error:
            prepared.publish()
        assert error.value.code is TableCode.STALE
    assert store.get("t").messages[-1].text == "second"
    assert before.messages[-1].text == "first"
    store.clear()
    assert not store.has_open_round("t") and store.turns == ()


def test_base_only_native_wheel_is_not_accepted():
    with pytest.raises(RuntimeError, match="payload-enabled"):
        native_turn_table_factory(SimpleNamespace(HISTORY_PAYLOAD_ENABLED=1))


def test_native_history_projection_batch_identity_and_left_recipe(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, PromptRegionIR, TextPartIR
    from pal.llm.native_model_service import NativeModelHost
    from pal.memory.context_view import projected_messages
    from pal.memory.turn_ir import L1TurnState

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    store = L1TurnStore(table_factory=table_factory)
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("settled input"),), message_id="user",
                        metadata={"conversation_origin": "test"})
    assistant = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("settled output"),), message_id="assistant",
                             metadata={"committed_items": []})
    hidden = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("retired context"),), message_id="hidden",
                          semantic_kind="pal_prompt_context", metadata={"pal_authored": True})
    excluded = LLMMessageIR(MessageRole.USER, (TextPartIR("not selected"),), message_id="excluded")
    turn = L1TurnIR("turn", (hidden, user, assistant, excluded), L1TurnState.SETTLED, 3,
                    {"prompt_context_state": {"excluded": ["excluded"]}})
    store.append(turn)
    batch = store.native_projection_batch(turn)
    assert batch is not None
    assert batch.message_ids == tuple(message.message_id for message in projected_messages(turn, settled=True))
    assert store.native_projection_batch(replace(turn)) is None
    host = NativeModelHost(native_module)
    try:
        preamble = (LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("rules"),), message_id="system",
                               prompt_region=PromptRegionIR.STABLE_SYSTEM),)
        token = host.synchronize_left("endpoint", "scope", preamble, (batch,))
        assert token.count == 3
        again = store.native_projection_batch(turn)
        assert again is not None
        assert host.synchronize_left("endpoint", "scope", preamble, (again,), base=token) == token
        other = L1TurnIR("other", (replace(user, message_id="other-user"),), L1TurnState.SETTLED, 1)
        store.append(other)
        other_batch = store.native_projection_batch(other)
        assert other_batch is not None
        promoted = host.synchronize_left("endpoint", "scope", preamble, (again, other_batch), base=token)
        assert promoted.count == 4 and promoted.token != token.token
        changed = replace(turn, revision=4, messages=(hidden, replace(user, parts=(TextPartIR("changed"),)), assistant, excluded))
        store.replace(changed)
        assert store.native_projection_batch(turn) is None
        replacement_batch = store.native_projection_batch(changed)
        assert replacement_batch is not None and replacement_batch.record_token != batch.record_token
        replacement = host.synchronize_left("endpoint", "scope", preamble, (replacement_batch, other_batch), base=promoted)
        assert replacement.count == promoted.count and replacement.token != promoted.token
        assert host.shutdown()
    finally:
        host.close()


def test_native_projection_facts_are_bound_to_exact_settled_value(native_module, table_factory):
    from pal.llm.ir import (ImagePartIR, LLMMessageIR, MessageRole, NativeHistoryProjection,
                           PromptRegionIR, ReasoningPartIR, ReplayEnvelope, TextPartIR, WireShape)
    from pal.memory.turn_ir import L1TurnState
    if not getattr(native_module, "HISTORY_PROJECTION_FACTS_ENABLED", False):
        pytest.skip("native settled projection facts required")
    store = L1TurnStore(table_factory=table_factory)
    message = LLMMessageIR(MessageRole.USER, (ImagePartIR("https://example.invalid/image.png"),),
                           message_id="image", prompt_region=PromptRegionIR.SETTLED_HISTORY)
    assistant = LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("opaque"),), message_id="reason",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "old", "model", {"output": [], "_pal_compaction": {"version": 1}}),
        prompt_region=PromptRegionIR.SETTLED_HISTORY)
    effort = LLMMessageIR(MessageRole.USER, (TextPartIR("next"),), message_id="effort",
        metadata={"pal_effort_update": {"effort": "low"}}, prompt_region=PromptRegionIR.SETTLED_HISTORY)
    unbound = LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("unbound"),), message_id="unbound",
        prompt_region=PromptRegionIR.SETTLED_HISTORY)
    turn = L1TurnIR("facts", (message, assistant, effort, unbound), L1TurnState.SETTLED, 1)
    store.append(turn)
    first = store.native_projection_batch(turn)
    assert first is not None and first.facts is not None
    assert first.facts.has_image and first.facts.has_native_window
    assert first.facts.effort_update and first.facts.unbound_reasoning
    assert first.facts.replay_bindings == (("openai_response", "old", "model"),)
    recipe = NativeHistoryProjection(0, (first,), turn.messages)
    assert recipe.prefix_has_image and recipe.prefix_has_native_window
    assert store.native_projection_batch(turn).facts == first.facts
    changed = replace(turn, revision=2, messages=(replace(message, parts=(TextPartIR("new"),)),))
    store.replace(changed)
    assert store.native_projection_batch(turn) is None
    second = store.native_projection_batch(changed)
    assert second is not None and second.record_token != first.record_token
    assert not second.facts.has_image and not second.facts.has_native_window
    assert not second.facts.effort_update and not second.facts.unbound_reasoning
    assert not second.facts.replay_bindings
    # An old detached immutable batch never changes with the new owner token.
    assert first.facts.has_image and first.facts.has_native_window


def test_native_selected_history_pins_old_record_and_keeps_views_cold(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.turn_ir import L1TurnState
    if not getattr(native_module, "HISTORY_SELECTION_ENABLED", False):
        pytest.skip("native history selection required")
    store = L1TurnStore(table_factory=table_factory)
    first = L1TurnIR("first", (LLMMessageIR(MessageRole.USER, (TextPartIR("old"),), message_id="u"),),
                     L1TurnState.SETTLED, 1)
    duplicate = replace(first, turn_id="duplicate", metadata={"_pal_input_id": " input "},
                        messages=(replace(first.messages[0], message_id="du"),))
    store.append(first)
    store.append(duplicate)
    store.begin("active", user_text="right")
    selection = store.select_native_history("input")
    assert selection is not None
    assert [record.turn_id for record in selection.records] == ["first"]
    assert store.select_native_history("input") is selection
    active = store.get("active")
    store.replace(replace(active, revision=active.revision + 1))
    assert store.select_native_history("input") is selection
    record = selection.records[0]
    assert not record.materialized and record.batch.message_ids == ("u",)
    view = store.context_view("active", selection)
    assert view.contains("first", "u")
    assert not record.materialized  # identity and proof query never read payload
    newer = replace(first, revision=2, messages=(replace(first.messages[0], parts=(TextPartIR("new"),)),))
    store.replace(newer)
    assert selection[0] == first  # raw pin survives replacement
    latest = store.select_native_history("input")
    assert latest is not None and latest.records[0].batch.record_token != record.batch.record_token
    assert latest[0] == newer
    assert store.select_native_history("input") is latest
    different = store.select_native_history("other")
    assert [record.turn_id for record in different.records] == ["first", "duplicate"]
    assert store.select_native_history("other") is different
    store.clear()
    assert store._records._selected_cache is None
    empty = store.select_native_history("other")
    assert empty is not None and len(empty) == 0
    assert store.select_native_history("other") is empty
    assert selection[0] == first
    # A selected pin is not a borrow of the mutable table, or an owning
    # reference to that table. It can be read after the owner is retired.
    detached = different.records[1]
    assert not detached.materialized
    del store
    gc.collect()
    assert detached.materialize() == duplicate
    failures = []
    def foreign():
        failures.append(native_module.read_selected_message(detached._pin, 0)[0])
    thread = threading.Thread(target=foreign)
    thread.start()
    thread.join()
    assert failures == [TableCode.WRONG_OWNER]


def test_native_projected_messages_only_read_left_for_explicit_compatibility():
    from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeHistoryBatch,
        NativeHistoryFacts, NativeHistoryProjection, NativeProjectedMessages, PromptRegionIR, TextPartIR)
    pre = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("rules"),), message_id="p", prompt_region=PromptRegionIR.STABLE_SYSTEM)
    left = LLMMessageIR(MessageRole.USER, (TextPartIR("left"),), message_id="l", prompt_region=PromptRegionIR.SETTLED_HISTORY)
    right = LLMMessageIR(MessageRole.USER, (TextPartIR("right"),), message_id="r", prompt_region=PromptRegionIR.ACTIVE_INPUT)
    batch = NativeHistoryBatch(1, 1, ("l",), object(), NativeHistoryFacts(False, False, False, False, ()))
    reads = []
    def read():
        reads.append(True)
        return (left,)
    messages = NativeProjectedMessages((pre,), (batch,), (right,), read)
    recipe = NativeHistoryProjection(1, (batch,), messages)
    request = LLMRequestIR(messages, (), GenerationPolicyIR(100), native_history_projection=recipe)
    assert request.messages is messages and request.message_ids() == ("p", "l", "r")
    assert request.messages[:1] == (pre,) and request.messages[recipe.prefix_count:] == (right,)
    assert replace(request, model_hint="model").messages is messages
    assert not reads
    assert tuple(request.messages) == (pre, left, right)
    assert reads == [True]


def test_native_selected_evidence_reads_only_matching_messages(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
    from pal.memory.turn_ir import L1TurnState
    if not getattr(native_module, "HISTORY_SELECTION_ENABLED", False):
        pytest.skip("native history selection required")
    store = L1TurnStore(table_factory=table_factory)
    u = LLMMessageIR(MessageRole.USER, (TextPartIR("unrelated"),), message_id="u")
    call = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("c", "read_checklist", {}),), message_id="call")
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("c", "read_checklist", "No active checklist.", True),), message_id="result")
    store.append(L1TurnIR("closed", (u, call, result), L1TurnState.SETTLED, 1))
    selection = store.select_native_history("")
    assert selection is not None
    assert [message.message_id for message in selection.evidence_messages(frozenset({"read_checklist"}), "checklist")] == ["call", "result"]
    assert not selection.records[0].materialized
    view = store.context_view("absent", selection)
    assert view.tool_result("closed", "c") == "result"
    assert view.turns["closed"].messages["u"] == u
    assert not selection.records[0].materialized


def test_native_selection_refuses_unported_projection_before_admission(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.turn_ir import L1TurnState
    if not getattr(native_module, "HISTORY_SELECTION_ENABLED", False):
        pytest.skip("native history selection required")
    store = L1TurnStore(table_factory=table_factory)
    authored = L1TurnIR("extension",
        (LLMMessageIR(MessageRole.USER, (TextPartIR("retained extension value"),),
                      message_id="u", metadata={"extension_policy": True}),),
        L1TurnState.SETTLED, 1, {"_pal_input_id": "input"})
    store.append(authored)
    skipped = store.select_native_history("input")
    assert skipped is not None and not skipped
    assert store.select_native_history("other") is None
    assert store.get("extension") == authored
    # Unsupported projection never authorizes an empty or stale native L.
    assert store._records._selected_cache is None
    selected = store.select_native_history("input")
    assert selected is not None and not selected
    assert store.select_native_history("input") is selected
