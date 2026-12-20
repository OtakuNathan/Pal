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


def test_native_settled_series_exact_recipe_budget_and_wire(native_module, table_factory):
    from pal.llm.ir import (GenerationPolicyIR, ImagePartIR, LLMMessageIR, LLMRequestIR,
        MessageRole, NativeHistoryProjection, NativeProjectedMessages, PromptRegionIR, TextPartIR)
    from pal.llm.native_model_invocation import NativeProjectionBridge, NativeRouteAdmission, NativeRouteReason
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.transport import DirectEndpointTransport
    from pal.memory.turn_ir import L1TurnState
    from tests.test_model_switch import endpoint

    if not getattr(native_module, "MODEL_BATCH_SERIES_ENABLED", False):
        pytest.skip("native settled series required")
    store = L1TurnStore(table_factory=table_factory)

    def add(id, part):
        row = L1TurnIR(id, (LLMMessageIR(MessageRole.USER, (part,), message_id=id + "-u"),), L1TurnState.SETTLED)
        store.append(row)
        return row

    add("first", TextPartIR("first"))
    add("second", TextPartIR("second"))
    selected = store.select_native_history("")
    assert selected is not None and selected.series is not None
    assert selected.series.batches is selected.batches and selected.series.message_count == 2
    assert store.select_native_history("") is selected
    preamble = (LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("rules"),), message_id="system",
        prompt_region=PromptRegionIR.STABLE_SYSTEM),)
    right = (LLMMessageIR(MessageRole.USER, (TextPartIR("current"),), message_id="right",
        prompt_region=PromptRegionIR.ACTIVE_INPUT),)

    def forbidden():
        pytest.fail("native series must not materialize the settled prefix")

    def make(selection, series=True):
        view = NativeProjectedMessages(preamble, selection.batches, right, forbidden,
                                       selection.series if series else None)
        recipe = NativeHistoryProjection(1, selection.batches, view)
        return LLMRequestIR(view, (), GenerationPolicyIR(128), logical_scope_id="scope",
                            native_history_projection=recipe)

    host = NativeModelHost(native_module)
    binding = DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(
        endpoint("endpoint", "offline", provider="test", transport="http", wire_shape="openai_completion",
                 base_url="http://127.0.0.1:1/v1", capabilities_blob={}, thinking_levels_blob=["off"],
                 default_thinking_level="off", supports_response_continuation=False))
    try:
        original = make(selected)
        legacy = make(selected, False)
        assert original.native_history_projection.settled_series is selected.series
        assert original.native_history_projection.series_offset == 0
        packed = host._budget_value("endpoint", "scope", "", original)
        assert packed[4] == ((), selected.series.handle)
        assert host._budget_value("endpoint", "scope", "", legacy)[4] == tuple(b.handle for b in selected.batches)
        a = host.measure_budget("endpoint", "scope", "", original)
        b = host.measure_budget("endpoint", "scope", "", legacy)
        assert a.estimate == b.estimate and b.prepared_stable == 0
        assert NativeRouteAdmission.select(binding, original) is NativeRouteAdmission.select(binding, legacy) is NativeRouteReason.DIRECT
        bridge = NativeProjectionBridge(host, direct=True)
        start, _ = bridge.measured_left("endpoint", original)
        assert start.count == 3
        assert bridge.measured_left("endpoint", original)[0] == start
        assert bridge.measured_left("endpoint", legacy)[0] == start

        add("third", TextPartIR("third"))
        extended = store.select_native_history("")
        assert extended.series.handle is not selected.series.handle
        request = make(extended)
        grown, _ = bridge.measured_left("endpoint", request)
        assert grown.count == 4 and grown.token != start.token
        measured = host.measure_budget("endpoint", "scope", "", request)
        assert measured.prepared_stable == 1
        # The earlier selection is independently owned even after replacement.
        restored, _ = bridge.measured_left("endpoint", original)
        assert restored.count == start.count and restored.token != grown.token
        assert host.measure_budget("endpoint", "scope", "", original).estimate == a.estimate
        assert not original.messages.materialized and not request.messages.materialized

        add("image", ImagePartIR("https://example.invalid/image"))
        image = store.select_native_history("")
        assert image.series.facts.has_image
        image_request = make(image)
        assert image_request.native_history_projection.prefix_has_image
        assert NativeRouteAdmission.select(binding, image_request) is NativeRouteReason.HISTORY
        assert NativeRouteAdmission.select(binding, make(image, False)) is NativeRouteReason.HISTORY
        assert not image_request.messages.materialized
    finally:
        host.close()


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
                             metadata={"committed_items": [], "provider_response_metadata": {"container": {"id": "old"}}})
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
        updated_user = replace(user, metadata={"conversation_timestamp": "new timestamp"})
        updated_assistant = replace(assistant, provider_diagnostics={"container": {"id": "new"}})
        updated = replace(turn, revision=4, messages=(hidden, updated_user, updated_assistant, excluded))
        store.replace(updated)
        assert store.get("turn").messages[2].provider_diagnostics == {"container": {"id": "new"}}
        assert "provider_response_metadata" not in store.get("turn").messages[2].metadata
        assert store.native_projection_batch(turn) is None
        assert store.get("turn").messages[1].metadata == updated_user.metadata
        updated_batch = store.native_projection_batch(updated)
        assert updated_batch is not None and updated_batch.record_token != batch.record_token
        code, _, payload = store._records._native.read("turn", updated_batch.record_token)
        assert code == TableCode.OK
        assert json.loads(payload)["messages"][2]["metadata"]["provider_response_metadata"] == {"container": {"id": "new"}}
        assert host.synchronize_left("endpoint", "scope", preamble, (updated_batch, other_batch), base=promoted) == promoted
        changed = replace(updated, revision=5, messages=(hidden, replace(updated_user, parts=(TextPartIR("changed"),)), assistant, excluded))
        store.replace(changed)
        assert store.native_projection_batch(turn) is None
        replacement_batch = store.native_projection_batch(changed)
        assert replacement_batch is not None and replacement_batch.record_token != batch.record_token
        replacement = host.synchronize_left("endpoint", "scope", preamble, (replacement_batch, other_batch), base=promoted)
        assert replacement.count == promoted.count and replacement.token != promoted.token
        policy_message = replace(changed.messages[1], metadata={"pal_effort_update": {"effort": "high"}})
        policy = replace(changed, revision=6, messages=(hidden, policy_message, assistant, excluded))
        store.replace(policy)
        policy_batch = store.native_projection_batch(policy)
        assert policy_batch is not None and policy_batch.facts.effort_update
        policy_token = host.synchronize_left("endpoint", "scope", preamble, (policy_batch, other_batch), base=replacement)
        assert policy_token.token != replacement.token
        selection = replace(policy, revision=7, metadata={"prompt_context_state": {"excluded": ["assistant", "excluded"]}})
        store.replace(selection)
        selected = store.native_projection_batch(selection)
        assert selected is not None and selected.message_ids == ("user",)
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


def test_compact_anchor_and_repair_reuse_exact_native_batches(native_module, table_factory, monkeypatch):
    from pal.memory.turn_ir import L1TurnState
    from pal.llm.cache_capabilities import PromptCacheDialect
    from pal.llm.compaction_engine import CompactionClockKind, CompactionEngine, _repair_request
    from pal.llm.history_projection import HistoryProjection
    from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeHistoryProjection,
                            NativeProjectedMessages, PromptRegionIR, TextPartIR, WireShape)
    from pal.llm.native_model_invocation import NativeProjectionBridge, NativeRouteAdmission, NativeRouteReason, _admit
    from pal.llm.native_model_service import NativeEndpointConfig, NativeModelHost
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import endpoint
    from pal.llm.prompt_cache import PromptCacheCoordinator, PromptCachePlan, PromptCacheTrackPlan
    from pal.llm.resident_compaction import PalCompactionPolicy
    from pal.llm.shapes.base import ShapeContext
    from pal.memory.native_selection import NativeSelectedTurn
    from pal.memory.service import InMemoryL1Store, MemoryService
    from tests.isolated_demo.developer.test_native_lr_projection import expected

    if not (getattr(native_module, "HISTORY_COMPACT_PROJECTION_FACTS_ENABLED", False)
            and getattr(native_module, "MODEL_SERVICE_ENABLED", False)):
        pytest.skip("native compact projection facts and model host required")
    store = L1TurnStore(table_factory=table_factory)
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    def message(role, text, region):
        return LLMMessageIR(role, (TextPartIR(text),), message_id=text, prompt_region=region)
    pre = message(MessageRole.SYSTEM, "system", PromptRegionIR.STABLE_SYSTEM)
    left = message(MessageRole.USER, "frozen", PromptRegionIR.SETTLED_HISTORY)
    right = message(MessageRole.USER, "private R", PromptRegionIR.ACTIVE_INPUT)
    store.append(L1TurnIR("t", (left,), L1TurnState.SETTLED))
    selected = store.select_native_history("")
    def forbidden(*_):
        pytest.fail("decoded a frozen anchor body")
    view = NativeProjectedMessages((pre,), selected.batches, (right,), forbidden)
    base = LLMRequestIR(view, (), GenerationPolicyIR(128), logical_scope_id="pal:resident",
        native_history_projection=NativeHistoryProjection(1, selected.batches, view))
    ctx = ShapeContext(WireShape.OPENAI_RESPONSE, "endpoint", "offline")
    cache = PromptCacheCoordinator()
    plan = PromptCachePlan("scope", "key", PromptCacheDialect.OPENAI_AUTOMATIC,
        anchor=PromptCacheTrackPlan("anchor", "5m", submitted_message_id="frozen", submitted_fingerprint="fingerprint"))
    from pal.llm.ir import NativeFailureContext
    base = replace(base, native_failure_context=NativeFailureContext({"turn_id": "prior"}, forbidden),
                   metadata={"failure_context": {"turn_id": "prior"}})
    cache._remember(plan, request=base, context=ctx)
    retained_anchor = cache.eligible_anchor_request(logical_scope_id="pal:resident", endpoint_id="endpoint")["request"]
    assert retained_anchor.native_failure_context is None and "failure_context" not in retained_anchor.metadata
    addition = message(MessageRole.ASSISTANT, "new in L", PromptRegionIR.SETTLED_HISTORY)
    store.append(L1TurnIR("second", (addition,), L1TurnState.SETTLED))
    memory.history_root.promote()
    memory.history_root.begin_right_turn("r", user_message=right)
    cut = memory.begin_left_compaction("run", reason="compare")
    monkeypatch.setattr(NativeSelectedTurn, "materialize", forbidden)
    projection = HistoryProjection(None, [], forbidden, lambda _: {"capabilities": {"_pal_native_direct_projection": True}},
                                   native_settled_projection=True)
    replay, dialect, shape = projection.compaction_replay(memory,
        llm_runtime=SimpleNamespace(prompt_cache_eligible_anchor_request=cache.eligible_anchor_request),
        logical_scope_id="pal:resident", preferred_endpoint_id="endpoint", include_active=False,
        active_turn_id="", left_message_ids=cut.message_ids())
    assert replay.message_ids() == ("system", "frozen", "new in L")
    snap = memory.capture_compaction(cut, target_input_budget=8192, reserved_output_tokens=512,
        clock_kind=CompactionClockKind.USER_TURN, clock_value=1, replay_request=replay,
        replay_dialect=dialect, replay_wire_shape=shape)
    compact = CompactionEngine(PalCompactionPolicy())._request(snap, "", attempt=1)
    repaired = _repair_request(compact, output="bad JSON", error="invalid", target=128)
    host = NativeModelHost(native_module)
    bridge = NativeProjectionBridge(host, direct=True)
    binding = DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(
        endpoint("endpoint", "offline", provider="test", transport="http", base_url="http://127.0.0.1:1/v1",
                 capabilities_blob={}, supports_response_continuation=False))
    try:
        host.mount(NativeEndpointConfig("endpoint", "offline", "http://127.0.0.1:1/v1",
                                       "openai_response", "test", direct=True))
        first = None
        for req in (compact, repaired):
            assert req.native_history_projection.source_messages is req.messages
            assert req.native_history_projection.batches[0] is selected.batches[0]
            assert "private R" not in req.message_ids()
            assert NativeRouteAdmission.select(binding, req) is NativeRouteReason.DIRECT
            _, admitted, _ = _admit(binding, req, None, stream=False, chain=False, split=True)
            oracle = replace(req, messages=(pre, left, *req.messages.right), native_history_projection=None)
            from pal.llm.ir import NativeRightMessages
            with monkeypatch.context() as hot:
                if getattr(native_module, "HISTORY_RANGE_COMPOSITION_ENABLED", False):
                    assert isinstance(req.messages.right, NativeRightMessages)
                    hot.setattr(NativeRightMessages, "_materialize", forbidden)
                    hot.setattr(NativeSelectedTurn, "message_at", forbidden)
                projected, token = bridge.prepare("endpoint", admitted)
                assert token.count == 2 and (first is None or token == first)
                first = token
                native_budget = host.measure_budget("endpoint", req.logical_scope_id, "", req)
                oracle_budget = host.measure_budget("endpoint", req.logical_scope_id, "", oracle)
                assert native_budget.estimate == oracle_budget.estimate
                stream = host.generate("endpoint", projected, "comparison", stream=False, timeout_ms=3000,
                                       left=token, expected_wire=expected(WireShape.OPENAI_RESPONSE, oracle))
                host.close_stream(stream.stream_id)
    finally:
        host.close()


@pytest.mark.parametrize("count", range(6))
def test_anchor_cut_can_split_or_drop_an_active_batch(count):
    from pal.llm.compaction_engine import _replay_scope_safe
    from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeHistoryBatch,
        NativeHistoryFacts, NativeHistoryProjection, NativeProjectedMessages, NativeRightMessages, PromptRegionIR, TextPartIR)

    facts = NativeHistoryFacts(False, False, False, False, (), compact_scope_clean=True)
    pre = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("pre"),), prompt_region=PromptRegionIR.STABLE_SYSTEM)
    left = LLMMessageIR(MessageRole.USER, (TextPartIR("left"),), message_id="l", prompt_region=PromptRegionIR.SETTLED_HISTORY)
    active = tuple(LLMMessageIR(MessageRole.USER, (TextPartIR(s),), message_id=s,
                               prompt_region=PromptRegionIR.ACTIVE_INPUT) for s in ("a", "b", "tail"))
    reads = []
    def read_active():
        reads.append("active")
        return active[:2]
    batch = NativeHistoryBatch(1, 1, ("l",), object(), facts)
    r = NativeRightMessages(NativeHistoryBatch(1, 2, ("a", "b"), object(), facts), active[2:], read_active)
    source = NativeProjectedMessages((pre,), (batch,), r, lambda: (left,))
    request = LLMRequestIR(source, (), GenerationPolicyIR(100), native_history_projection=NativeHistoryProjection(1, (batch,), source))
    control = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("old control"),), semantic_kind="pal_prompt_context",
                           metadata={"pal_authored": True, "scope_turn_id": "old"})
    cut = request.with_message_suffix((control,), keep=count)
    assert not _replay_scope_safe(cut, preserve_turn_scoped=False)
    assert reads == (["active"] if count == 3 else [])
    assert (cut.native_history_projection is not None) == (count >= 2)
    assert tuple(cut.messages) == (*(pre, left, *active)[:count], control)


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


@pytest.mark.parametrize("semantic_invalid", [False, True])
def test_native_selection_distinguishes_owner_annotations_from_invalid_wire(native_module, table_factory, semantic_invalid):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.turn_ir import L1TurnState
    if not getattr(native_module, "HISTORY_SELECTION_ENABLED", False):
        pytest.skip("native history selection required")
    store = L1TurnStore(table_factory=table_factory)
    authored = L1TurnIR("extension",
        (LLMMessageIR(MessageRole.USER, (TextPartIR("retained extension value"),),
                      message_id="u", metadata=({"preserve_replay_for_output_recovery": True} if semantic_invalid
                                                else {"extension_policy": True})),),
        L1TurnState.SETTLED, 1, {"_pal_input_id": "input"})
    store.append(authored)
    skipped = store.select_native_history("input")
    assert skipped is not None and not skipped
    visible = store.select_native_history("other")
    assert store.get("extension") == authored
    if semantic_invalid:
        # Unsupported semantic projection never authorizes an empty/stale L.
        assert visible is None
        assert store._records._selected_cache is None
    else:
        assert visible is not None and visible.records[0].turn_id == "extension"
        assert not visible.records[0].materialized
    selected = store.select_native_history("input")
    assert selected is not None and not selected
    assert store.select_native_history("input") is selected


@pytest.fixture
def submission_roots(native_module, table_factory):
    from pal.memory.history_root import HistoryRoot
    from pal.memory.history_owner import native_history_owner_factory
    if not getattr(native_module, "HISTORY_SUBMISSION_ENABLED", False):
        pytest.skip("native submission proof required")
    def create(turns=()):
        return (
            HistoryRoot(L1TurnStore(turns), incarnation="same"),
            HistoryRoot(L1TurnStore(turns, table_factory=table_factory),
                        incarnation="same", owner_factory=native_history_owner_factory(native_module)),
        )
    return create


def test_native_submission_proof_captures_only_r_and_accepts_late_tail(submission_roots, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.history_contracts import CutPosition
    from pal.memory.native_submission import NativeSubmissionMessages
    from pal.memory.turn_ir import L1TurnState
    _, root = submission_roots()
    q = LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="q")
    tail = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("tail"),), message_id="a")
    root.begin_right_turn("live", user_message=q)
    # The proof must not read any raw record, even the active R record.
    with monkeypatch.context() as patch:
        def forbidden(*args, **kwargs):
            pytest.fail("native submission traversed Python IR")
        patch.setattr(root.store._records, "get", forbidden)
        patch.setattr(NativeSubmissionMessages, "materialize", forbidden)
        prepared = root.prepare_submission(("q",))
        assert isinstance(prepared.messages, NativeSubmissionMessages)
        assert len(prepared.messages) == 1 and not prepared.messages.materialized
        assert not root.commit_submission(prepared, ())
        assert not root.commit_submission(replace(prepared, required_ids=frozenset()), ())
        assert not root.commit_submission(replace(prepared, target=CutPosition(20)), ("q",))
        assert not root.commit_submission(replace(prepared, target=CutPosition(2**64)), ("q",))
        assert not root.commit_submission(replace(prepared, target=CutPosition(-1)), ("q",))
    root.store.stream_assistant("live", tail)
    with monkeypatch.context() as patch:
        patch.setattr(root.store._records, "get", forbidden)
        patch.setattr(NativeSubmissionMessages, "materialize", forbidden)
        assert root.commit_submission(prepared, ("q",))
        assert not root.commit_submission(prepared, ("q",))
        assert root.promotable_turn_count(include_active=True) == (0, 2)
    assert root.cut.intra_messages == 1
    assert not prepared.messages.materialized
    assert tuple(prepared.messages) == (q,)
    assert root.left_messages() == (q,)
    assert root.right_messages() == (tail,)
    follow = root.prepare_submission(("a",))
    assert tuple(follow.messages) == (tail,)
    assert root.commit_submission(follow, ("a",))
    assert root.cut.intra_messages == 2
    root.store.replace(replace(root.store.get("live"), state=L1TurnState.SETTLED, revision=4))
    # Turn closure with no newly captured messages is not a submission.
    empty = root.prepare_submission(())
    assert not empty.messages and not root.commit_submission(empty, ())


def test_native_submission_proof_differential_protocol_and_stops(submission_roots):
    from itertools import combinations
    from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, TextPartIR
    from pal.memory.turn_ir import L1TurnState
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
    q = LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="q")
    context = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("context"),),
                           message_id="ctx", semantic_kind="pal_prompt_context")
    call = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("c", "tool", {}),), message_id="call")
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("c", "tool", "ok"),), message_id="result")
    answer = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("answer"),), message_id="a")
    incomplete = replace(answer, state=MessageState.INCOMPLETE)
    head = L1TurnIR("empty", (), L1TurnState.SETTLED)
    ids = ("q", "ctx", "call", "result", "a")
    for state, last in ((L1TurnState.ACTIVE, answer), (L1TurnState.SETTLED, answer),
                        (L1TurnState.INTERRUPTED, incomplete)):
        turn = L1TurnIR("body", (q, context, call, result, last), state)
        for n in range(len(ids) + 1):
            for included in combinations(ids, n):
                portable, native = submission_roots((head, turn))
                for include_active in (False, True):
                    assert native.promotable_turn_count(include_active=include_active) == portable.promotable_turn_count(include_active=include_active)
                old, new = portable.prepare_submission(included), native.prepare_submission(included)
                assert new.target == old.target
                assert new.required_ids == old.required_ids
                assert tuple(new.messages) == old.messages
                assert native.commit_submission(new, included) == portable.commit_submission(old, included)
                assert (native.cut.turn_count, native.cut.intra_messages) == (portable.cut.turn_count, portable.cut.intra_messages)
                for include_active in (False, True):
                    assert native.promotable_turn_count(include_active=include_active) == portable.promotable_turn_count(include_active=include_active)


def test_native_submission_proof_payload_equality_and_exact_fence(submission_roots, native_module):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.history_contracts import CutPosition
    from pal.memory.turn_ir import L1TurnState
    q = LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="q",
                     metadata={"nested": {"a": 1, "b": [True, 2**53 + 1]}})
    turn = L1TurnIR("t", (q,), L1TurnState.ACTIVE)
    portable, native = submission_roots((turn,))
    for root in (portable, native):
        prepared = root.prepare_submission(("q",))
        equal = replace(q, metadata={"nested": {"b": [1, 2**53 + 1], "a": 1.0}})
        root.store.replace(replace(turn, messages=(equal,), revision=1))
        assert root.commit_submission(prepared, ("q",))
    # A changed payload with the same identity is never accepted.
    for root in submission_roots((turn,)):
        prepared = root.prepare_submission(("q",))
        approximate = replace(q, metadata={"nested": {"a": 1, "b": [True, float(2**53 + 1)]}})
        root.store.replace(replace(turn, messages=(approximate,), revision=1))
        assert not root.commit_submission(prepared, ("q",))
    # A forged Python root stamp cannot resurrect a native proof after reset.
    _, native = submission_roots((turn,))
    prepared = native.prepare_submission(("q",))
    native.reset()
    native.store.append(turn)
    forged = replace(prepared, incarnation=native.incarnation, cut=native.cut)
    assert not native.commit_submission(forged, ("q",))
    _, other = submission_roots((turn,))
    wrong_owner = replace(prepared, incarnation=other.incarnation, cut=other.cut)
    assert not other.commit_submission(wrong_owner, ("q",))
    # Retired proof's compatibility view still owns its exact old payload.
    assert tuple(prepared.messages) == (q,)
    failures = []
    thread = threading.Thread(target=lambda: failures.append(native_module.read_submission(prepared.messages._pin)[0]))
    thread.start()
    thread.join()
    assert failures == [TableCode.WRONG_OWNER]


def test_native_submission_proof_compares_every_ir_part(submission_roots):
    from pal.llm.ir import (ArtifactRefPartIR, ImagePartIR, LLMMessageIR, MessageRole, ReasoningPartIR,
                            ReplayEnvelope, TextPartIR, WireShape)
    from pal.memory.turn_ir import L1TurnState
    from pal.shared.result_snapshot import ResultSnapshotRef
    from pal.shared.tool_protocol import EffectOutcome, ToolCallIR, ToolResultIR

    image = ImagePartIR("https://example.invalid/image", "image/png")
    artifact = ArtifactRefPartIR("a", "file", "f", "summary", "ready", ("read",))
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("q"), image, artifact), message_id="q")
    reasoning = ReasoningPartIR("think", True)
    call = ToolCallIR("c", "tool", {"nested": [1, "text"]})
    replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, "ep", "model", {"output": []}, {"source": 1})
    assistant = LLMMessageIR(MessageRole.ASSISTANT, (reasoning, call), message_id="a", replay=replay)
    ref = ResultSnapshotRef("snapshot", "relative/path", "digest", 123, "c", "full")
    result = ToolResultIR("c", "tool", "ok", structured={"x": 1}, context_delivery={"delivered": True},
                          snapshot_refs=(ref,), replay_result_ref="replay", effect=EffectOutcome.APPLIED)
    reply = LLMMessageIR(MessageRole.TOOL, (result,), message_id="r")
    original = (user, assistant, reply)
    edits = [
        (replace(user, parts=(TextPartIR("changed"), image, artifact)), assistant, reply),
        (replace(user, parts=(user.parts[0], replace(image, media_type="image/jpeg"), artifact)), assistant, reply),
        (replace(user, parts=(user.parts[0], image, replace(artifact, available_actions=("view",)))), assistant, reply),
        (user, replace(assistant, parts=(replace(reasoning, redacted=False), call)), reply),
        (user, replace(assistant, parts=(reasoning, ToolCallIR("c", "tool", {"nested": [2, "text"]}))), reply),
        (user, replace(assistant, replay=replace(replay, source_payload={"source": 2})), reply),
        (user, assistant, replace(reply, parts=(replace(result, effect=EffectOutcome.UNKNOWN),))),
        (user, assistant, replace(reply, parts=(replace(result, snapshot_refs=(replace(ref, coverage="unknown"),)),))),
        (user, assistant, replace(reply, parts=(replace(result, context_delivery={"delivered": False}),))),
    ]
    ids = ("q", "a", "r")
    turn = L1TurnIR("t", original, L1TurnState.ACTIVE)
    for messages in (original, *edits):
        portable, native = submission_roots((turn,))
        for root in (portable, native):
            proof = root.prepare_submission(ids)
            assert len(proof.messages) == 3
            root.store.replace(replace(turn, revision=1, messages=messages))
            assert root.commit_submission(proof, ids) == (messages == original)


def test_native_submission_generated_histories(submission_roots):
    import random
    from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, TextPartIR
    from pal.memory.turn_ir import L1TurnState
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

    r = random.Random(20261202)
    for trial in range(1_000):
        turns = []
        for i in range(r.randrange(1, 6)):
            state = r.choice([L1TurnState.SETTLED, L1TurnState.INTERRUPTED, L1TurnState.ABORTED, L1TurnState.ACTIVE])
            messages = []
            for j in range(r.randrange(0, 6)):
                key = f"{trial}:{i}:{j}"
                kind = r.randrange(4)
                if kind == 0:
                    call = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR(key, "local", {"x": j}),),
                                        message_id=key + ":c")
                    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR(key, "local", "ok"),),
                                          message_id=key + ":r")
                    messages.extend((call, result) if r.randrange(2) else (result, call))
                else:
                    role = r.choice([MessageRole.USER, MessageRole.ASSISTANT, MessageRole.DEVELOPER])
                    states = [MessageState.COMPLETE] * 3 + [MessageState.INCOMPLETE]
                    if state == L1TurnState.ACTIVE:
                        states.append(MessageState.IN_PROGRESS)
                    messages.append(LLMMessageIR(role, (TextPartIR(key),), message_id=key,
                        state=r.choice(states), semantic_kind="pal_prompt_context" if kind == 1 else ""))
            if state == L1TurnState.ACTIVE and r.randrange(2):
                key = f"{trial}:{i}:pending"
                messages.append(LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR(key, "local", {}),), message_id=key))
            turns.append(L1TurnIR(f"{trial}:{i}", tuple(messages), state))
        portable, native = submission_roots(turns)
        all_ids = tuple(m.message_id for turn in turns for m in turn.messages)
        for step in range(4):
            ids = tuple(identity for identity in all_ids if r.randrange(4))
            p, n = portable.prepare_submission(ids), native.prepare_submission(ids)
            assert (p.target, p.required_ids, p.messages) == (n.target, n.required_ids, tuple(n.messages)), (trial, step)
            assert portable.commit_submission(p, ids) == native.commit_submission(n, ids), (trial, step)
            assert (portable.cut.turn_count, portable.cut.intra_messages) == (
                native.cut.turn_count, native.cut.intra_messages), (trial, step)
            for active in (False, True):
                assert portable.promotable_turn_count(include_active=active) == native.promotable_turn_count(
                    include_active=active), (trial, step)



def test_native_active_projection_retains_exact_raw_pin_and_typed_request(native_module, table_factory):
    from pal.llm.ir import (ArtifactRefPartIR, GenerationPolicyIR, InstructionScopeIR, LLMMessageIR, LLMRequestIR,
                            MessageRole, NativeRightMessages, PromptRegionIR, TextPartIR)
    from pal.llm.native_model_service import NativeModelHost
    if not getattr(native_module, "HISTORY_ACTIVE_PROJECTION_ENABLED", False):
        pytest.skip("native active projection required")
    store = L1TurnStore(table_factory=table_factory)
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="q",
                        metadata={"conversation_origin": "test"})
    hidden = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("excluded"),), message_id="hidden")
    scoped = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("scope"),), message_id="scoped",
                          instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE)
    reply = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("prior response"),), message_id="r")
    turn = L1TurnIR("active", (hidden, scoped, user, reply),
                    metadata={"prompt_context_state": {"excluded": ["hidden"]}})
    store.append(turn)
    selected = store.native_active_projection(turn)
    assert selected is not None and selected.batch.message_ids == ("q", "r")
    assert store.native_active_projection(replace(turn)) is None
    tail = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("dynamic suffix"),), message_id="tail",
                        prompt_region=PromptRegionIR.ACTIVE_DYNAMIC)
    view = NativeRightMessages(selected.batch, (tail,), selected.projected_right)
    request = LLMRequestIR(view, (), GenerationPolicyIR(128), logical_scope_id="scope")
    assert request.messages is view and request.message_ids() == ("q", "r", "tail")
    assert not view.materialized and view[-1] == tail
    host = NativeModelHost(native_module)
    try:
        value = host._request("endpoint", request, 1000)
        assert len(value) == 4 and value[3] is selected.batch.handle
        assert [m["message_id"] for m in json.loads(value[1])["messages"]] == ["tail"]
        receipt = host.measure_budget("endpoint", "scope", "boundary", request)
        assert not view.materialized
        reference = (replace(user, prompt_region=PromptRegionIR.ACTIVE_INPUT),
                     replace(reply, prompt_region=PromptRegionIR.ACTIVE_HISTORY), tail)
        assert tuple(view) == reference
        portable = replace(request, messages=reference)
        expected = host.measure_budget("endpoint", "other", "boundary", portable)
        assert (receipt.estimate, receipt.growth, receipt.baseline) == (expected.estimate, expected.growth, expected.baseline)
        # Same scope, different exact record pin: prior R facts cannot be
        # reused even if the physical message IDs are unchanged.
        expanded = replace(user, parts=(TextPartIR("expanded " * 512),))
        newer = replace(turn, revision=1, messages=(hidden, scoped, expanded, reply))
        store.replace(newer)
        changed_selection = store.native_active_projection(newer)
        assert changed_selection is not None and changed_selection.batch.record_token != selected.batch.record_token
        changed_view = NativeRightMessages(changed_selection.batch, (tail,), changed_selection.projected_right)
        changed_request = replace(request, messages=changed_view)
        measured = host.measure_budget("endpoint", "scope", "boundary", changed_request)
        expected_new = host.measure_budget("endpoint", "other", "boundary",
                                           replace(changed_request, messages=tuple(changed_view)))
        assert measured.estimate == expected_new.estimate and measured.estimate > receipt.estimate
        again = host.measure_budget("endpoint", "scope", "boundary", request)
        assert again.estimate == receipt.estimate  # old pin remains exact
        assert host.shutdown()
    finally:
        host.close()
    changed = replace(turn, revision=2, messages=(replace(user, parts=(ArtifactRefPartIR("artifact"),)),))
    store.replace(changed)
    assert store.native_active_projection(changed) is None
    assert selected.projected_right() == reference[:-1]


def test_native_tool_result_publication_and_rollback_match_portable(native_module, table_factory, monkeypatch):
    from uuid import UUID
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.shared.tool_protocol import EffectOutcome, ToolCallIR, ToolResultIR
    from pal.shared.result_snapshot import ResultSnapshotRef

    if not getattr(native_module, "HISTORY_TOOL_MUTATION_ENABLED", False):
        pytest.skip("native tool result mutation required")
    direct = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    portable = MemoryService()
    base = L1TurnIR.begin("t", user_text="fixed", metadata={"conversation_tracking": True})
    for service in (direct, portable):
        service.history.append(base)
        service.history.stream_assistant("t", LLMMessageIR(MessageRole.ASSISTANT, (
            ToolCallIR("a", "call_tool", {"name": "inspect"}), ToolCallIR("b", "read", {}),
        ), message_id="response"))
    prev = portable.active_l1_turn("t")
    assert direct.active_l1_turn("t") == prev
    monkeypatch.setattr("pal.memory.service.utc_now", lambda: "stamp")
    identity = UUID("10000000-0000-4000-8000-000000000000")
    monkeypatch.setattr("pal.llm.ir.uuid4", lambda: identity)
    monkeypatch.setattr("pal.memory.native_turn_storage.uuid4", lambda: identity)
    ref = ResultSnapshotRef("ref", "/opaque/path", "digest", 42, "a", "full")
    result = ToolResultIR("a", "call_tool", "body\n\x00 报价😀", structured={"current": [1, True, 2**64-1], "空": {}}, snapshot_refs=(ref,),
                          context_delivery={"kind": "example", "empty": [], "fraction": 0.25}, replay_result_ref="replay", effect=EffectOutcome.APPLIED)
    def forbidden(*args, **kwargs):
        raise AssertionError("native tool write read or encoded the full L1 record")
    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "get", forbidden)
        patch.setattr(NativeTurnTable, "prepare", forbidden)
        if getattr(native_module, "HISTORY_TYPED_TOOL_RESULT_ENABLED", False):
            patch.setattr("pal.memory.native_turn_storage.part_to_payload", forbidden)
            patch.setattr("pal.memory.native_turn_storage.part_from_payload", forbidden)
        publication = direct.publish_native_l1_tool_result("t", result, rollback=True)
        assert publication is not None and publication.rollback is not None
        assert direct.has_successful_tool("inspect")
        with pytest.raises(NativeTurnTableError) as duplicate:
            direct.publish_native_l1_tool_result("t", result, rollback=False)
        assert duplicate.value.code is TableCode.SCHEMA
    expected = portable.append_l1_tool_result("t", result)
    assert direct.active_l1_turn("t") == expected
    assert not direct.history.has_open_round("t")
    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "get", forbidden)
        patch.setattr(NativeTurnTable, "prepare", forbidden)
        direct.rollback_native_l1_tool_result(publication)
        assert not direct.has_successful_tool("inspect")
        with pytest.raises(NativeTurnTableError) as stale:
            direct.rollback_native_l1_tool_result(publication)
        assert stale.value.code is TableCode.STALE
    portable.rollback_l1_tool_result("t", previous=prev, call_id="a")
    assert direct.active_l1_turn("t") == portable.active_l1_turn("t") == prev
    assert not direct.history.has_open_round("t")
    repeated = direct.publish_native_l1_tool_result("t", result, rollback=True)
    assert repeated is not None
    monkeypatch.setattr("pal.memory.native_turn_storage.uuid4", lambda: UUID("20000000-0000-4000-8000-000000000000"))
    assert direct.publish_native_l1_tool_result("t", ToolResultIR("b", "read", "next"), rollback=False) is not None
    with pytest.raises(NativeTurnTableError) as stale:
        direct.rollback_native_l1_tool_result(repeated)
    assert stale.value.code is TableCode.STALE
    assert not direct.active_l1_turn("t").pending_call_ids


def test_typed_tool_result_wire_matches_legacy_and_rejects_without_publication(native_module, table_factory, monkeypatch):
    from uuid import UUID
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.shared.result_snapshot import ResultSnapshotRef
    from pal.shared.tool_protocol import EffectOutcome, ToolCallIR, ToolResultIR, ToolSuccessHint

    if not getattr(native_module, "HISTORY_TYPED_TOOL_RESULT_ENABLED", False):
        pytest.skip("typed authored tool result boundary required")
    stores = [L1TurnStore(table_factory=table_factory) for _ in range(2)]
    stores[0]._records._typed_tool_result = False  # compare identical native owner, legacy input
    call = ToolCallIR("c", "call_tool", {"name": "probe"})
    base = L1TurnIR.begin("t", user_text="fixed", metadata={"conversation_tracking": True})
    assistant = LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id="a")
    for store in stores:
        store.append(base)
        store.stream_assistant("t", assistant)
    initial = stores[0].get("t")
    assert stores[1].get("t") == initial
    monkeypatch.setattr("pal.memory.native_turn_storage.uuid4", lambda: UUID("10000000-0000-4000-8000-000000000000"))
    valid = ToolResultIR("c", "call_tool", "quoted: \"\\\x00\x7f\n 继续😀", structured={"z": [], "a": {"n": -2**63, "u": 2**64-1}},
                         context_delivery={"kind": "event", "items": [False, None, 1.25]}, replay_result_ref="opaque",
                         snapshot_refs=(ResultSnapshotRef("ref", "/路径", "hash", 2**64-1, "c", "full"),))
    cases = (
        replace(valid, status=""), replace(valid, ok=1), replace(valid, ok=None),
        replace(valid, content="\ud800"), replace(valid, content="\ud83d\ude00"),
        replace(valid, structured={1: "non-string key"}), replace(valid, structured={"x": frozenset({1})}),
        replace(valid, structured={"n": 2**64}), replace(valid, structured={"n": float("nan")}),
        replace(valid, snapshot_refs=(replace(valid.snapshot_refs[0], size_bytes=-1),)),
        replace(valid, snapshot_refs=(replace(valid.snapshot_refs[0], size_bytes=1.0),)),
        replace(valid, snapshot_refs=(replace(valid.snapshot_refs[0], size_bytes=True),)),
    )
    for invalid in cases:
        errors = []
        for store in stores:
            with pytest.raises((L1TurnProtocolError, ValueError)) as rejected:
                store._records.prepare_tool_result("t", invalid, "stamp", rollback=True, references=False)
            errors.append((type(rejected.value), getattr(rejected.value, "code", None)))
            assert store.get("t") is initial or store.get("t") == initial
            assert not store.has_successful_tool("probe")
        assert errors[0] == errors[1]
    # The ordinary result contains no open values at all. No JSON serialization
    # should occur anywhere in its native preparation or publication.
    target = stores[1]
    scalar_result = ToolResultIR("c", "call_tool", "routine success")
    def no_json(*args, **kwargs):
        pytest.fail("fixed tool result crossed a JSON envelope")
    with monkeypatch.context() as patch:
        patch.setattr("pal.memory.native_turn_storage.json.dumps", no_json)
        patch.setattr("pal.memory.native_turn_storage.json.loads", no_json)
        scalar = target.publish_native_tool_result("t", scalar_result, "stamp", rollback=True)
    assert scalar is not None
    assert target.get("t").messages[-1].parts[0] == scalar_result
    target.rollback_native_tool_result(scalar)
    assert target.get("t") == initial

    # A successful result with each explicit local effect (including None)
    # preserves the exact metadata, snapshots, guidance and rollback proof.
    hint = ToolSuccessHint("probe", '[{"name":"next"}]')
    for effect in (None, *EffectOutcome):
        result = replace(valid, effect=effect)
        publications = [store.publish_native_tool_result("t", result, "stamp", rollback=True, hint=hint) for store in stores]
        assert all(publication is not None and publication.rollback is not None for publication in publications)
        assert stores[0].get("t") == stores[1].get("t")
        actual = stores[1].get("t").messages[-1].parts[0]
        assert actual == replace(result, content=result.content + '\n\nTool result metadata: {"next_tool_hints":' + hint.body + '}')
        for store, publication in zip(stores, publications):
            store.rollback_native_tool_result(publication)
            assert store.get("t") == initial and not store.has_successful_tool("probe")


def test_native_tool_reference_validation_is_detached_and_legacy_observers_are_explicit(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

    if not getattr(native_module, "HISTORY_TOOL_MUTATION_ENABLED", False):
        pytest.skip("native tool result mutation required")
    store = L1TurnStore(table_factory=table_factory)
    store.begin("t", user_text="fixed")
    message = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("c", "probe"),), message_id="a")
    store.stream_assistant("t", message)
    before = store.get("t")
    result = ToolResultIR("c", "probe", "done")
    observed = []
    def legacy(old, new):
        observed.append((old, new))
    store.add_change_listener(legacy)
    assert store.publish_native_tool_result("t", result, "", rollback=True) is None
    assert not observed and store.get("t") is before
    store.remove_change_listener(legacy)

    def reject(turn_id, refs):
        assert turn_id == "t" and not refs
        raise ValueError("reference policy rejected")
    store.add_change_listener(legacy, validate_references=reject, changed_references=lambda *_: observed.append("effect"))
    with pytest.raises(ValueError, match="reference policy"):
        store.publish_native_tool_result("t", result, "", rollback=True)
    assert store.get("t") is before and not observed
    store.remove_change_listener(legacy)

    def mutate(turn_id, _refs):
        store.stream_assistant(turn_id, replace(message, metadata={"newer": True}))
    store.add_change_listener(legacy, validate_references=mutate, changed_references=lambda *_: observed.append("effect"))
    with pytest.raises(NativeTurnTableError) as exc:
        store.publish_native_tool_result("t", result, "", rollback=True)
    assert exc.value.code is TableCode.STALE
    assert store.get("t").messages[-1].metadata == {"newer": True}
    assert not observed and not store.has_successful_tool("probe")
    store.remove_change_listener(legacy)
    assert store.publish_native_tool_result("t", result, "", rollback=False) is not None


def test_native_context_mutations_preserve_exact_portable_revisions_and_noops(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.native_selection import NativeActiveTurn
    from pal.shared.tool_protocol import ToolCallIR

    if not getattr(native_module, "HISTORY_CONTEXT_MUTATION_ENABLED", False):
        pytest.skip("native context mutation required")
    direct = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    portable = MemoryService()
    base = L1TurnIR.begin("t", user_text="fixed", metadata={"conversation_tracking": True})
    for service in (direct, portable):
        service.history.append(base)
    monkeypatch.setattr("pal.memory.service.utc_now", lambda: "stamp")
    forbidden_calls = []
    def forbidden(*args, **kwargs):
        forbidden_calls.append(True)
        raise AssertionError("native context write used whole-turn compatibility")

    def write(method, *args, **kwargs):
        with monkeypatch.context() as patch:
            patch.setattr(NativeTurnTable, "get", forbidden)
            patch.setattr(NativeTurnTable, "prepare", forbidden)
            assert getattr(direct, method)(*args, **kwargs)

    user = LLMMessageIR(MessageRole.USER, (TextPartIR("interjection"),), message_id="user")
    write("publish_native_l1_user", "t", user)
    expected = portable.append_l1_user("t", user)
    assert direct.active_l1_turn("t") == expected
    pin = direct.active_l1_record("t")
    assert isinstance(pin, NativeActiveTurn) and pin.last_role == MessageRole.USER
    write("publish_native_l1_user", "t", user)
    assert portable.append_l1_user("t", user) is expected
    assert direct.active_l1_record("t") is pin
    context = LLMMessageIR(MessageRole.USER, (TextPartIR("tool context"),), message_id="ctx")
    context2 = replace(context, message_id="ctx2")
    batch = (context, context, context2)
    coverage = {"states": {"key": {"revision": 1, "message_id": "ctx"}}}
    write("publish_native_l1_user_contexts", "t", batch, coverage_namespace="extension",
          coverage=coverage, expected_revision=expected.revision)
    expected = portable.append_l1_user_contexts("t", batch, coverage_namespace="extension",
                                              coverage=coverage, expected_revision=expected.revision)
    assert direct.active_l1_turn("t") == expected and expected.revision == 4
    after_batch = direct.active_l1_record("t")
    write("publish_native_l1_user_contexts", "t", batch, coverage_namespace="extension",
          coverage=coverage, expected_revision=expected.revision)
    assert direct.active_l1_record("t") is after_batch
    assert portable.append_l1_user_contexts("t", batch, coverage_namespace="extension", coverage=coverage) is expected
    prompt = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("directive"),), message_id="prompt",
                          semantic_kind="pal_prompt_context")
    state = {"version": 1, "sources": {}, "excluded": []}
    write("publish_native_l1_prompt_contexts", "t", (prompt,), state, expected_revision=expected.revision)
    expected = portable.append_l1_prompt_contexts("t", (prompt,), state, expected_revision=expected.revision)
    assert direct.active_l1_turn("t") == expected and expected.revision == 5
    write("publish_native_l1_prompt_contexts", "t", (prompt,), state, expected_revision=5)
    assert direct.active_l1_record("t").revision == 5
    with pytest.raises(L1TurnProtocolError, match="lossless canonical"):
        direct.publish_native_l1_prompt_contexts("t", (), {"bad": {1, 2}}, expected_revision=5)
    with pytest.raises(NativeTurnTableError) as stale:
        direct.publish_native_l1_user_contexts("t", (), expected_revision=4)
    assert stale.value.code is TableCode.STALE
    with pytest.raises(L1TurnProtocolError):
        direct.publish_native_l1_user_contexts("t", (replace(context, message_id="unpublished"),
                                                  replace(context, parts=(TextPartIR("conflict"),))))
    assert direct.active_l1_turn("t") == expected
    # An unchanged prompt context is permitted with a pending call; changes
    # cannot split the accepted tool batch. Neither refusal publishes.
    message = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("c", "probe"),), message_id="assistant")
    for service in (direct, portable):
        service.history.stream_assistant("t", message)
    pending = portable.active_l1_turn("t")
    write("publish_native_l1_prompt_contexts", "t", (prompt,), state, expected_revision=pending.revision)
    with pytest.raises(L1TurnProtocolError, match="closed tool batch"):
        direct.publish_native_l1_prompt_contexts("t", (replace(prompt, message_id="new"),), state,
                                                expected_revision=pending.revision)
    with pytest.raises(L1TurnProtocolError, match="closed tool batch"):
        direct.publish_native_l1_user_contexts("t", (), coverage_namespace="extension", coverage=coverage)
    assert direct.active_l1_turn("t") == pending
    assert not forbidden_calls
    assert pin.materialize().revision == 1  # old detached record survives every new publication


def test_native_active_record_facts_and_targeted_context_reads(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.native_selection import NativeActiveTurn
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

    if not getattr(native_module, "HISTORY_ACTIVE_RECORD_ENABLED", False):
        pytest.skip("native active record required")
    native = L1TurnStore(table_factory=table_factory)
    portable = L1TurnStore()
    base = L1TurnIR.begin("t", user_text="fixed")
    body = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("hidden"),), message_id="hidden",
                        semantic_kind="pal_prompt_context")
    assistant = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("c", "probe"),), message_id="call")
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("c", "probe", "result"),), message_id="result")
    turn = replace(base, messages=(*base.messages, body, assistant, result), revision=4, metadata={
        "prompt_context_state": {"excluded": ["hidden"]},
        "observation_coverage": {"ext": {"states": {"key": {"revision": 1, "message_id": "result"}}}},
    })
    for store in (native, portable):
        store.append(turn)
    def forbidden(*args, **kwargs):
        raise AssertionError("active header or visibility read full native turn")
    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "get", forbidden)
        patch.setattr(NativeActiveTurn, "materialize", forbidden)
        view = native.active_record("t")
        assert isinstance(view, NativeActiveTurn)
        assert view.raw_ids == tuple(m.message_id for m in turn.messages)
        assert view.visible_ids == tuple(portable.context_view("t").turns["t"].messages)
        assert view.excludable == ("hidden",) and view.last_role == MessageRole.TOOL
        assert view.result_messages() == (result,)
        assert view.evidence_messages(frozenset({"probe"}), "checklist") == (assistant, result)
        actual = native.context_view("t")
        assert actual.state_proof("ext", "key", 1) == portable.context_view("t").state_proof("ext", "key", 1)
        assert actual.turns["t"].messages["result"] == result and not view.materialized
        assert native.context_view("t") is actual
    assert view.materialize() == turn


def test_native_prompt_context_planner_keeps_active_checklist_evidence_on_owner(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.native_selection import NativeActiveTurn
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

    if not getattr(native_module, "HISTORY_PROMPT_PLAN_ENABLED", False):
        pytest.skip("native prompt plan required")
    direct = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    portable = MemoryService()
    base = L1TurnIR.begin("t", user_text="fixed")
    call = ToolCallIR("c", "upsert_checklist", {"plan": [{"step": "a"}, {"step": "b", "status": "completed"}]})
    result = ToolResultIR("c", "upsert_checklist", json.dumps({
        "active": True, "total": 2, "done": 1,
        "echo": {"tag": "checklist", "markdown": "- a", "payload": {"active": True}},
    }))
    turn = replace(base, messages=(*base.messages,
        LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id="call"),
        LLMMessageIR(MessageRole.TOOL, (result,), message_id="result")), revision=2)
    for service in (direct, portable):
        service.history.append(turn)
    stable = [LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("stable"),), message_id="stable")]
    checklist_candidate = {"key": "checklist", "role": "user", "content": "Checklist:\n- a", "coverage_kind": "checklist"}
    from pal.memory import prompt_context
    def forbidden(*args, **kwargs):
        raise AssertionError("prompt context plan crossed native history ownership")
    for boundary, value, checklist in (
        ("a", "first", {"active": True, "remaining": ["a"]}),
        ("a", "first", {"active": True, "remaining": ["a"]}),
        ("a", "changed", {"active": True, "remaining": ["a", "c"]}),
        ("b", "changed", {"active": False, "remaining": []}),
        ("b", None, None),
    ):
        candidates = [] if value is None else [{"key": "route", "role": "developer", "content": value}, checklist_candidate]
        frozen, expected = portable.prepare_l1_prompt_context_record("t", stable, candidates, boundary=boundary, checklist=checklist)
        with monkeypatch.context() as patch:
            patch.setattr(NativeTurnTable, "get", forbidden)
            patch.setattr(NativeTurnTable, "prepare", forbidden)
            patch.setattr(NativeActiveTurn, "materialize", forbidden)
            patch.setattr(NativeActiveTurn, "message_at", forbidden)
            patch.setattr(prompt_context, "prepare_context", forbidden)
            actual_frozen, record = direct.prepare_l1_prompt_context_record("t", stable, candidates, boundary=boundary, checklist=checklist)
            assert actual_frozen == frozen and isinstance(record, NativeActiveTurn) and not record.materialized
            assert record.metadata == expected.metadata and record.revision == expected.revision
        assert direct.active_l1_turn("t") == expected


def test_native_prompt_plan_parity_revisions_events_recovery_and_titles(native_module, table_factory, monkeypatch):
    from pal.llm.ir import ArtifactRefPartIR, InstructionScopeIR, LLMMessageIR, MessageRole, TextPartIR
    from pal.llm.serde import message_to_payload
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory import prompt_context

    if not getattr(native_module, "HISTORY_PROMPT_PLAN_ENABLED", False):
        pytest.skip("native prompt plan required")
    base = L1TurnIR.begin("plan", user_text="fixed")
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,), table_factory=table_factory)))
    portable = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,))))
    stable = [LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("stable"),), message_id="stable")]

    def state(key, content, **extra):
        return {"key": key, "role": "developer", "content": content, "title": '　共用 <&"\'　', **extra}
    def event(identity, content="event"):
        return {"key": "event", "kind": "event", "event_id": identity, "role": "user", "content": content}
    image = state("image", "unused", role="user", parts=[
        {"type": "image_url", "image_url": {"url": "data:image/png;base64,AA=="}, "media_type": " image/png "},
        {"type": "input_text", "text": "中文"}, {"type": "text", "text": ""}])
    artifact = state("artifact", "", role="user", ir_message=message_to_payload(LLMMessageIR(
        MessageRole.USER, (ArtifactRefPartIR("artifact"),), message_id="authored")))
    scoped = state("scoped", "", ir_message=message_to_payload(LLMMessageIR(
        MessageRole.DEVELOPER, (TextPartIR("scope"),), message_id="scoped",
        instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE)))
    items = [state("z", "A", source_revision=2), state("a", "B"), event("一"), image, artifact, scoped]
    def denied(*args, **kwargs):
        raise AssertionError("native plan delegated to portable state computation")
    def advance(items, boundary="old"):
        expected_frozen, expected = portable.prepare_l1_prompt_context_record("plan", stable, items, boundary=boundary)
        with monkeypatch.context() as patch:
            patch.setattr(prompt_context, "prepare_context", denied)
            actual_frozen, actual = native.prepare_l1_prompt_context_record("plan", stable, items, boundary=boundary)
        assert expected_frozen == actual_frozen
        assert actual.metadata == expected.metadata and actual.revision == expected.revision
        assert native.active_l1_turn("plan") == expected
        return expected
    first = advance(items)
    assert advance(items) == first
    sources = first.metadata["prompt_context_state"]["sources"]
    assert sources["z"]["title"] != sources["a"]["title"]
    assert "&lt;&amp;&quot;&#x27;" in first.messages[1].text
    changed = [state("z", "C", source_revision=3), event("一"), event("二"), image, artifact, scoped]
    second = advance(changed)
    assert second.metadata["prompt_context_state"]["sources"]["a"]["withdrawn"]
    # Explicit recovery preserves the same source revision but emits a fresh
    # message identity for uncovered state. Events never replay.
    lost = replace(second, messages=tuple(m for m in second.messages
        if m.metadata.get("context_key") not in {"z", "event"}))
    for service in (native, portable):
        current = service.active_l1_turn("plan")
        assert current == second
        service.history.restore_turn(lost, expected=current)
    recovered = advance(changed)
    assert recovered.messages[-1].metadata["context_action"] == "restore"
    assert recovered.messages[-1].metadata["source_revision"] == 3
    rebuilt = advance(changed, "new")
    assert "excluded" in rebuilt.metadata["prompt_context_state"]
    assert advance(changed, "new") == rebuilt

    bad = (
        ([state("z", "X", source_revision=3)], "source revision does not advance"),
        ([state("z", "C", source_revision=3), state("z", "C", source_revision=3)], "duplicate prompt context"),
        ([event("一", "different")], "event identity reused"),
        ([{"key": "z", "kind": "event", "event_id": "new", "content": "x"}], "cannot change from state to event"),
    )
    for candidates, diagnostic in bad:
        for service in (native, portable):
            with pytest.raises(ValueError, match=diagnostic):
                service.prepare_l1_prompt_context_record("plan", stable, candidates, boundary="new")
            assert service.active_l1_turn("plan") == rebuilt


def test_native_prompt_plan_uses_settled_pins_and_exact_checklist_lifecycle(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.native_selection import NativeActiveTurn, NativeSelectedTurn, NativeSettledHistory
    from pal.memory.turn_ir import L1TurnState
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
    from pal.memory import prompt_context

    if not getattr(native_module, "HISTORY_PROMPT_PLAN_ENABLED", False):
        pytest.skip("native prompt plan required")
    call = ToolCallIR("upsert", "op_checklist_upsert", {"plan": [
        {"step": "　α　"}, {"step": "β"}, {"step": "done", "status": "completed"}]})
    result = ToolResultIR("upsert", call.name, 'output: {"active": true, "total": 3, "done": 1}\ntrailing')
    closed = L1TurnIR("previous", (
        LLMMessageIR(MessageRole.USER, (TextPartIR("unrelated"),), message_id="u"),
        LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id="c"),
        LLMMessageIR(MessageRole.TOOL, (result,), message_id="r")), L1TurnState.SETTLED, 3)
    base = L1TurnIR.begin("current", user_text="continue")
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((closed, base), table_factory=table_factory)))
    portable = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((closed, base))))
    selected = native.history.select_native_history("")
    assert isinstance(selected, NativeSettledHistory) and selected.records
    def denied(*args, **kwargs):
        raise AssertionError("native checklist read through Python")
    for active, remaining in ((True, ["α", "β"]), (True, ["α", "β"]), (True, ["β"]), (False, []), (False, [])):
        checklist = {"active": active, "remaining": remaining}
        _, expected = portable.prepare_l1_prompt_context_record("current", [], [], boundary="a",
            checklist=checklist, settled_turns=(closed,))
        with monkeypatch.context() as patch:
            patch.setattr(prompt_context, "prepare_context", denied)
            patch.setattr(NativeSelectedTurn, "materialize", denied)
            patch.setattr(NativeSelectedTurn, "message_at", denied)
            patch.setattr(NativeActiveTurn, "message_at", denied)
            _, actual = native.prepare_l1_prompt_context_record("current", [], [], boundary="a",
                checklist=checklist, settled_turns=selected)
        assert actual.metadata == expected.metadata and actual.revision == expected.revision
        assert native.active_l1_turn("current") == expected
    assert not selected.records[0].materialized
    facts = [m for m in expected.messages if m.metadata.get("history_fact") == "checklist"]
    assert [m.text for m in facts] == ["Pal runtime: Checklist: 2 unfinished steps.",
        "Pal runtime: Checklist: 1 unfinished steps.\n- β", "Pal runtime: Checklist closed."]


def test_native_prompt_plan_publication_refusal_is_atomic(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.shared.tool_protocol import ToolCallIR
    from pal.memory import prompt_context
    if not getattr(native_module, "HISTORY_PROMPT_PLAN_ENABLED", False):
        pytest.skip("native prompt plan required")
    memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    memory.begin_l1_turn("t", user_text="work")
    candidate = {"key": "route", "content": "one"}
    _, initial = memory.prepare_l1_prompt_context("t", [], [candidate], boundary="")
    pending = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("call", "probe", {}),), message_id="call")
    memory.upsert_l1_assistant("t", pending)
    old = memory.active_l1_turn("t")
    def denied(*args, **kwargs):
        raise AssertionError("native refusal retried through portable planner")
    monkeypatch.setattr(prompt_context, "prepare_context", denied)
    # An unchanged plan can be observed while a batch is pending, but a
    # changed record cannot split it.
    _, same = memory.prepare_l1_prompt_context_record("t", [], [candidate], boundary="")
    assert same.revision == old.revision
    with pytest.raises(L1TurnProtocolError, match="closed tool batch"):
        memory.prepare_l1_prompt_context_record("t", [], [{**candidate, "content": "two"}], boundary="")
    assert memory.active_l1_turn("t") == old
    assert old.metadata == initial.metadata


def test_native_prompt_plan_settled_cache_follows_exact_selection_identity(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
    if not getattr(native_module, "HISTORY_PROMPT_PLAN_ENABLED", False):
        pytest.skip("native prompt plan required")
    call = ToolCallIR("read", "read_checklist", {})
    result = ToolResultIR("read", call.name, '{"active":true,"plan":[{"step":"alpha"}]}')
    messages = (LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id="c"),
                LLMMessageIR(MessageRole.TOOL, (result,), message_id="r"))
    closed = L1TurnIR("closed", messages, L1TurnState.SETTLED, 2)
    base = L1TurnIR.begin("active", user_text="request")
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((closed, base), table_factory=table_factory)))
    portable = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((closed, base))))
    old = native.history.select_native_history("")
    assert old is not None
    checklist = {"active": True, "remaining": ["alpha"]}
    def advance(selection, portable_selection):
        _, expected = portable.prepare_l1_prompt_context_record("active", [], [], boundary="a",
            checklist=checklist, settled_turns=portable_selection)
        _, actual = native.prepare_l1_prompt_context_record("active", [], [], boundary="a",
            checklist=checklist, settled_turns=selection)
        assert actual.metadata == expected.metadata and actual.revision == expected.revision
        assert native.active_l1_turn("active") == expected
        return expected
    first = advance(old, (closed,))
    assert first.messages[-1].text == "Pal runtime: Checklist: 1 unfinished steps."
    assert advance(old, (closed,)) == first  # warm cache
    updated = replace(closed, revision=3, messages=(messages[0], replace(messages[1],
        parts=(replace(result, content="No active checklist."),))))
    for service in (native, portable):
        service.history.replace(updated)
    new = native.history.select_native_history("")
    assert new is not None and new is not old
    assert advance(old, (closed,)) == first  # the detached old proof still has its old facts
    changed = advance(new, (updated,))
    assert changed.messages[-1].text == "Pal runtime: Checklist: 1 unfinished steps.\n- alpha"
    assert changed.revision == first.revision + 1
    assert advance(new, (updated,)) == changed


def test_native_prompt_plan_randomized_portable_state_sequences(native_module, table_factory):
    import random
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.service import InMemoryL1Store, MemoryService
    if not getattr(native_module, "HISTORY_PROMPT_PLAN_ENABLED", False):
        pytest.skip("native prompt plan required")
    randomizer = random.Random(81762)
    base = L1TurnIR.begin("fuzz", user_text="work")
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,), table_factory=table_factory)))
    portable = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,))))
    stable = [LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("baseline"),), message_id="stable")]
    contents = ("", "a", "中文", "a\nb", "<&" + chr(39) + chr(34))
    values = {}
    events = {}
    boundary = "start"
    for i in range(120):
        if randomizer.randrange(7) == 0:
            boundary = f"epoch-{i}"
        key = randomizer.choice(("a", "b", "z", "instruction:p:persona:t", "instruction:p:guide:g"))
        if randomizer.randrange(4) == 0:
            values.pop(key, None)
        else:
            values[key] = {"key": key, "content": randomizer.choice(contents),
                           "role": "developer" if key.startswith("instruction:") else randomizer.choice(("user", "developer")),
                           "instruction": key.startswith("instruction:"), "title": randomizer.choice(("标题", "Shared", "　空格　", ""))}
        if randomizer.randrange(5) == 0:
            identity = f"event-{i}"
            events[identity] = {"key": "events", "kind": "event", "event_id": identity, "role": "user",
                                "content": randomizer.choice(contents)}
        candidates = [*values.values(), *events.values()]
        randomizer.shuffle(candidates)
        one, expected = portable.prepare_l1_prompt_context_record("fuzz", stable, candidates, boundary=boundary)
        two, actual = native.prepare_l1_prompt_context_record("fuzz", stable, candidates, boundary=boundary)
        assert one == two and expected.revision == actual.revision and expected.metadata == actual.metadata, i
        assert native.active_l1_turn("fuzz") == expected, i


def test_native_record_reply_and_discard_reuse_owned_batches(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, TextPartIR
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.native_selection import NativeActiveTurn
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
    if not getattr(native_module, "HISTORY_RECORD_ACTION_ENABLED", False):
        pytest.skip("native record actions required")
    base = L1TurnIR.begin("record", user_text="work", metadata={"conversation_tracking": True})
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,), table_factory=table_factory)))
    portable = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,))))
    def forbidden(*args, **kwargs):
        raise AssertionError("native record action used compatibility history payload")
    def run_native(action):
        with monkeypatch.context() as patch:
            patch.setattr(NativeTurnTable, "get", forbidden)
            patch.setattr(NativeTurnTable, "prepare", forbidden)
            patch.setattr(NativeActiveTurn, "materialize", forbidden)
            return action()
    assert run_native(lambda: native.has_active_l1_turn("record"))
    assert not run_native(lambda: native.has_active_l1_turn("missing"))
    assert run_native(lambda: native.contains_l1_message("record", base.messages[0].message_id))
    assert not run_native(lambda: native.contains_l1_message("record", "missing"))
    assert native.history.turn_identity_at(0) == "record" and native.history.turn_identity_at(1) is None
    for service in (native, portable):
        service.stream_l1_assistant("record", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("draft"),),
            message_id="draft", state=MessageState.IN_PROGRESS, metadata={"conversation_timestamp": "stamp"}))
    for text, stamp, partial in (("partial", "a", True), ("partial", "b", False), ("final", "c", False)):
        portable.record_conversation_reply("record", text, timestamp=stamp, partial=partial)
        run_native(lambda: native.record_conversation_reply("record", text, timestamp=stamp, partial=partial))
        assert native.active_l1_turn("record") == portable.active_l1_turn("record")
    assert len(native.active_l1_turn("record").metadata["conversation_replies"]) == 2
    assert run_native(lambda: native.publish_native_l1_discard("record", "missing", if_present=True))
    assert run_native(lambda: native.publish_native_l1_discard("missing", "draft", if_present=True))
    with pytest.raises(L1TurnProtocolError, match="exactly one"):
        run_native(lambda: native.publish_native_l1_discard("record", "missing"))
    portable.discard_l1_assistant("record", "draft")
    assert run_native(lambda: native.publish_native_l1_discard("record", "draft"))
    assert native.active_l1_turn("record") == portable.active_l1_turn("record")
    call = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("done", "probe", {}),), message_id="call")
    for service in (native, portable):
        service.upsert_l1_assistant("record", call)
    # Identical authored results, including ID and timestamp, for a consumed-call refusal.
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("done", "probe", "done"),), message_id="result")
    for service in (native, portable):
        old = service.active_l1_turn("record")
        service.history.replace(replace(old, messages=(*old.messages, result), revision=old.revision + 1))
    before = native.active_l1_turn("record")
    with pytest.raises(L1TurnProtocolError, match="consumed tool calls"):
        run_native(lambda: native.publish_native_l1_discard("record", "call"))
    assert native.active_l1_turn("record") == before


def test_native_settlement_and_callback_rollback_keep_exact_frozen_record(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, TextPartIR
    from pal.memory.contracts import L1CloseKind
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.native_selection import NativeActiveTurn
    from pal.memory.turn_storage import CloseRecord
    from pal.memory.turn_ir import L1TurnState
    if not getattr(native_module, "HISTORY_RECORD_ACTION_ENABLED", False):
        pytest.skip("native record actions required")
    base = L1TurnIR("t", (
        LLMMessageIR(MessageRole.USER, (TextPartIR("left user"),), message_id="u"),
        LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("frozen reply"),), message_id="left"),
        LLMMessageIR(MessageRole.USER, (TextPartIR("right"),), message_id="r"),
        LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("partial"),), message_id="draft", state=MessageState.INCOMPLETE),
    ), revision=7)
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,), table_factory=table_factory)))
    portable = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,))))
    def forbidden(*args, **kwargs):
        raise AssertionError("native close materialized Python history")
    def fail():
        raise RuntimeError("retirement failed")
    old = native.active_l1_record("t")
    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "get", forbidden)
        patch.setattr(NativeTurnTable, "prepare", forbidden)
        patch.setattr(NativeActiveTurn, "materialize", forbidden)
        with pytest.raises(RuntimeError, match="retirement failed"):
            native.publish_native_l1_close("t", L1CloseKind.SETTLE, after_commit=fail)
        assert native.has_active_l1_turn("t")
    assert native.active_l1_turn("t") == base
    # Direct owner-issued closure proof has exact predecessor authority and
    # cannot restore after a different publication.
    planned = native.history.publish_native_record_action("t", CloseRecord(L1CloseKind.SETTLE, keep_prefix=2, capture_rollback=True))
    assert planned is not None and planned.changed and planned.rollback is not None
    closed = native.history.get("t")
    assert closed == base.settle(keep_prefix=2) and closed.state is L1TurnState.SETTLED
    assert not native.has_active_l1_turn("t") and native.contains_l1_message("t", "left")
    replacement = replace(closed, metadata={"changed": True}, revision=closed.revision + 1)
    native.history.replace(replacement)
    with pytest.raises(L1TurnProtocolError, match="closure rollback"):
        native.history.rollback_native_record(planned)
    assert native.history.get("t") == replacement
    assert old.materialize() == base
    assert portable.settle_l1_turn("t") == base.settle()


@pytest.mark.parametrize("shape", ["openai_completion", "openai_response", "anthropic_messages", "gemini_interactions"])
@pytest.mark.parametrize("kind", ["interrupt", "abort"])
def test_native_incomplete_closure_delegates_shape_repair_and_filters_committed_context(
        native_module, table_factory, monkeypatch, shape, kind):
    from pal.llm.ir import LLMMessageIR, MessageRole, ReasoningPartIR, ReplayEnvelope, TextPartIR, WireShape
    from pal.memory.contracts import L1CloseKind
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.native_selection import NativeActiveTurn
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
    from pal.llm import replay_acceptance
    if not getattr(native_module, "HISTORY_REPLAY_REPAIR_ENABLED", False):
        pytest.skip("shape replay repair images required")
    ids = ("done", "pending")
    if shape == "openai_completion":
        payload = {"message": {"role": "assistant", "content": "partial", "reasoning_content": "thought",
            "tool_calls": [{"id": call, "type": "function", "function": {"name": "probe", "arguments": "{}"}} for call in ids]}}
    elif shape == "openai_response":
        payload = {"output": [{"type": "reasoning", "id": "reason", "encrypted_content": "opaque"}] +
            [{"type": "function_call", "call_id": call, "name": "probe", "arguments": "{}"} for call in ids]}
    elif shape == "anthropic_messages":
        payload = {"content": [{"type": "thinking", "thinking": "thought", "signature": "signed"}] +
            [{"type": "tool_use", "id": call, "name": "probe", "input": {}} for call in ids]}
    else:
        payload = {"steps": [{"type": "thought", "id": "reason"}] +
            [{"type": "function_call", "id": call, "name": "probe", "arguments": {}} for call in ids]}
    if kind == "abort" and shape == "openai_completion":
        payload = {"messages": [payload["message"]]}
    replay = ReplayEnvelope(WireShape(shape), "endpoint", "model", payload,
        source_payload={"previous_repair": True} if kind == "abort" else None)
    assistant = LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("thought"), TextPartIR("partial"),
        *(ToolCallIR(call, "probe", {}) for call in ids)), message_id="assistant", replay=replay, semantic_kind="assistant_tool_call")
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("done", "probe", "result"),), message_id="result")
    base = L1TurnIR("t", (LLMMessageIR(MessageRole.USER, (TextPartIR("work"),), message_id="u"), assistant, result), revision=5)
    context = tuple(LLMMessageIR(MessageRole.USER, (TextPartIR(call),), message_id=f"tool-context:{call}:0",
        semantic_kind="runtime_context_skill", metadata={"source_tool_call_id": call}) for call in ids)
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,), table_factory=table_factory)))
    portable = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,))))
    if kind == "interrupt":
        expected = portable.interrupt_l1_turn("t", reason="stop", context_messages=context[:1])
        close = L1CloseKind.INTERRUPT
    else:
        expected = portable.abort_l1_turn("t", reason="stop", context_messages=context[:1])
        close = L1CloseKind.ABORT
    def forbidden(*args, **kwargs):
        raise AssertionError("native close routed replay or history through Python")
    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "get", forbidden)
        patch.setattr(NativeTurnTable, "prepare", forbidden)
        patch.setattr(NativeActiveTurn, "materialize", forbidden)
        patch.setattr(replay_acceptance, "repair_replay_calls", forbidden)
        assert native.publish_native_l1_close("t", close, reason="stop",
            context_messages=context, filter_committed=True)
        assert not native.has_active_l1_turn("t")
    actual = native.history.get("t")
    assert actual == expected and actual.revision == 7
    assert actual.messages[1].replay.source_payload == (replay.source_payload if replay.source_payload is not None else replay.payload)
    assert [part.call_id for part in actual.messages[1].tool_calls] == ["done"]
    assert actual.messages[-1] == context[0]


def test_native_incomplete_closure_retains_drafts_and_refuses_unavailable_repair(native_module, table_factory, tmp_path):
    from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, ReplayEnvelope, TextPartIR, WireShape
    from pal.llm.serde import message_to_payload
    from pal.memory.contracts import L1CloseKind
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.shared.tool_protocol import ToolCallIR
    if not getattr(native_module, "HISTORY_REPLAY_REPAIR_ENABLED", False):
        pytest.skip("shape replay repair images required")
    draft = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("unaccepted"), ToolCallIR("pending", "probe", {})),
        message_id="draft", state=MessageState.IN_PROGRESS,
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "e", "m", {"output": []}))
    base = L1TurnIR("t", (LLMMessageIR(MessageRole.USER, (TextPartIR("work"),), message_id="u"), draft), revision=3)
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,), table_factory=table_factory)))
    assert native.publish_native_l1_close("t", L1CloseKind.INTERRUPT, reason="cancel")
    actual = native.history.get("t")
    assert actual == base.interrupt(reason="cancel")
    assert actual.metadata["discarded_assistant_drafts"][0]["message_id"] == message_to_payload(draft)["message_id"]
    # An admitted native mutation must not silently run the portable replay
    # repair when the selected shape image is missing.
    accepted = replace(draft, state=MessageState.COMPLETE)
    next_base = L1TurnIR("next", (base.messages[0], accepted), revision=1)
    native.history.append(next_base)
    native.history._records._replay_repair_root = "/nonexistent/pal-replay-repair"
    with pytest.raises(L1TurnProtocolError, match="repair root unavailable"):
        native.publish_native_l1_close("next", L1CloseKind.ABORT)
    assert native.active_l1_turn("next") == next_base
    # A valid local image without the independent repair entry is an ABI
    # refusal, not permission to use the portable shape switch.
    import shutil
    from pathlib import Path
    source = next(Path(native_module.__file__).parent.glob("libpal_native_ir.*"))
    shutil.copyfile(source, tmp_path / "pal_model_openai_response.so")
    native.history._records._replay_repair_root = str(tmp_path)
    with pytest.raises(L1TurnProtocolError, match="repair entry unavailable"):
        native.publish_native_l1_close("next", L1CloseKind.ABORT)
    assert native.active_l1_turn("next") == next_base


def test_native_generated_closure_preserves_tool_protocol_and_uuid(native_module, table_factory):
    from uuid import UUID
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.memory.contracts import L1CloseKind
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
    if not getattr(native_module, "HISTORY_RECORD_ACTION_ENABLED", False):
        pytest.skip("native record actions required")
    base = L1TurnIR("t", (LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("c", "probe", {}),), message_id="a"),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR("c", "probe", "ok"),), message_id="r")), revision=1)
    memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,), table_factory=table_factory)))
    assert memory.publish_native_l1_close("t", L1CloseKind.SETTLE)
    actual = memory.history.get("t")
    expected = base.settle()
    assert UUID(actual.messages[-1].message_id).version == 4
    assert replace(actual.messages[-1], message_id=expected.messages[-1].message_id) == expected.messages[-1]
    assert actual.messages[:-1] == expected.messages[:-1]
    # The owner-generated closure must be a native retained-history source,
    # not an unported provider feature on the very next turn.
    batch = memory.history.native_projection_batch(actual)
    assert batch is not None and batch.facts is not None
    assert batch.message_ids == tuple(message.message_id for message in actual.messages)
    assert memory.history.get("t").messages[-1].metadata == {"pal_authored": True}


@pytest.mark.parametrize("tracking", [False, True])
@pytest.mark.parametrize("count", [1, 2])
def test_native_interjection_matches_portable_identity_parts_and_retry(native_module, table_factory, tracking, count):
    from tests.legacy_host.interjection import prepare_interjection_batch
    from pal.llm.ir import ArtifactRefPartIR, LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.contracts import InterjectionRejectedError
    from pal.memory.persistence.contracts import RESIDENT_HISTORY
    from pal.memory.turn_storage import InterjectionAppend

    if not getattr(native_module, "HISTORY_INTERJECTION_ENABLED", False):
        pytest.skip("native interjection required")
    store = L1TurnStore(table_factory=table_factory)
    store.begin("t", user_text="fixed", metadata={"conversation_tracking": True})
    members = (
        (LLMMessageIR(MessageRole.USER, (TextPartIR("first\0中"),),
                      message_id='quote"\\\x7f🙂', metadata={"nested": [1, False]}), "source-a"),
        (LLMMessageIR(MessageRole.USER, (TextPartIR("two"), ArtifactRefPartIR("article"), TextPartIR("three")),
                      message_id="line\nb"), "source-b"),
    )[:count]
    context = SimpleNamespace(port_registry={RESIDENT_HISTORY.name: True} if tracking else {})
    envelopes = tuple(SimpleNamespace(event=SimpleNamespace(payload=msg, created_at=stamp)) for msg, stamp in members)
    _, expected = prepare_interjection_batch(context, envelopes)
    expected = replace(expected, metadata={**dict(expected.metadata), "conversation_origin": "user",
                                          "conversation_timestamp": expected.metadata.get("conversation_timestamp", "original")})

    request = InterjectionAppend(members, tracking, "original")
    assert store.publish_native_context("t", request)
    initial = store.get("t")
    assert initial.messages[-1] == expected
    assert store.publish_native_context("t", replace(request, timestamp="later"))
    assert store.get("t") is initial
    conflict = ((replace(members[0][0], parts=(TextPartIR("different"),)), members[0][1]), *members[1:])
    with pytest.raises(InterjectionRejectedError, match="different content"):
        store.publish_native_context("t", replace(request, members=conflict))
    assert store.get("t") is initial


def test_native_interjection_publication_tracks_observer_failure(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.contracts import InterjectionPublishedError
    from pal.memory.turn_storage import InterjectionAppend

    if not getattr(native_module, "HISTORY_INTERJECTION_ENABLED", False):
        pytest.skip("native interjection required")
    store = L1TurnStore(table_factory=table_factory)
    base = store.begin("t", user_text="opening")
    msg = LLMMessageIR(MessageRole.USER, (TextPartIR("next"),), message_id="next")
    request = InterjectionAppend(((msg, "received"),), False, "append")
    def reject(*_):
        raise ValueError("hook refused")
    def accept(*_):
        pass
    store.add_change_listener(accept, validate_references=reject, changed_references=accept)
    with pytest.raises(ValueError, match="hook refused"):
        store.publish_native_context("t", request)
    assert store.get("t") is base
    store.remove_change_listener(accept)
    store.add_change_listener(accept, validate_references=accept, changed_references=reject)
    with pytest.raises(InterjectionPublishedError) as error:
        store.publish_native_context("t", request)
    assert isinstance(error.value.__cause__, ValueError)
    assert store.publish_native_context("t", request)
    assert [m.message_id for m in store.get("t").messages].count("next") == 1


@pytest.mark.parametrize("shape", ["empty", "raw", "text", "rich"])
@pytest.mark.parametrize("tracking", [False, True])
def test_opening_native_matches_portable_and_reuses_active_turn(native_module, table_factory, monkeypatch, shape, tracking):
    from uuid import UUID
    from pal.llm.ir import ArtifactRefPartIR, LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.contracts import OpeningInput
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory import native_turn_storage

    if not getattr(native_module, "HISTORY_OPENING_ENABLED", False):
        pytest.skip("native opening required")
    raw = "text\0中文" if shape == "raw" else ""
    msg = None
    if shape in ("text", "rich"):
        parts = (TextPartIR("a\nb"),) if shape == "text" else (ArtifactRefPartIR("document"), TextPartIR("suffix"))
        msg = LLMMessageIR(MessageRole.USER, parts, message_id="stable", metadata={"nested": [1, False],
            "conversation_origin": "prior"}, semantic_kind="custom" if shape == "rich" else "")
    metadata = {"_pal_input_id": "input", "conversation_tracking": tracking}
    update = {"previous": "low", "selected": "high"} if shape != "empty" else None
    opening = OpeningInput(raw, msg, metadata, "clock" if tracking else None, update)
    portable = MemoryService()
    portable.admit_l1_turn("t", opening)
    expected = portable.active_l1_turn("t")
    if shape == "raw":
        monkeypatch.setattr(native_turn_storage, "uuid4", lambda: UUID(expected.messages[0].message_id))
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    with monkeypatch.context() as hot:
        hot.setattr(native_turn_storage, "_encode", lambda *_: pytest.fail("encoded an entire opening turn"))
        hot.setattr(native_turn_storage.NativeTurnTable, "get", lambda *_: pytest.fail("materialized a turn during admission"))
        if shape != "rich":
            hot.setattr(native_turn_storage, "_encode_message", lambda *_: pytest.fail("serialized a plain opening message"))
        native.admit_l1_turn("t", opening)
        hot.setattr(native_turn_storage, "_metadata_payload", lambda *_: pytest.fail("encoded retry metadata"))
        hot.setattr(native_turn_storage, "_encode_message", lambda *_: pytest.fail("encoded retry body"))
        native.admit_l1_turn("t", replace(opening, conversation_timestamp="later", metadata={"changed": True}))
    assert native.active_l1_turn("t") == expected
    native.settle_l1_turn("t")
    with pytest.raises(L1TurnProtocolError, match="already closed"):
        native.admit_l1_turn("t", opening)


def test_opening_native_refusal_abort_and_reference_hook_retry(native_module, table_factory):
    from pal.memory.contracts import OpeningInput

    if not getattr(native_module, "HISTORY_OPENING_ENABLED", False):
        pytest.skip("native opening required")
    store = L1TurnStore(table_factory=table_factory)
    request = OpeningInput("text", None, {}, None, None)
    observed = []
    def changed(key, facts):
        observed.append((key, facts.count))
    def reject(*_):
        raise ValueError("opening rejected")
    def listener(*_):
        pytest.fail("whole-turn listener used")
    store.add_change_listener(listener, validate_references=reject, changed_references=changed)
    with pytest.raises(ValueError, match="opening rejected"):
        store.publish_native_opening("t", request)
    assert store.get("t") is None and not observed
    store.remove_change_listener(listener)
    store.add_change_listener(listener, validate_references=lambda *_: None, changed_references=changed)
    assert store.publish_native_opening("t", request)
    assert store.publish_native_opening("t", request)
    assert observed == [("t", 0)]


def test_opening_tracking_follows_publication_on_observer_failure(native_module, table_factory):
    from pal.memory.contracts import OpeningInput, OpeningPublishedError
    from pal.memory.service import InMemoryL1Store, MemoryService

    if not getattr(native_module, "HISTORY_OPENING_ENABLED", False):
        pytest.skip("native opening required")
    store = L1TurnStore(table_factory=table_factory)
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    request = OpeningInput("source", None, {"conversation_tracking": True}, "stamp", None)
    def reject(*_):
        raise ValueError("observer refused")
    def accept(*_):
        pass
    store.add_change_listener(accept, validate_references=reject, changed_references=accept)
    with pytest.raises(ValueError, match="observer refused"):
        memory.admit_l1_turn("t", request)
    assert "t" not in memory._conversation_turns and store.get("t") is None
    store.remove_change_listener(accept)
    store.add_change_listener(accept, validate_references=accept, changed_references=reject)
    with pytest.raises(OpeningPublishedError) as published:
        memory.admit_l1_turn("t", request)
    assert isinstance(published.value.__cause__, ValueError)
    assert ("t" in memory._conversation_turns) is not store.conversation_stamps_owned
    assert store.get("t").metadata["conversation_tracking"] and store.get("t").revision == 0
    memory.admit_l1_turn("t", request)
    assert len(store.get("t").messages) == 1


@pytest.mark.parametrize("rich", [False, True])
@pytest.mark.parametrize("tracking", [False, True])
def test_registered_opening_matches_portable_without_reading_python_body(native_module, table_factory, rich, tracking):
    from pal.llm.ir import ArtifactRefPartIR, LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.contracts import OpeningInput, RegisteredOpeningBody
    from pal.memory.native_ingress import registered_interjection_member
    from pal.memory.service import InMemoryL1Store, MemoryService

    if not getattr(native_module, "HISTORY_REGISTERED_OPENING_ENABLED", False):
        pytest.skip("registered opening required")
    parts = (TextPartIR("字\0"), ArtifactRefPartIR("doc")) if rich else (TextPartIR("字\0"),)
    message = LLMMessageIR(MessageRole.USER, parts, message_id="ir-id", semantic_kind="authored", metadata={"key": [1]})
    portable = MemoryService()
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    opening = OpeningInput("", message, {"_pal_input_id": "turn"}, "stamp" if tracking else None, {"selected": "high"})
    portable.admit_l1_turn("turn", opening)
    wire = registered_interjection_member(message, "stamp", include_kind=True)
    pin, valid = native_module.pin_interjection_body("turn", wire)
    assert valid
    foreign, _ = native_module.pin_interjection_body("another", wire)
    def cold_read():
        pytest.fail("read a registered opening into Python")
    body = RegisteredOpeningBody(pin, message.semantic_kind, cold_read)
    request = replace(opening, user_message=None, registered_body=body)
    invalid = replace(request, registered_body=replace(body, handle=foreign))
    for replay in (False, True):
        with pytest.raises(NativeTurnTableError, match="different input") as fault:
            native.admit_l1_turn("turn", invalid)
        assert fault.value.code == TableCode.STALE
        if not replay:
            assert not native.has_active_l1_turn("turn")
        native.admit_l1_turn("turn", request)
        assert native.active_l1_turn("turn") == portable.active_l1_turn("turn")
    # The same prepared input also works with the portable publication owner.
    portable_read = replace(body, read=lambda: message)
    fallback = MemoryService()
    fallback.admit_l1_turn("turn", replace(request, registered_body=portable_read))
    assert fallback.active_l1_turn("turn") == portable.active_l1_turn("turn")


def test_effort_history_queries_follow_portable_order_aliases_and_visible_draft(native_module, table_factory, monkeypatch):
    from pal.llm.compaction import NATIVE_WINDOW_KEY
    from pal.llm.effort_updates import EFFORT_PIN, EFFORT_UPDATE
    from pal.llm.ir import LLMMessageIR, MessageRole, ReplayEnvelope, TextPartIR, WireShape
    from pal.memory.effort_pin import _has_retained_update, history_effort_pin
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState

    if not getattr(native_module, "HISTORY_EFFORT_ENABLED", False):
        pytest.skip("native effort reader required")
    route = {"model_id": "model", "wire_shape": "openai_response", "endpoint_id": "current", "route_origin": "origin",
             "capabilities": {"replay_endpoint_aliases": {"old": "origin", "foreign": "other"}}}
    alias = {**route, "endpoint_id": "old", "base": "low", "effective": "high", "epoch": ["inc", 4]}
    del alias["capabilities"]
    def seed(identity, marker):
        replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, "old", "model", {NATIVE_WINDOW_KEY: {EFFORT_PIN: marker}})
        return LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR(""),), message_id=identity, replay=replay)
    def user(identity, metadata):
        return LLMMessageIR(MessageRole.USER, (TextPartIR(identity),), message_id=identity, metadata=metadata)

    reference = MemoryService()
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    records = (L1TurnIR("old-turn", (user("original", {EFFORT_UPDATE: alias}),), L1TurnState.SETTLED,
                       metadata={EFFORT_PIN: {**alias, "effective": "low"}}),
               L1TurnIR("seed", (seed("first", {**alias, "effective": "low"}), seed("second", alias)), L1TurnState.SETTLED))
    def facts(memory, query):
        return (history_effort_pin(memory, query), _has_retained_update(memory, query, native=False),
                _has_retained_update(memory, query, native=True))
    def compare(query=route):
        expected = facts(reference, query)
        with monkeypatch.context() as hot:
            hot.setattr(NativeTurnTable, "get", lambda *_: pytest.fail("effort query materialized an L1 turn"))
            assert facts(native, query) == expected
        return expected
    for memory in (reference, native):
        memory.history.replace_all(records)
    assert compare() == ({**alias, "epoch": []}, True, True)
    assert compare({**route, "replay_compatible_bindings": []}) == (None, False, False)
    assert compare({**route, "replay_compatible_bindings": [("openai_response", "old", "model")]}) == compare()
    assert compare({**route, "route_origin": "different"}) == (None, False, False)
    assert compare({**route, "model_id": "different"}) == (None, False, False)
    for memory in (reference, native):
        memory.history.replace_all(records[1:])
    assert compare() == ({**alias, "epoch": []}, False, True)

    changed = {**alias, "endpoint_id": "current", "base": "off", "effective": "off"}
    live = L1TurnIR("live", (user("prompt", {}), seed("draft", changed)))
    for memory in (reference, native):
        memory.history.replace_all((live,))
    assert compare() == ({**changed, "epoch": []}, False, False)
    for memory in (reference, native):
        memory.history.stream_assistant("live", seed("draft", alias))
    assert compare() == ({**alias, "epoch": []}, False, True)
    for memory in (reference, native):
        memory.history.stream_assistant("live", replace(seed("draft", changed), replay=None, metadata={EFFORT_UPDATE: changed}))
    assert compare() == (None, True, True)
    for memory in (reference, native):
        memory.history.replace_all((replace(records[1], metadata={EFFORT_PIN: changed}),))
    assert compare() == (changed, False, True)
    for memory in (reference, native):
        memory.history.replace_all(())
    assert compare() == (None, False, False)


def test_native_effort_planning_survives_restore_and_compaction(native_module, table_factory, monkeypatch):
    from pal.memory.effort_pin import plan_effort_pin
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import InMemoryL1Store, MemoryService
    from tests.test_effort_updates import admit, compact, facts, OPENAI, settle

    if not getattr(native_module, "HISTORY_EFFORT_ENABLED", False):
        pytest.skip("native effort reader required")
    def fresh():
        return MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    native = fresh()
    admit(native, OPENAI, "first", "low")
    settle(native, "first")
    saved = MemoryRuntimeStatePort(native).snapshot_state()
    native, portable = fresh(), MemoryService()
    for memory in (native, portable):
        port = MemoryRuntimeStatePort(memory)
        port.install_prepared_state(port.prepare_restore_state(saved))
    route = {**facts(OPENAI), "thinking_levels": ["off", "low", "high"]}
    for desired in ("high", "off"):
        expected = plan_effort_pin(portable, route, desired)
        with monkeypatch.context() as hot:
            hot.setattr(NativeTurnTable, "get", lambda *_: pytest.fail("effort planning read a native record"))
            actual = plan_effort_pin(native, route, desired)
        assert actual == expected
        if desired == "high":
            assert actual[1]["effort"] == "high"
            for memory in (native, portable):
                compact(memory)
        else:
            assert actual[0]["base"] == actual[0]["effective"] == "off"


@pytest.mark.parametrize("prior,desired,supports", [
    ("none", "high", True), ("current", "high", True), ("current", "off", True),
    ("stale", "low", True), ("stale", "off", False), ("explicit", "off", True),
    ("window", "off", True), ("window", "high", True), ("retired", "low", True),
])
def test_native_opening_decides_effort_with_python_parity(native_module, table_factory, monkeypatch, prior, desired, supports):
    from pal.llm.compaction import NATIVE_WINDOW_KEY
    from pal.llm.effort_updates import EFFORT_PIN, EFFORT_UPDATE
    from pal.llm.ir import LLMMessageIR, MessageRole, ReplayEnvelope, TextPartIR, WireShape
    from pal.memory.contracts import OpeningInput
    from pal.memory.effort_pin import opening_effort_policy, plan_effort_pin
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState

    if not getattr(native_module, "HISTORY_EFFORT_ENABLED", False):
        pytest.skip("native effort planning required")
    memory = MemoryService()
    route = {"model_id": "model", "wire_shape": "openai_response", "endpoint_id": "changed", "route_origin": "origin",
             "capabilities": {"replay_endpoint_aliases": {"previous": "origin"}}, "thinking_levels": ["off", "low", "high"],
             "supports_effort_updates": supports}
    root = memory.history_root
    pin = {"model_id": "model", "wire_shape": "openai_response", "endpoint_id": "previous", "base": "low",
           "effective": "low" if prior == "current" else "high", "epoch": [root.incarnation, root.left_generation]}
    if prior != "current":
        pin["epoch"] = ["older-root", 9]
    if prior == "retired":
        pin["base"] = pin["effective"] = "retired"
    if prior != "none":
        archived = LLMMessageIR(MessageRole.USER, (TextPartIR("previous"),),
            metadata={EFFORT_UPDATE: pin} if prior == "explicit" else {})
        if prior == "window":
            replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, "previous", "model",
                {NATIVE_WINDOW_KEY: {"version": 1, "origin": "origin", EFFORT_PIN: pin},
                 "output": [{"type": "compaction", "encrypted_content": "data"}]})
            archived = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR(""),), replay=replay)
        memory.history.append(L1TurnIR("archived", (archived,), L1TurnState.SETTLED,
            metadata={} if prior == "window" else {EFFORT_PIN: pin}))
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    port = MemoryRuntimeStatePort(native)
    port.install_prepared_state(port.prepare_restore_state(MemoryRuntimeStatePort(memory).snapshot_state()))
    authored = LLMMessageIR(MessageRole.USER, (TextPartIR("opening"),), message_id="user", metadata={"keep": 1})
    opening = OpeningInput("", authored, {"_pal_input_id": "input", "conversation_tracking": True}, "stamp", None)
    expected, update = plan_effort_pin(memory, route, desired)
    memory.admit_l1_turn("input", replace(opening, metadata={**opening.metadata, EFFORT_PIN: expected}, effort_update=update))
    policy = opening_effort_policy(native, route, desired)
    assert policy is not None
    with monkeypatch.context() as hot:
        def fail(*_):
            pytest.fail("planned opening returned history to Python")
        hot.setattr(type(native.history.effort_reader), "latest_pin", fail)
        hot.setattr(type(native.history.effort_reader), "has_update", fail)
        hot.setattr(NativeTurnTable, "get", fail)
        assert native.try_publish_opening("input", opening, effort=policy)
        assert native.try_publish_opening("input", opening, effort=policy._replace(desired="off"))
    assert native.active_l1_turn("input") == memory.active_l1_turn("input")


def test_native_opening_refuses_invalid_prior_effort_without_publication(native_module, table_factory):
    from pal.memory.contracts import OpeningInput
    from pal.memory.effort_pin import opening_effort_policy
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState

    if not getattr(native_module, "HISTORY_EFFORT_ENABLED", False):
        pytest.skip("native effort planning required")
    service = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    route = {"model_id": "m", "wire_shape": "openai_response", "endpoint_id": "e", "thinking_levels": ["low"]}
    prior = L1TurnIR("older", (), L1TurnState.SETTLED, metadata={"pal_effort_pin": {
        **route, "base": "low", "effective": "low", "epoch": 7}})
    service.history.append(prior)
    policy = opening_effort_policy(service, route, "low")
    assert policy is not None
    with pytest.raises(NativeTurnTableError, match="invalid prior effort epoch") as refused:
        service.try_publish_opening("new", OpeningInput("input", None, {}, None, None), effort=policy)
    assert refused.value.code == TableCode.SCHEMA
    assert service.history.get("older") == prior and service.history.get("new") is None


@pytest.mark.parametrize("case", [
    "same_epoch", "different_epoch", "retained", "renamed", "other_active_route",
    "retired", "no_match", "no_updates", "absent", "empty_level",
])
def test_generation_effort_matches_portable_without_metadata_read(native_module, table_factory, monkeypatch, case):
    from pal.llm.effort_updates import EFFORT_PIN, EFFORT_UPDATE
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.effort_pin import generation_think_levels, pinned_think_levels
    from pal.memory.native_selection import NativeActiveMetadata
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState

    if not getattr(native_module, "HISTORY_GENERATION_FACTS_ENABLED", False):
        pytest.skip("owner-local generation metadata required")
    reference = MemoryService()
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    facts = {"endpoint_id": "current", "model_id": "m", "route_origin": "origin", "wire_shape": "openai_response",
             "capabilities": {"replay_endpoint_aliases": {"old": "origin"}}, "thinking_levels": ["low", "high", ""],
             "supports_effort_updates": case != "no_updates"}
    levels = {"current": "high", "unrelated": "off"}
    for service in (reference, native):
        root = service.history_root
        binding = {"endpoint_id": "old" if case == "renamed" else "current", "model_id": "m", "wire_shape": "openai_response"}
        pin = {**binding, "base": {"retired": "retired", "empty_level": ""}.get(case, "low"), "effective": "high",
               "epoch": ["previous", 9] if case in {"different_epoch", "retained", "no_updates"} else [root.incarnation, root.left_generation]}
        user = LLMMessageIR(MessageRole.USER, (TextPartIR("user"),),
            metadata={EFFORT_UPDATE: {**binding, "effort": "high"}} if case == "retained" else {})
        if case == "other_active_route":
            service.history.append(L1TurnIR("prior", (user,), L1TurnState.SETTLED, metadata={EFFORT_PIN: pin}))
        if case in {"other_active_route", "no_match"}:
            pin["model_id"] = "other"
        service.history.append(L1TurnIR("active", (user,), metadata={} if case == "absent" else {EFFORT_PIN: pin}))
    active = native.active_l1_record("active")
    expected = pinned_think_levels(reference, facts, levels, active_turn=reference.active_l1_record("active"))
    def forbid(*_):
        pytest.fail("native generation read whole metadata or used the portable pin planner")
    with monkeypatch.context() as hot:
        hot.setattr(NativeActiveMetadata, "_materialize", forbid)
        hot.setattr("pal.memory.effort_pin.pinned_think_levels", forbid)
        assert generation_think_levels(native, facts, levels, active_turn=active) == expected
    assert levels == {"current": "high", "unrelated": "off"}


def test_active_metadata_freezes_exact_view_and_rejects_stale_generation(native_module, table_factory, monkeypatch):
    from pal.memory.effort_pin import generation_think_levels
    from pal.memory.native_selection import NativeActiveMetadata, has_runtime_sources
    from pal.memory.service import InMemoryL1Store, MemoryService
    if not getattr(native_module, "HISTORY_GENERATION_FACTS_ENABLED", False):
        pytest.skip("owner-local generation metadata required")
    memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    route = {"endpoint_id": "e", "model_id": "m", "wire_shape": "openai_response", "thinking_levels": ["low"]}
    opening = L1TurnIR.begin("active", user_text="hi", metadata={"custom": {"x": ["y"]},
        "prompt_context_state": {"sources": {"runtime:dated": "old"}}})
    memory.history.append(opening)
    old = memory.active_l1_record("active")
    memory.history.replace(replace(opening, revision=1, metadata={"custom": "new"}))
    new = memory.active_l1_record("active")
    with monkeypatch.context() as hot:
        hot.setattr(NativeActiveMetadata, "_materialize", lambda *_: pytest.fail("runtime source check read metadata"))
        assert has_runtime_sources(old.metadata) and not has_runtime_sources(new.metadata)
        with pytest.raises(NativeTurnTableError) as stale:
            generation_think_levels(memory, route, {}, active_turn=old)
        assert stale.value.code == TableCode.STALE
    reader = old.metadata.owner
    del memory, stale
    gc.collect()
    assert reader() is None, "retained snapshot kept the whole record table alive"
    assert old.metadata == opening.metadata
    assert new.metadata == {"custom": "new"}
    assert old.metadata["custom"]["x"] == ("y",)
    with pytest.raises(TypeError):
        old.metadata["custom"]["x"] = "mutated"


def test_scoped_reminder_commits_without_exporting_prior_prompt_state(native_module, table_factory, monkeypatch):
    from tests.test_runtime_prompt_facts import build_core, register_memory, scripted_llm
    from pal.llm.contracts import LLMMetadata
    from pal.llm.ir import WireShape
    from pal.llm.serde import message_to_payload
    from pal.core.turns import TurnContinuation
    from pal.memory.native_selection import NativeActiveMetadata
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.shared import PromptAssemblyContext

    if not getattr(native_module, "HISTORY_SCOPED_PROMPT_ENABLED", False):
        pytest.skip("owner-local scoped append required")
    def exercise(memory):
        core = build_core()
        try:
            register_memory(core.context, memory)
            facts = LLMMetadata(endpoint_id="model", model_id="claude-opus-5-5", wire_shape=WireShape.ANTHROPIC_MESSAGES.value,
                supports_turn_scoped_instructions=True)
            core.context.port_registry["llm:llm"] = scripted_llm(metadata=lambda **_: facts)
            memory.begin_l1_turn("turn", user_text="task")
            continuation = TurnContinuation("turn", iter(()), "request")
            continuation.finalization_only = True
            continuation.finalization_reason = "retain this scoped instruction"
            outputs = []
            for commit in (False, True, True):
                request = core.turn_executor.build_turn_prompt(continuation, PromptAssemblyContext(),
                    max_output_tokens=128, commit_scoped_instruction=commit)
                visible = [(msg.role, msg.text, msg.instruction_scope) for msg in request.messages]
                record = memory.active_l1_turn("turn")
                saved = [message_to_payload(msg) for msg in record.messages if msg.metadata.get("scope_turn_id") == "turn"]
                outputs.append((visible, saved, record.revision))
            assert not outputs[0][1] and len(outputs[1][1]) == 1
            assert outputs[1] == outputs[2]
            return outputs
        finally:
            core.close()
    expected = exercise(MemoryService())
    with monkeypatch.context() as hot:
        hot.setattr(NativeActiveMetadata, "_materialize", lambda *_: pytest.fail("scoped append read prior native metadata"))
        assert exercise(MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))) == expected


def test_scoped_append_preserves_or_initializes_state_and_checks_revision(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.service import InMemoryL1Store, MemoryService

    if not getattr(native_module, "HISTORY_SCOPED_PROMPT_ENABLED", False):
        pytest.skip("owner-local scoped append required")
    msg = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("reminder"),), message_id="scoped", semantic_kind="pal_prompt_context")
    for metadata in ({}, {"prompt_context_state": {"stable": [{"legacy": True}], "sources": {}, "unknown": [7]}}):
        memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
        start = L1TurnIR.begin("turn", user_text="user", metadata=metadata)
        memory.history.append(start)
        state = metadata.get("prompt_context_state", {})
        expected = start.append_prompt_contexts((msg,), state)
        assert memory.publish_native_l1_prompt_contexts("turn", (msg,), None, expected_revision=start.revision)
        assert memory.active_l1_turn("turn") == expected
        assert memory.publish_native_l1_prompt_contexts("turn", (msg,), None, expected_revision=expected.revision)
        with pytest.raises(NativeTurnTableError) as stale:
            memory.publish_native_l1_prompt_contexts("turn", (msg,), None, expected_revision=start.revision)
        assert stale.value.code == TableCode.STALE
        with pytest.raises(NativeTurnTableError) as conflict:
            memory.publish_native_l1_prompt_contexts("turn", (replace(msg, parts=(TextPartIR("different"),)),),
                None, expected_revision=expected.revision)
        assert conflict.value.code == TableCode.SCHEMA
        assert memory.active_l1_turn("turn") == expected


def test_dated_preamble_stays_on_native_owner_through_restore_and_first_prompt(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.llm.serde import message_to_payload
    from pal.memory.native_selection import NativeActiveMetadata
    from pal.memory.prompt_context import legacy_dated_preamble, select_stable_instructions
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState
    from pal.memory.visibility_values import LegacyStableInstructions

    if not getattr(native_module, "HISTORY_LEGACY_PREAMBLE_ENABLED", False):
        pytest.skip("owner-local legacy preamble selection required")
    portable = MemoryService()
    epoch = [portable.history_root.incarnation, portable.history_root.left_generation]
    def instruction(text):
        return LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR(text),), message_id=text)
    for turn_id, seed_epoch, stable in (("older", epoch, ["one"]), ("latest", epoch, ["two", "three"]),
                                        ("empty", epoch, []), ("obsolete", [epoch[0], 999], ["obsolete"])):
        metadata = {"prompt_context_state": {"date_pin": {"epoch": seed_epoch}, "stable": [message_to_payload(instruction(t)) for t in stable]}}
        portable.history.append(L1TurnIR(turn_id, (), L1TurnState.SETTLED, metadata=metadata))
    value = MemoryRuntimeStatePort(portable).snapshot_state()
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    port = MemoryRuntimeStatePort(native)
    port.install_prepared_state(port.prepare_restore_state(value))
    authored = (instruction("authored"),)
    expected = legacy_dated_preamble(portable)
    assert [msg.text for msg in expected] == ["two", "three"]
    for service in (native, portable):
        service.begin_l1_turn("new", user_message=LLMMessageIR(MessageRole.USER, (TextPartIR("input"),), message_id="input"))
    with monkeypatch.context() as hot:
        def forbid(*_):
            pytest.fail("legacy preamble lookup read a full native record or returned the prefix to Python")
        hot.setattr(NativeTurnTable, "get", forbid)
        hot.setattr(NativeActiveMetadata, "_materialize", forbid)
        hot.setattr(LegacyStableInstructions, "materialize", forbid)
        assert legacy_dated_preamble(native) == expected
        source = select_stable_instructions(native, authored)
        assert isinstance(source, LegacyStableInstructions)
        frozen, _ = native.prepare_l1_prompt_context_record("new", source, [], boundary="request", freeze_preamble=True)
    reference, _ = portable.prepare_l1_prompt_context_record("new", expected, [], boundary="request", freeze_preamble=True)
    assert frozen == reference == expected
    assert native.active_l1_turn("new") == portable.active_l1_turn("new")


def test_dated_preamble_refuses_stale_plan_and_tracks_detached_publication(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.llm.serde import message_to_payload
    from pal.memory.prompt_context import legacy_dated_preamble, select_stable_instructions
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState
    from pal.memory.visibility_values import LegacyStableInstructions

    if not getattr(native_module, "HISTORY_LEGACY_PREAMBLE_ENABLED", False):
        pytest.skip("owner-local legacy preamble selection required")
    store = L1TurnStore(table_factory=table_factory)
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    stamp = [memory.history_root.incarnation, memory.history_root.left_generation]
    message = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("old"),), message_id="date")
    base = L1TurnIR("seed", (), L1TurnState.SETTLED)
    marked = replace(base, revision=1, metadata={"prompt_context_state": {"date_pin": {"epoch": stamp}, "stable": [message_to_payload(message)]}})
    store.append(base)
    memory.begin_l1_turn("reader", user_text="input")
    with store._records.prepare(TurnChange.REPLACE, (marked,)):
        assert legacy_dated_preamble(memory) == ()
    assert select_stable_instructions(memory, (message,)) == (message,)
    store.replace(marked)
    candidate = select_stable_instructions(memory, ())
    assert isinstance(candidate, LegacyStableInstructions)
    with store._records.prepare(TurnChange.REPLACE, (base,)):
        assert legacy_dated_preamble(memory) == (message,)
    store.replace(replace(base, revision=2))
    original = memory.active_l1_turn("reader")
    with pytest.raises(NativeTurnTableError) as stale:
        memory.prepare_l1_prompt_context_record("reader", candidate, [], boundary="x", freeze_preamble=True)
    assert stale.value.code == TableCode.STALE and memory.active_l1_turn("reader") == original
    assert legacy_dated_preamble(memory) == ()
    # Old payloads can omit newer fields. Only the winning instructions go
    # through the existing serde normalizer when the stored spelling is sparse.
    sparse = {"role": "system", "message_id": "date", "parts": [{"kind": "text", "text": "old"}]}
    store.replace(replace(marked, revision=3, metadata={"prompt_context_state": {"date_pin": {"epoch": stamp}, "stable": [sparse]}}))
    selected = select_stable_instructions(memory, ())
    assert type(selected) is tuple and selected == legacy_dated_preamble(memory)
    assert selected[0].text == "old"
    store.replace(replace(marked, revision=4, metadata={"prompt_context_state": {"date_pin": {"epoch": None}, "stable": [sparse]}}))
    with pytest.raises(NativeTurnTableError, match="invalid legacy date epoch"):
        legacy_dated_preamble(memory)
    store.replace_all([base])
    assert legacy_dated_preamble(memory) == ()


def test_legacy_prefix_epoch_follows_compact_cancel_commit_and_restore(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.prompt_context import legacy_dated_preamble
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import InMemoryL1Store, MemoryService
    from tests.test_runtime_prompt_facts import L2Entry, add_legacy_date_pin

    if not getattr(native_module, "HISTORY_LEGACY_PREAMBLE_ENABLED", False):
        pytest.skip("owner-local legacy preamble selection required")
    portable = MemoryService()
    portable.begin_l1_turn("old", user_text="task")
    portable.prepare_l1_prompt_context("old", [], [], boundary="old")
    expected = add_legacy_date_pin(portable, "old")
    portable.upsert_l1_assistant("old", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),)))
    portable.settle_l1_turn("old")
    portable.history_root.promote()
    saved = MemoryRuntimeStatePort(portable).snapshot_state()
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    port = MemoryRuntimeStatePort(native)
    port.install_prepared_state(port.prepare_restore_state(saved))
    for memory in (native, portable):
        memory.begin_left_compaction("cancel", reason="manual")
        memory.history_root.cancel("cancel", reason="cancelled")
        assert legacy_dated_preamble(memory) == expected
        memory.begin_left_compaction("commit", reason="manual")
        memory.compact_left("commit", L2Entry(entry_id="seed", kind="summary", scope="session",
                                            title="Summary", summary="done", rendered="done"))
        assert not legacy_dated_preamble(memory)
    with monkeypatch.context() as hot:
        hot.setattr(NativeTurnTable, "get", lambda *_: pytest.fail("retired date prefix read a native record"))
        assert legacy_dated_preamble(native) == ()


def test_conversation_membership_includes_visible_draft_and_preserves_owner_error(native_module, table_factory):
    from concurrent.futures import ThreadPoolExecutor
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR

    if not getattr(native_module, "HISTORY_CONVERSATION_MEMBERSHIP_ENABLED", False):
        pytest.skip("native conversation membership required")
    native = L1TurnStore(table_factory=table_factory)
    legacy = L1TurnStore(table_factory=lambda: NativeTurnTable(native_module.HistoryTable))
    message = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("draft"),), message_id="same")
    query = (("absent", ("same",)), ("empty", ()), ("R", ("same", "gone", "same")))
    for store in (L1TurnStore(), legacy, native):
        store.append(L1TurnIR("empty", ()))
        store.begin("R", user_text="u")
        store.stream_assistant("R", message)
        assert store.conversation_membership(query) == bytes((0, 0, 0, 1, 1, 0, 1))
    with ThreadPoolExecutor(max_workers=1) as pool, pytest.raises(NativeTurnTableError) as error:
        pool.submit(native.conversation_membership, query).result()
    assert error.value.code is TableCode.WRONG_OWNER


def test_restore_conversation_tracking_keeps_right_records_cold(native_module, table_factory, monkeypatch):
    from pal.memory.history_owner import native_history_owner_factory
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import InMemoryL1Store, MemoryService

    memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)),
                           history_owner_factory=native_history_owner_factory(native_module))
    memory.begin_l1_turn("right", user_text="input", metadata={"conversation_tracking": True})
    memory.begin_l1_turn("empty", metadata={"conversation_tracking": True})
    memory.begin_l1_turn("other", user_text="other")
    port = MemoryRuntimeStatePort(memory)
    assert memory.history_root.cut.turn_count == 0
    snapshot = port.snapshot_state()
    memory._conversation_times[("right", "old")] = "old"

    def reject_read(*args):
        pytest.fail("restore read back a published R record")

    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "get", reject_read)
        prepared = port.prepare_restore_state(snapshot)
        port.install_prepared_state(prepared)
    assert memory._conversation_turns == (set() if memory.l1_store.turns.conversation_stamps_owned else {"right", "empty"})
    assert memory._conversation_times == {}


@pytest.mark.parametrize("intra,changed", [(1, False), (2, True)])
@pytest.mark.parametrize("whole", [0, 1])
def test_native_restore_compares_frozen_prefix_without_python_readback(native_module, table_factory, monkeypatch, intra, changed, whole):
    from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, TextPartIR
    from pal.llm.serde import message_to_payload
    from pal.memory.history_owner import native_history_owner_factory
    from pal.memory import runtime_state
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import InMemoryL1Store, MemoryService

    memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)),
                           history_owner_factory=native_history_owner_factory(native_module))
    if whole:
        from pal.memory.turn_ir import L1TurnState
        memory.l1_store.turns.append(L1TurnIR("closed", (
            LLMMessageIR(MessageRole.USER, (TextPartIR("earlier"),), message_id="earlier",
                         metadata={"conversation_origin": "user", "conversation_timestamp": "old"}),),
            L1TurnState.SETTLED))
    memory.begin_l1_turn("active", user_text="hello")
    port = MemoryRuntimeStatePort(memory)
    snapshot = port.snapshot_state()
    snapshot["l1_turns"][whole]["messages"].append(message_to_payload(
        LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("unfinished text"),),
                     message_id="draft", state=MessageState.IN_PROGRESS)))
    snapshot["history_root"] = {
        "incarnation": "old", "left_generation": 7, "abandoned_run": None,
        "cut": {"turn_count": whole, "intra_messages": intra, "revision": 8, "cut_id": "cut"},
    }

    def reject_read(*args):
        pytest.fail("restored frozen prefix was materialized in Python")

    with monkeypatch.context() as patch:
        patch.setattr(NativeTurnTable, "get", reject_read)
        patch.setattr(runtime_state, "uuid4", reject_read)
        prepared = port.prepare_restore_state(snapshot)
        port.install_prepared_state(prepared)
    root = memory.history_root.owner_state()
    assert root["cut"]["turn_count"] == whole
    assert root["cut"]["intra_messages"] == 1
    assert root["left_generation"] == (8 if changed else 7)
    assert (root["cut"]["cut_id"] != "cut") is changed
    if changed:
        from uuid import UUID
        assert UUID(root["cut"]["cut_id"].removeprefix("recovery-")).version == 4
    assert [m.text for m in memory.l1_store.turns.get("active").messages] == ["hello"]


@pytest.mark.parametrize("field", ["generation", "revision"])
def test_native_restore_stamp_exhaustion_is_detected_before_install(native_module, table_factory, field):
    from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, TextPartIR
    from pal.llm.serde import message_to_payload
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import InMemoryL1Store, MemoryService

    memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    memory.begin_l1_turn("active", user_text="present")
    port = MemoryRuntimeStatePort(memory)
    snapshot = port.snapshot_state()
    original = memory.l1_store.turns
    snapshot["l1_turns"][0]["messages"].append(message_to_payload(
        LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("unfinished"),), message_id="draft", state=MessageState.IN_PROGRESS)))
    exhausted = 2**64 - 1
    snapshot["history_root"] = {
        "incarnation": "old", "left_generation": exhausted if field == "generation" else 7,
        "cut": {"turn_count": 0, "intra_messages": 2, "revision": exhausted if field == "revision" else 8, "cut_id": "cut"},
    }
    with pytest.raises(NativeTurnTableError) as error:
        port.prepare_restore_state(snapshot)
    assert error.value.code is TableCode.EXHAUSTED
    assert memory.l1_store.turns is original
    assert [m.text for m in original.get("active").messages] == ["present"]


@pytest.mark.parametrize("raw", [
    "invalid",
    {"incarnation": "old", "left_generation": 0, "cut": {}, "extra": True},
    {"incarnation": "old", "left_generation": True, "cut": {"turn_count": 0, "intra_messages": 0, "revision": 0, "cut_id": "cut"}},
    {"incarnation": "old", "left_generation": 0, "cut": {"turn_count": 1, "intra_messages": 1, "revision": 0, "cut_id": "cut"}},
    {"incarnation": "old", "left_generation": 0, "cut": {"turn_count": 0, "intra_messages": 9, "revision": 0, "cut_id": "cut"}},
    {"incarnation": "old", "left_generation": 0, "cut": {"turn_count": 0, "intra_messages": 0, "revision": 0, "cut_id": "cut"}, "abandoned_run": {}},
])
def test_native_cold_root_rejects_corrupt_records_before_install(table_factory, raw):
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import InMemoryL1Store, MemoryService

    for store in (L1TurnStore(), L1TurnStore(table_factory=table_factory)):
        memory = MemoryService(l1_store=InMemoryL1Store(store))
        memory.begin_l1_turn("active", user_text="present")
        port = MemoryRuntimeStatePort(memory)
        snapshot = {**port.snapshot_state(), "history_root": raw}
        with pytest.raises(ValueError):
            port.prepare_restore_state(snapshot)
        assert memory.l1_store.turns is store
        assert store.get("active").messages[0].text == "present"


def test_native_cold_root_preserves_legacy_identity_coercion(table_factory):
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import InMemoryL1Store, MemoryService

    for store in (L1TurnStore(), L1TurnStore(table_factory=table_factory)):
        memory = MemoryService(l1_store=InMemoryL1Store(store))
        memory.begin_l1_turn("active", user_text="present")
        port = MemoryRuntimeStatePort(memory)
        snapshot = {**port.snapshot_state(), "history_root": {
            "incarnation": 123, "left_generation": 7,
            "cut": {"turn_count": 0, "intra_messages": 1, "revision": 8, "cut_id": "\u3000cut\u3000"},
            "abandoned_run": {"run_id": 42},
        }}
        restored = port.prepare_restore_state(snapshot).history_root
        assert restored.owner_state() == {
            "incarnation": "123", "left_generation": 7, "abandoned_run": None,
            "cut": {"turn_count": 0, "intra_messages": 1, "revision": 8, "cut_id": "cut"},
        }


@pytest.mark.parametrize("window", [False, True])
def test_postcompact_ordinary_prompt_uses_native_continuity_pin(native_module, table_factory, monkeypatch, window):
    from contextlib import closing

    from pal.core.turns import TurnContinuation
    from pal.llm.compaction import native_origin
    from pal.llm.contracts import LLMMetadata
    from pal.llm.ir import LLMMessageIR, MessageRole, NativeProjectedMessages, NativeRightMessages, ReplayEnvelope, TextPartIR, WireShape
    from pal.llm.native_model_invocation import NativeProjectionBridge, _admit
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import endpoint
    from pal.llm.native_model_service import NativeEndpointConfig, NativeModelHost
    from pal.memory.capabilities import register_with_core as register_memory
    from pal.memory.native_selection import NativeSelectedTurn
    from pal.memory.runtime_state import MemoryRuntimeStatePort
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState
    from pal.shared import PromptAssemblyContext
    from tests.core_factory import build_core
    from tests.llm_fakes import scripted_llm
    from tests.isolated_demo.developer.test_native_lr_projection import expected

    store = L1TurnStore(table_factory=table_factory)
    if store._records._project_request_seed is None:
        pytest.skip("request seed projection requires the current native table")
    binding = DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(
        endpoint("endpoint", "offline", provider="test", transport="http", base_url="http://127.0.0.1:1/v1",
                 capabilities_blob={}, supports_response_continuation=False))
    origin = native_origin(binding.spec)
    shape = WireShape.OPENAI_RESPONSE
    seed = LLMMessageIR(MessageRole.ASSISTANT, message_id="summary", semantic_kind="runtime_context_summary",
        parts=() if window else (TextPartIR("  保留原意  "),),
        replay=ReplayEnvelope(shape, "endpoint", "offline", {"_pal_compaction": {"version": 1, "origin": origin},
            "output": [{"type": "compaction", "encrypted_content": "retained-opaque"}]}) if window else None)
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    store.append(L1TurnIR("seed-turn", (seed,), L1TurnState.SETTLED))
    store.append(L1TurnIR("settled", (LLMMessageIR(MessageRole.USER, (TextPartIR("later"),), message_id="later"),),
        L1TurnState.SETTLED))
    memory.history_root.promote()
    memory.begin_l1_turn("active", user_text="next")
    core = build_core()
    register_memory(core.context, memory)
    facts = LLMMetadata(endpoint_id="endpoint", model_id="offline", capabilities={"_pal_native_direct_projection": True})
    core.context.port_registry["llm:llm"] = scripted_llm(metadata=lambda **_: facts)
    continuation = TurnContinuation("active", iter(()), "next")
    def build():
        return core.turn_executor.build_turn_prompt(continuation, PromptAssemblyContext(), max_output_tokens=128)
    def forbid(*args, **kwargs):
        pytest.fail("ordinary request decoded settled history")
    def admit(request):
        return _admit(binding, request, None, stream=False, chain=False, split=True)[1]
    # The public MemoryPack retains its presentation contract; the
    # subsequent pinned seed path must not read it again.
    assert store.continuity is not None
    read_seed = store._records._control_seed_reader
    seed_reads = []
    def observe_seed(raw):
        seed_reads.append(raw)
        return read_seed(raw)
    with closing(NativeModelHost(native_module)) as host:
        with monkeypatch.context() as patch:
            patch.setattr(NativeSelectedTurn, "materialize", forbid)
            if getattr(native_module, "HISTORY_SELECTED_SEED_ENABLED", 0) == 1:
                patch.setattr(store._records, "_control_seed_reader", observe_seed)
                patch.setattr(store._records, "summary_presentation", forbid)
                patch.setattr(store, "project_request_seed", forbid)
            patch.setattr(memory.history_root, "left_turns", forbid)
            patch.setattr(NativeProjectedMessages, "_settled", forbid)
            request = build()
            assert isinstance(request.messages, NativeProjectedMessages)
            assert request.message_ids().count("continuity:summary") == 1
            assert request.message_ids().index("continuity:summary") < request.message_ids().index("later")
            assert not request.messages.materialized
            assert request.native_history_projection.prefix_has_native_window == window
            host.mount(NativeEndpointConfig("endpoint", "offline", "http://127.0.0.1:1/v1",
                                           "openai_response", "test", options={"native_origin": origin}, direct=True))
            bridge = NativeProjectionBridge(host, direct=True)
            right, token = bridge.prepare("endpoint", admit(request))
            assert token is not None
            assert bridge.prepare("endpoint", admit(build()))[1] == token
            assert isinstance(right.messages, NativeRightMessages)
            measured = host.measure_budget("endpoint", "native", "comparison", request)
            assert not seed_reads
        portable = MemoryService()
        restored = MemoryRuntimeStatePort(portable)
        checkpoint = MemoryRuntimeStatePort(memory).snapshot_state()
        restored.install_prepared_state(restored.prepare_restore_state(checkpoint))
        portable_core = build_core()
        register_memory(portable_core.context, portable)
        portable_core.context.port_registry["llm:llm"] = scripted_llm(metadata=lambda **_: replace(facts, capabilities={}))
        oracle = portable_core.turn_executor.build_turn_prompt(continuation, PromptAssemblyContext(), max_output_tokens=128)
        assert not isinstance(oracle.messages, NativeProjectedMessages)
        assert tuple(request.messages) == tuple(oracle.messages)
        assert host.measure_budget("endpoint", "portable", "comparison", oracle).estimate == measured.estimate
        stream = host.generate("endpoint", right, "comparison", stream=False, timeout_ms=3000,
                               left=token, expected_wire=expected(shape, oracle))
        host.close_stream(stream.stream_id)


def test_request_seed_pins_preserve_header_order_and_source_token(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.contracts import MemoryPackRequest
    from pal.memory.history_contracts import CutPosition
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState

    store = L1TurnStore(table_factory=table_factory)
    if store._records._project_request_seed is None:
        pytest.skip("request seed projection requires the current native table")
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    def message(id, role, kind="message"):
        return LLMMessageIR(role, (TextPartIR(id),), message_id=id, semantic_kind=kind)
    seed = message("summary", MessageRole.USER, "runtime_context_summary")
    dev = message("preserve instruction", MessageRole.DEVELOPER)
    user = message("question", MessageRole.USER)
    store.append(L1TurnIR("summary", (seed,), L1TurnState.SETTLED))
    store.append(L1TurnIR("next", (dev, user), L1TurnState.SETTLED))
    memory.history_root.promote()
    selected = memory.build_pack(MemoryPackRequest(native_history_projection=True, include_l1_recent_context=False)).l1_turns
    source, head = selected.batches
    assert store.project_request_seed("summary", source, source) is not None
    assert memory.standalone_request_seed("summary", selected, (), ()) is None
    assert memory.project_continuity([dev, user]) == [dev, store.continuity.standalone_message(), user]
    for whole, intra, expected in [(0, 0, False), (0, 1, True), (0, 2, False), (1, 0, True)]:
        assert store.prefix_contains_turn("summary", CutPosition(whole, intra)) is expected
    store.replace(replace(store.get("summary"), revision=1))
    with pytest.raises(NativeTurnTableError) as stale:
        store.project_request_seed("summary", source, head)
    assert stale.value.code == TableCode.STALE


def test_selected_request_seed_uses_detached_facts_and_lazy_raw_pin(native_module, table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, NativeRightMessages, TextPartIR
    from pal.memory.contracts import MemoryPackRequest
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState
    if getattr(native_module, "HISTORY_SELECTED_SEED_ENABLED", 0) != 1:
        pytest.skip("selected request seed contract required")
    store = L1TurnStore(table_factory=table_factory)
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    seed = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("original summary"),), message_id="seed",
                        semantic_kind="runtime_context_summary")
    b = LLMMessageIR(MessageRole.USER, (TextPartIR("later"),), message_id="b")
    store.append(L1TurnIR("summary", (seed,), L1TurnState.SETTLED))
    store.append(L1TurnIR("later", (b,), L1TurnState.SETTLED))
    cut = MemoryPackRequest(native_history_projection=True, include_l1_recent_context=False,
                            include_summary_presentation=False)
    selected = memory.build_pack(cut).l1_turns
    assert selected.selected_seed_facts is not None
    # A text seed not yet owned by L retains its anchored behavior.
    assert memory.standalone_request_seed("seed", selected, (), ()) is None
    memory.history_root.promote()
    expected = store.continuity.standalone_message()
    read = store._records._control_seed_reader
    calls = []
    def observe(raw):
        calls.append(raw)
        return read(raw)
    def forbidden(*_, **kw):
        pytest.fail("selected seed decoded presentation or used Python legacy placement")
    with monkeypatch.context() as patch:
        patch.setattr(store._records, "summary_presentation", forbidden)
        patch.setattr(store._records, "summary_identity", forbidden)
        patch.setattr(store, "project_request_seed", forbidden)
        patch.setattr(store._records, "_control_seed_reader", observe)
        # Another input-specific selection must not revoke the old
        # immutable facts when the summary is still the same.
        other = store.select_native_history("different-input")
        assert other is not selected
        value = memory.standalone_request_seed("seed", selected, (), ())
        assert value is not None and not calls
        batch, reader = value
        assert batch.message_ids == ("continuity:seed",)
        assert reader() == expected and len(calls) == 1
        # The same facts in a foreign native table are not accepted.
        foreign = table_factory()._native
        assert foreign.project_selected_request_seed((selected.selected_seed_facts, "seed", 2, 0, None, False))[0][0] == TableCode.INVALID
    # Replacing the source does not revoke the already-issued raw seed,
    # but cannot authorize a new projection using the old observation.
    store.replace(replace(store.get("summary"), revision=1,
                          messages=(replace(seed, parts=(TextPartIR("new summary"),)),)))
    assert reader() == expected
    with pytest.raises(NativeTurnTableError) as stale:
        memory.standalone_request_seed("seed", selected, (), ())
    assert stale.value.code == TableCode.STALE
    current = memory.build_pack(cut).l1_turns
    assert current.continuity_identity[2] != selected.continuity_identity[2]
    assert memory.standalone_request_seed("seed", current, (), ())[1]().text != expected.text

    duplicate = LLMMessageIR(MessageRole.USER, (TextPartIR("duplicate"),), message_id="continuity:seed")
    store.append(L1TurnIR("active", (duplicate,), L1TurnState.ACTIVE))
    active = store.native_active_projection(store.get("active"))
    assert active is not None
    assert memory.standalone_request_seed("seed", current, (), NativeRightMessages(active.batch, (), active.projected_right)) is None
    store.replace(replace(store.get("active"), revision=1, state=L1TurnState.SETTLED))
    assert memory.standalone_request_seed("seed", memory.build_pack(cut).l1_turns, (), ()) is None


def test_many_native_right_publications_remain_portably_identical(native_module, table_factory, monkeypatch):
    """Repeated physical R extensions, old pins, refusals and rollback match Python."""
    from uuid import UUID
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

    if not getattr(native_module, "HISTORY_TOOL_MUTATION_ENABLED", False) or not getattr(native_module, "HISTORY_CONTEXT_MUTATION_ENABLED", False):
        pytest.skip("native R mutations required")
    direct = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table_factory)))
    portable = MemoryService()
    base = L1TurnIR.begin("r", user_text="prefix", metadata={"conversation_tracking": True})
    for service in (direct, portable):
        service.history.append(base)
    monkeypatch.setattr("pal.memory.service.utc_now", lambda: "stamp")
    old_records = [(direct.active_l1_record("r"), base)]
    for index in range(32):
        user = LLMMessageIR(MessageRole.USER, (TextPartIR(f"input {index}" + "x" * (index % 4) * 1024),), message_id=f"u{index}")
        assert direct.publish_native_l1_user("r", user)
        portable.append_l1_user("r", user)
        response = LLMMessageIR(MessageRole.ASSISTANT, (
            ToolCallIR(f"c{index}", "probe", {"n": index, "values": [True, None, {"雪": 1.5}]}),
        ), message_id=f"a{index}")
        for service in (direct, portable):
            service.history.stream_assistant("r", response)
        previous = portable.active_l1_turn("r")
        assert direct.active_l1_turn("r") == previous
        identity = UUID(int=1000 + index)
        monkeypatch.setattr("pal.llm.ir.uuid4", lambda: identity)
        monkeypatch.setattr("pal.memory.native_turn_storage.uuid4", lambda: identity)
        result = ToolResultIR(f"c{index}", "probe", "done " + "y" * (index % 3) * 2048,
                              structured={"value": index, "unicode": "检查"})
        receipt = direct.publish_native_l1_tool_result("r", result, rollback=True)
        assert receipt is not None
        portable.append_l1_tool_result("r", result)
        assert direct.active_l1_turn("r") == portable.active_l1_turn("r")
        if index % 7 == 0:
            old_records.append((direct.active_l1_record("r"), portable.active_l1_turn("r")))
        if index % 5 == 0:
            direct.rollback_native_l1_tool_result(receipt)
            portable.rollback_l1_tool_result("r", previous=previous, call_id=result.call_id)
            assert direct.active_l1_turn("r") == previous
            assert direct.publish_native_l1_tool_result("r", result, rollback=False) is not None
            portable.append_l1_tool_result("r", result)
            assert direct.active_l1_turn("r") == portable.active_l1_turn("r")
    for record, expected in old_records:
        assert record.materialize() == expected


def test_growing_active_projection_budget_and_usage_match_portable(native_module, table_factory):
    """A new R seal must preserve the exact old budget facts and usage match."""
    from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole,
                            NativeRightMessages, TextPartIR)
    from pal.llm.native_model_service import NativeModelHost
    from pal.memory.service import InMemoryL1Store, MemoryService

    if not getattr(native_module, "HISTORY_ACTIVE_PROJECTION_ENABLED", False):
        pytest.skip("native active projection required")
    store = L1TurnStore((L1TurnIR.begin("r", user_text="initial request"),), table_factory=table_factory)
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    host = NativeModelHost(native_module)
    old_views = []
    try:
        for i in range(12):
            assert memory.publish_native_l1_user("r", LLMMessageIR(
                MessageRole.USER, (TextPartIR(f"question {i}" + "x" * (i % 3) * 1024),), message_id=f"u{i}"))
            selected = store.native_active_projection(memory.active_l1_record("r"))
            assert selected is not None
            view = NativeRightMessages(selected.batch, (), selected.projected_right)
            request = LLMRequestIR(view, (), GenerationPolicyIR(128), logical_scope_id="native")
            measured = host.measure_budget("endpoint", "native", "boundary", request)
            warm = host.measure_budget("endpoint", "native", "boundary", request)
            assert not view.materialized and measured.estimate == warm.estimate
            oracle = replace(request, messages=tuple(view), logical_scope_id="portable")
            expected = host.measure_budget("endpoint", "portable", "boundary", oracle)
            assert (measured.estimate, measured.growth, measured.baseline, measured.matched) == (
                expected.estimate, expected.growth, expected.baseline, expected.matched)
            if i:
                assert measured.matched
            response = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR(f"answer {i}"),), message_id=f"a{i}")
            host.remember_budget("endpoint", "native", "boundary", request, response, 100 + i)
            host.remember_budget("endpoint", "portable", "boundary", oracle, response, 100 + i)
            old_views.append((selected, tuple(view)))
            memory.history.stream_assistant("r", response)
        for selected, expected in old_views:
            assert selected.projected_right() == expected
    finally:
        assert host.shutdown()
        host.close()


def test_native_text_context_digest_matches_authored_json_and_old_state(native_module, table_factory, monkeypatch):
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory import native_turn_storage
    from pal.memory.native_prompt_inputs import encode_candidate

    if not getattr(native_module, "HISTORY_TEXT_CONTEXT_DIGEST_ENABLED", False):
        pytest.skip("native canonical text context contract required")
    base = L1TurnIR.begin("digest", user_text="fixed")
    native = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,), table_factory=table_factory)))
    portable = MemoryService(l1_store=InMemoryL1Store(L1TurnStore((base,))))
    table = native.l1_store.turns._records
    special = 'a\x00\x01\b\f\n\r\t"\\\x7f中文🙂\u2028\u2029'
    candidates = [
        {"key": "instruction", "role": "developer", "content": special, "instruction": True},
        {"key": "reference", "role": "user", "parts": [{"type": "text", "text": special},
                                                      {"type": "text", "text": "second"}]},
        {"key": "empty", "content": ""},
        {"key": "runtime", "kind": "event", "event_id": "event-1", "content": special},
        {"key": "annotated", "role": "user", "parts": [{"type": "text", "text": "a", "future": True}]},
        {"key": "multiple-empty", "role": "user", "parts": [{"type": "text", "text": ""},
                                                          {"type": "text", "text": "other"}]},
        {"key": "rich", "role": "user", "parts": [{"type": "image_url", "image_url": {"url": "data:image/png;base64,AA=="}}]},
    ]
    # Persist the identical source using the former authored JSON contract.
    table._native_text_context_digest = False
    _, expected = portable.prepare_l1_prompt_context_record("digest", [], candidates, boundary="fixed")
    _, first = native.prepare_l1_prompt_context_record("digest", [], candidates, boundary="fixed")
    assert first.metadata == expected.metadata and first.revision == expected.revision
    table._native_text_context_digest = True
    observed = []
    def capture(candidate, **kwargs):
        assert kwargs["native_text_digest"]
        encoded = encode_candidate(candidate, **kwargs)
        observed.append((encoded[1], encoded[9] is None))
        return encoded
    monkeypatch.setattr(native_turn_storage, "encode_candidate", capture)
    _, unchanged = native.prepare_l1_prompt_context_record("digest", [], candidates, boundary="fixed")
    assert unchanged.revision == first.revision and unchanged.metadata == expected.metadata
    assert observed == [(item["key"], index < 4) for index, item in enumerate(candidates)]
    changed = [{**item, "content": special + " changed"} if item["key"] == "instruction" else item for item in candidates]
    _, expected = portable.prepare_l1_prompt_context_record("digest", [], changed, boundary="fixed")
    _, actual = native.prepare_l1_prompt_context_record("digest", [], changed, boundary="fixed")
    assert actual.metadata == expected.metadata and actual.revision == expected.revision
    assert native.active_l1_turn("digest") == expected

    wrong = list(encode_candidate(candidates[-1], native_text_digest=False))
    wrong[9] = None  # native text semantic cannot be backed by an image
    with pytest.raises(TypeError):
        table._native.prepare_prompt_plan("digest", ("fixed", "", "[]", (tuple(wrong),), None, (), ()), False)
    assert native.active_l1_turn("digest") == expected


@pytest.mark.parametrize("count", range(8))
def test_native_history_range_keeps_owner_pins_across_anchor_cut(native_module, table_factory, monkeypatch, count):
    from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole,
        NativeHistoryProjection, NativeProjectedMessages, NativeRightMessages, PromptRegionIR, TextPartIR)
    from pal.memory.turn_ir import L1TurnState
    if not getattr(native_module, "HISTORY_RANGE_COMPOSITION_ENABLED", False):
        pytest.skip("native history range composition required")
    store = L1TurnStore(table_factory=table_factory)
    def m(ident, role=MessageRole.USER, region=PromptRegionIR.SETTLED_HISTORY):
        return LLMMessageIR(role, (TextPartIR(ident * 100),), message_id=ident, prompt_region=region)
    pre = m("p", MessageRole.SYSTEM, PromptRegionIR.STABLE_SYSTEM)
    left = (m("a"), m("b"), m("c"), m("d"))
    store.append(L1TurnIR("one", left[:2], L1TurnState.SETTLED))
    store.append(L1TurnIR("two", left[2:], L1TurnState.SETTLED))
    selected = store.select_native_history("")
    assert selected is not None
    right = (m("e", region=PromptRegionIR.ACTIVE_INPUT), m("f", region=PromptRegionIR.ACTIVE_DYNAMIC))
    # Use the selected native ranges themselves for the active prefix to
    # exercise a nested frozen-input cut and the independent region overlay.
    from pal.llm.ir import NativeHistoryRange
    composer = selected.batches[1].compose_ranges
    assert composer is not None
    active = composer((NativeHistoryRange(selected.batches[1], 0, 2, PromptRegionIR.ACTIVE_DYNAMIC),),
        lambda: tuple(replace(value, prompt_region=PromptRegionIR.ACTIVE_DYNAMIC) for value in left[2:]))
    # Only the first batch is L here; the second is an independently pinned R.
    source = NativeProjectedMessages((pre,), selected.batches[:1], active.with_tail(right), lambda: left[:2])
    request = LLMRequestIR(source, (), GenerationPolicyIR(100),
        native_history_projection=NativeHistoryProjection(1, source.batches, source))
    control = m("control", MessageRole.DEVELOPER, PromptRegionIR.ACTIVE_DYNAMIC)
    expected = (pre, *left[:2], *(replace(value, prompt_region=PromptRegionIR.ACTIVE_DYNAMIC) for value in left[2:]), *right)
    def forbidden(*_):
        pytest.fail("read native history body during anchor cut")
    with monkeypatch.context() as patch:
        patch.setattr(NativeProjectedMessages, "_settled", forbidden)
        patch.setattr(NativeRightMessages, "_materialize", forbidden)
        cut = request.with_message_suffix((control,), keep=count)
        assert cut.message_ids() == tuple(value.message_id for value in (*expected[:count], control))
        if count >= 3:
            assert cut.native_history_projection.batches[0] is selected.batches[0]
        if count in (2, 4):
            assert isinstance(cut.messages.right, NativeRightMessages)
            receipt = cut.messages.right.batch
            status, detail, payload = native_module.read_compact_input(receipt.handle)
            assert status == 0, detail
            wire = json.loads(payload)
            assert [value["message_id"] for value in wire] == list(receipt.message_ids)
            assert wire[0]["prompt_region"] == expected[count - 1].prompt_region.value
    assert tuple(cut.messages) == (*expected[:count], control)


def test_native_warm_suffix_coverage(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.turn_ir import L1TurnState
    if getattr(native_module, "HISTORY_WARM_SUFFIX_ENABLED", 0) != 2:
        pytest.skip("native warm suffix planner required")
    store = L1TurnStore(table_factory=table_factory)
    def m(ident):
        return LLMMessageIR(MessageRole.USER, (TextPartIR(ident),), message_id=ident)
    store.append(L1TurnIR("one", tuple(m(c) for c in "abcd"), L1TurnState.SETTLED))
    store.append(L1TurnIR("two", tuple(m(c) for c in "ef"), L1TurnState.SETTLED))
    selection = store.select_native_history("")
    assert selection is not None
    handles = tuple(batch.handle for batch in selection.batches)
    plan = native_module.plan_warm_suffix
    assert plan((handles, ("a", "b", "d", "e"), ("a", "b"), "b", "")) == (0, ((0, 3, 1), (1, 0, 1)))
    assert plan((handles, None, None, "b", "")) == (0, ((0, 2, 2), (1, 0, 2)))
    assert plan((handles, None, None, "f", "")) == (0, ())
    assert plan((handles, None, None, "missing", "")) == (1, ())
    assert plan((handles * 2, None, None, "b", "")) == (1, ())
    assert plan((handles, ("a", "b", "e", "d"), ("a", "b"), "b", "")) == (1, ())
    assert plan((handles, ("a", "b", "d", "e", "g"), ("a", "b"), "b", "")) == (1, ())
    assert plan((handles, ("a", "b", "d"), ("b",), "b", "")) == (1, ())
    assert plan((handles, ("a", "b", "d"), ("a", "b", "d"), "b", "")) == (1, ())
    assert plan((handles, ("a", "b", "d"), ("continuity:a", "b"), "b", "a")) == (0, ((0, 3, 1),))
    assert plan((handles, ("a", "b", "d"), ("a", "b"), "b", "a")) == (1, ())
    assert plan((handles, ("a", "b", "d"), ("continuity:a",), "continuity:a", "a")) == (1, ())
    assert plan((handles, None, (), "b", "")) == (2, ())
    assert plan((handles, None, None, "b", "a")) == (2, ())
    assert plan(((None,), None, None, "b", "")) == (2, ())
    # Exhaustive cut/anchor parity with both raw and model-view coordinates.
    for mask in range(64):
        left = tuple(c for i, c in enumerate("abcdef") if mask & (1 << i))
        for source in ("", "a"):
            model = tuple("continuity:" + c if c == source else c for c in left)
            for anchor in "abcdef":
                if anchor not in model:
                    assert plan((handles, left, (), anchor, source)) == (1, ())
                    continue
                position = model.index(anchor) + 1
                code, ranges = plan((handles, left, model[:position], anchor, source))
                assert code == 0
                flattened = tuple(c for batch, first, count in ranges
                                  for c in selection.batches[batch].message_ids[first:first + count])
                assert flattened == left[position:]


def test_warm_native_suffix_stitches_authored_anchor_and_active_cut_without_reads(native_module, table_factory, monkeypatch):
    from pal.llm.history_projection import HistoryProjection
    from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeHistoryProjection,
        NativeProjectedMessages, NativeRightMessages, PromptRegionIR, TextPartIR)
    from pal.memory.native_selection import NativeActiveSelection, NativeSelectedTurn
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState
    if not getattr(native_module, "HISTORY_RANGE_COMPOSITION_ENABLED", False):
        pytest.skip("native history range composition required")
    store = L1TurnStore(table_factory=table_factory)
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    def m(ident, role=MessageRole.USER, **kwargs):
        return LLMMessageIR(role, (TextPartIR(ident),), message_id=ident, **kwargs)
    a, b, c, d, e, f = (m(ident) for ident in "abcdef")
    store.append(L1TurnIR("one", (a,), L1TurnState.SETTLED))
    store.append(L1TurnIR("two", (b, c), L1TurnState.SETTLED))
    store.append(L1TurnIR("active", (d, e, f)))
    selection = store.select_native_history("")
    assert selection is not None
    pre = m("system", MessageRole.SYSTEM, prompt_region=PromptRegionIR.STABLE_SYSTEM)
    b_authored = replace(b, prompt_region=PromptRegionIR.ACTIVE_INPUT, metadata={"conversation_timestamp": "private"})
    a_settled = replace(a, prompt_region=PromptRegionIR.SETTLED_HISTORY)
    source = NativeProjectedMessages((pre,), selection.batches[:1], (b_authored,), lambda: (a_settled,))
    anchor = LLMRequestIR(source, (), GenerationPolicyIR(100), logical_scope_id="scope",
        native_history_projection=NativeHistoryProjection(1, source.batches, source))
    def forbidden(*_):
        pytest.fail("native warm suffix decoded its selected message bodies")
    projection = HistoryProjection(None, [], forbidden, lambda _: {"capabilities": {"_pal_native_direct_projection": True}},
                                   native_settled_projection=True)
    runtime = SimpleNamespace(prompt_cache_eligible_anchor_request=lambda **_: {
        "request": anchor, "anchor_message_id": "b", "dialect": "openai_automatic", "wire_shape": "openai_response"})
    build_pack = memory.build_pack
    def observe_pack(request):
        assert request.include_summary_presentation is False
        return build_pack(request)
    with monkeypatch.context() as patch:
        patch.setattr(memory, "build_pack", observe_pack)
        planned_ranges = []
        composer_type = type(selection.batches[0].compose_ranges)
        if getattr(native_module, "HISTORY_WARM_SUFFIX_ENABLED", 0) == 2:
            original_plan = composer_type.plan_warm_suffix
            def observe_plan(self, batches, left, prefix, anchor_id, continuity_source):
                assert prefix == ("a", "b") and continuity_source == ""
                result = original_plan(self, batches, left, prefix, anchor_id, continuity_source)
                planned_ranges.append(result)
                return result
            patch.setattr(composer_type, "plan_warm_suffix", observe_plan)
            patch.setattr(projection, "left_model_ids", forbidden)
        patch.setattr(store._records, "summary_presentation", forbidden)
        patch.setattr(store._records, "summary_identity", forbidden)
        patch.setattr(NativeSelectedTurn, "message_at", forbidden)
        patch.setattr(NativeSelectedTurn, "materialize", forbidden)
        patch.setattr(NativeActiveSelection, "projected_right", forbidden)
        patch.setattr(NativeProjectedMessages, "_settled", forbidden)
        patch.setattr(NativeRightMessages, "_materialize", forbidden)
        replay, dialect, shape = projection.compaction_replay(memory, llm_runtime=runtime,
            logical_scope_id="scope", preferred_endpoint_id="endpoint", include_active=True,
            active_turn_id="active", left_message_ids=("a", "b", "c", "d", "e"))
        assert replay is not None and dialect == "openai_automatic" and shape == "openai_response"
        assert replay.message_ids() == ("system", "a", "b", "c", "d", "e")
        if getattr(native_module, "HISTORY_WARM_SUFFIX_ENABLED", 0) == 2:
            assert planned_ranges == [((1, 1, 1), (2, 0, 2))]
        assert replay.native_history_projection.batches[0] is selection.batches[0]
        assert isinstance(replay.messages.right, NativeRightMessages)
        receipt = replay.messages.right.batch
        for pin, private in ((receipt.handle, False), (receipt.raw_handle, True)):
            status, detail, payload = native_module.read_compact_input(pin)
            assert status == 0, detail
            values = json.loads(payload)
            assert [value["message_id"] for value in values] == ["b", "c", "d", "e"]
            assert [value["prompt_region"] for value in values] == ["active_input", *(["active_dynamic"] * 3)]
            assert ("conversation_timestamp" in values[0]["metadata"]) is private
    store.clear()  # detached owner pins survive table replacement
    assert tuple(replay.messages) == (pre, a_settled, b_authored,
        *(replace(m, prompt_region=PromptRegionIR.ACTIVE_DYNAMIC) for m in (c, d, e)))


def test_native_warm_prefix_maps_cut_owned_summary_without_python_identity_mapping(native_module, table_factory, monkeypatch):
    from pal.llm.history_projection import HistoryProjection
    from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, PromptRegionIR, TextPartIR
    from pal.memory.native_selection import NativeSelectedTurn
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState
    if getattr(native_module, "HISTORY_WARM_SUFFIX_ENABLED", 0) != 2:
        pytest.skip("native combined prefix coverage required")
    store = L1TurnStore(table_factory=table_factory)
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    seed = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("summary"),), message_id="seed",
                        semantic_kind="runtime_context_summary")
    b, c = (LLMMessageIR(MessageRole.USER, (TextPartIR(x),), message_id=x) for x in ("b", "c"))
    store.append(L1TurnIR("summary", (seed,), L1TurnState.SETTLED))
    store.append(L1TurnIR("old", (b, c), L1TurnState.SETTLED))
    memory.history_root.promote()
    assert memory.history_root.left_contains_turn("summary")
    continuity = LLMMessageIR(MessageRole.USER, (TextPartIR("summary reference"),),
                              message_id="continuity:seed", prompt_region=PromptRegionIR.SETTLED_HISTORY,
                              semantic_kind="conversation_continuity", metadata={"continuity_id": "seed"})
    anchor = LLMRequestIR((continuity, b), (), GenerationPolicyIR(100), logical_scope_id="scope",
                          metadata={"continuity_id": "seed"})
    def forbidden(*_, **kw):
        pytest.fail("native prefix coverage used Python body or identity mapping")
    projection = HistoryProjection(None, [], forbidden,
        lambda _: {"capabilities": {"_pal_native_direct_projection": True}}, native_settled_projection=True)
    runtime = SimpleNamespace(prompt_cache_eligible_anchor_request=lambda **_: {
        "request": anchor, "anchor_message_id": "b", "dialect": "openai_automatic", "wire_shape": "openai_response"})
    with monkeypatch.context() as patch:
        patch.setattr(projection, "left_model_ids", forbidden)
        patch.setattr(store._records, "summary_presentation", forbidden)
        patch.setattr(store._records, "summary_identity", forbidden)
        patch.setattr(NativeSelectedTurn, "message_at", forbidden)
        patch.setattr(NativeSelectedTurn, "materialize", forbidden)
        replay, dialect, shape = projection.compaction_replay(memory, llm_runtime=runtime,
            logical_scope_id="scope", preferred_endpoint_id="endpoint", left_message_ids=("seed", "b", "c"))
        assert replay is not None and dialect == "openai_automatic" and shape == "openai_response"
        assert replay.message_ids() == ("continuity:seed", "b", "c")
        # A raw seed is not the cached model-view prefix.
        invalid_anchor = replace(anchor, messages=(seed, b))
        runtime.prompt_cache_eligible_anchor_request = lambda **_: {
            "request": invalid_anchor, "anchor_message_id": "b", "dialect": "openai_automatic", "wire_shape": "openai_response"}
        assert projection.compaction_replay(memory, llm_runtime=runtime, logical_scope_id="scope",
            preferred_endpoint_id="endpoint", left_message_ids=("seed", "b", "c")) == (None, "", "")


def test_native_history_range_contract_rejects_mismatched_and_out_of_bounds_pins(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.turn_ir import L1TurnState
    if not getattr(native_module, "HISTORY_RANGE_COMPOSITION_ENABLED", False):
        pytest.skip("native history range composition required")
    store = L1TurnStore(table_factory=table_factory)
    for turn_id, text in (("one", "original"), ("two", "different")):
        store.append(L1TurnIR(turn_id, (LLMMessageIR(MessageRole.USER, (TextPartIR(text),), message_id="same"),), L1TurnState.SETTLED))
    selected = store.select_native_history("")
    a, b = (batch.handle for batch in selected.batches)
    for rows in (((a, a, 1, 1, None),), ((a, b, 0, 1, None),),
                 ((a, a, 0, 1, None), (b, b, 0, 1, None))):
        result = native_module.compose_history_ranges(rows)
        assert result[0] != 0 and result[3] is None and result[4] is None
    for row in ((a, a, -1, 1, None), (a, a, 0, 1, "stable_system")):
        with pytest.raises((TypeError, ValueError, RuntimeError)):
            native_module.compose_history_ranges((row,))


def test_warm_range_composes_native_response_and_replay_without_python_body_read(native_module, table_factory, monkeypatch):
    from contextlib import closing
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from pal.llm.history_projection import HistoryProjection
    from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeHistoryRange,
        NativeRightMessages, NativeReplayPayload, NativeTerminalParts, PromptRegionIR, TextPartIR)
    from pal.llm.native_model_service import NativeComplete, NativeEndpointConfig, NativeFailure, NativeModelHost
    from pal.llm.serde import message_to_payload
    from pal.memory.turn_ir import L1TurnState
    if not getattr(native_module, "HISTORY_PINNED_RANGE_ENABLED", False):
        pytest.skip("native pinned history ranges required")
    seen = []
    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
            value = {"id": "provider-response", "model": "offline", "status": "completed",
                "output": [{"type": "message", "id": "answer", "role": "assistant", "status": "completed",
                    "content": [{"type": "output_text", "text": "kept native " * 1000}]}],
                "usage": {"input_tokens": 1, "output_tokens": 1}}
            body = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        def log_message(self, *_):
            pass
    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    question = LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="q")
    request = LLMRequestIR((question,), (), GenerationPolicyIR(100), logical_scope_id="scope")
    try:
        with closing(NativeModelHost(native_module)) as host:
            config = NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                "openai_response", "test", direct=True)
            stream = host.generate("endpoint", request, "a", stream=False, timeout_ms=3000, config=config)
            try:
                for _ in range(20):
                    terminal = host.next(stream.stream_id)
                    assert not isinstance(terminal, NativeFailure), terminal
                    if isinstance(terminal, NativeComplete):
                        break
                assert isinstance(terminal, NativeComplete)
            finally:
                host.close_stream(stream.stream_id)
        message = terminal.response.message
        assert isinstance(message.parts, NativeTerminalParts) and isinstance(message.replay.payload, NativeReplayPayload)
        assert message.native_response_pin is not None
        assert not message.parts.materialized and not message.replay.payload.materialized
        store = L1TurnStore(table_factory=table_factory)
        tail = LLMMessageIR(MessageRole.USER, (TextPartIR("continuation"),), message_id="next")
        store.append(L1TurnIR("next-turn", (tail,), L1TurnState.SETTLED))
        selection = store.select_native_history("")
        assert selection is not None
        composer = selection.batches[0].compose_ranges
        assert composer is not None and composer.supports_pinned_messages
        selected = NativeHistoryRange(selection.batches[0], 0, 1, PromptRegionIR.ACTIVE_DYNAMIC)
        expected_tail = replace(tail, prompt_region=PromptRegionIR.ACTIVE_DYNAMIC)
        variants = (message, replace(message, metadata={"conversation_timestamp": "private"},
            prompt_region=PromptRegionIR.ACTIVE_HISTORY), replace(message, replay=None),
            replace(message, parts=(TextPartIR("authored part"),)),
            replace(message, metadata={"conversation_timestamp": "private", "continuity_part_index": 0}))
        native_results = []
        ordinary_results = []
        def forbidden(*_):
            pytest.fail("native history composition read a compatibility body")
        with monkeypatch.context() as patch:
            patch.setattr(NativeTerminalParts, "_materialize", forbidden)
            patch.setattr(NativeReplayPayload, "_materialize", forbidden)
            if getattr(native_module, "MODEL_PINNED_MESSAGE_SLOTS_ENABLED", False):
                from pal.llm.native_model_invocation import NativeProjectionBridge, NativeRouteAdmission, NativeRouteReason, _measured_layout
                from pal.llm.native_model_service import NativeBudgetLimits, NativeBudgetError
                from pal.llm.endpoint_spec import LLMEndpointSpec
                from pal.llm.runtime import EndpointResolver, LLMRuntime
                from pal.llm.transport import DirectEndpointTransport
                from tests.test_model_switch import endpoint
                from tests.test_llm_runtime_ir import _Invoker, _Settings
                ep = endpoint("endpoint", "offline", provider="test", transport="http", wire_shape="openai_response",
                    base_url=config.base_url, capabilities_blob={}, supports_response_continuation=False)
                binding = DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(ep)
                runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), _Settings(), endpoint_invoker=_Invoker())
                active_record = store.begin("active", user_message=question)
                active = store.native_active_projection(active_record)
                assert active is not None
                pinned_right = NativeRightMessages(active.batch, (message, tail), forbidden)
                stable_surface = (replace(question, prompt_region=PromptRegionIR.SETTLED_HISTORY),
                    replace(message, prompt_region=PromptRegionIR.SETTLED_HISTORY), tail)
                with closing(NativeModelHost(native_module)) as model_host:
                    model_host.mount(config)
                    for surface in ((question, message, tail), pinned_right, stable_surface):
                        source_request = replace(request, messages=surface, model_hint="offline")
                        policy = runtime._compile_native_generation_policy(LLMEndpointSpec.from_value(ep), source_request.policy,
                            source_request, model_host.compile_policy, check_replay=False)
                        source_request = replace(source_request, policy=policy)
                        assert NativeRouteAdmission.select(binding, source_request, shape_policy=True) is NativeRouteReason.DIRECT
                        raw = model_host._budget_value("endpoint", "scope", "", source_request)
                        typed = model_host._budget_value("endpoint", "scope", "", source_request, typed_surface=True)
                        assert len(typed[5]) == 8 and typed[5][1]
                        assert model_host._require().measure_budget(raw) == model_host._require().measure_budget(typed)
                        # A forged position is rejected before any provider call.
                        bad_slots = ((999, message.message_id, typed[5][1][0][2]),)
                        bad = (*typed[:5], (typed[5][0], bad_slots, *typed[5][2:]), *typed[6:])
                        with pytest.raises(NativeBudgetError):
                            model_host._budget_receipt(model_host._require().measure_budget(bad))
                        bridge = NativeProjectionBridge(model_host, direct=True)
                        wire_req, left = bridge.prepare("endpoint", source_request)
                        if surface is stable_surface:
                            assert left is not None and left.count == 2
                            alias = replace(source_request, messages=(stable_surface[0], replace(stable_surface[1]), tail))
                            assert bridge.prepare("endpoint", alias)[1] == left
                        else:
                            assert left is None
                        direct = model_host.generate("endpoint", wire_req, "ordinary", stream=False, timeout_ms=3000, config=config, left=left)
                        try:
                            for _ in range(20):
                                result = model_host.next(direct.stream_id)
                                assert not isinstance(result, NativeFailure), result
                                if isinstance(result, NativeComplete): break
                            assert isinstance(result, NativeComplete)
                        finally:
                            model_host.close_stream(direct.stream_id)
                        ordinary_results.append((source_request, seen[-1]))
                        budget = model_host.measure_budget("endpoint", "scope", "", source_request,
                            limits=NativeBudgetLimits(100000, 0, 100, 0, 90000, 90000, False, True, False), retain_generate=True)
                        assert budget.generation_input is not None
                        left, layout = _measured_layout("endpoint", source_request, bridge)
                        retained = model_host.generate("endpoint", source_request, "retained", stream=False, timeout_ms=3000,
                            config=config, generation_input=budget.generation_input, left=left, layout=layout)
                        try:
                            for _ in range(20):
                                result = model_host.next(retained.stream_id)
                                assert not isinstance(result, NativeFailure), result
                                if isinstance(result, NativeComplete): break
                            assert isinstance(result, NativeComplete)
                        finally:
                            model_host.close_stream(retained.stream_id)
                        ordinary_results.append((source_request, seen[-1]))
                assert not pinned_right.materialized
            for anchor_message in variants:
                anchor = replace(request, messages=(anchor_message,))
                from pal.llm.ir import request_has_image_input
                assert not request_has_image_input(anchor)
                out = HistoryProjection._attach_native_suffix(anchor, [(selected, lambda: (expected_tail,))], ())
                assert out is not None and isinstance(out.messages, NativeRightMessages)
                assert out.message_ids() == (anchor_message.message_id, "next")
                assert not out.messages.materialized
                native_results.append(out)
            assert not message.parts.materialized and not message.replay.payload.materialized
            # Exercise the actual warm eligibility and coverage path, using
            # the native response pin to publish the live L1 record as well.
            from pal.memory.contracts import L1CloseKind
            from pal.memory.native_selection import NativeSelectedTurn
            from pal.memory.service import InMemoryL1Store, MemoryService
            live_store = L1TurnStore(table_factory=table_factory)
            memory = MemoryService(l1_store=InMemoryL1Store(live_store))
            memory.begin_l1_turn("first", user_message=question)
            assert memory.stream_native_response("first", message)
            assert memory.publish_native_l1_close("first", L1CloseKind.SETTLE)
            live_store.append(L1TurnIR("second", (tail,), L1TurnState.SETTLED))
            anchor = replace(request, messages=(question, message))
            runtime = SimpleNamespace(prompt_cache_eligible_anchor_request=lambda **_: {
                "request": anchor, "anchor_message_id": message.message_id,
                "dialect": "openai_automatic", "wire_shape": "openai_response"})
            projection = HistoryProjection(None, [], forbidden,
                lambda _: {"capabilities": {"_pal_native_direct_projection": True}}, native_settled_projection=True)
            patch.setattr(NativeSelectedTurn, "message_at", forbidden)
            patch.setattr(NativeSelectedTurn, "materialize", forbidden)
            replay, dialect, shape = projection.compaction_replay(memory, llm_runtime=runtime,
                logical_scope_id="scope", preferred_endpoint_id="endpoint", include_active=False,
                active_turn_id="", left_message_ids=(question.message_id, message.message_id, tail.message_id))
            assert replay is not None and isinstance(replay.messages, NativeRightMessages)
            assert replay.message_ids() == (question.message_id, message.message_id, tail.message_id)
            assert (dialect, shape) == ("openai_automatic", "openai_response")
            # Direct Portal admission must not substitute an unrelated response
            # or ignore a conflicting authored part/replay binding.
            from pal.llm.native_model_invocation import _sanitize_message
            from pal.memory.native_turn_storage import _pinned_history_wire
            shell = _pinned_history_wire(message, _sanitize_message(message, marker_evidence=True))
            assert shell is not None
            for field, bad in (("message_id", "forged"), ("parts", [{"kind": "text", "text": "wrong"}])):
                raw = json.loads(shell[1]); raw[field] = bad
                refused = native_module.compose_history_ranges(((shell[0], json.dumps(raw), shell[2]),))
                assert refused[0] != 0 and refused[3] is None and refused[4] is None
            raw = json.loads(shell[1]); raw["replay"]["model_id"] = "wrong"
            refused = native_module.compose_history_ranges(((shell[0], json.dumps(raw), shell[2]),))
            assert refused[0] != 0 and refused[3] is None and refused[4] is None
        from pal.llm.native_model_invocation import _sanitize_message
        from pal.llm.ir import WireShape
        from tests.isolated_demo.developer.test_native_lr_projection import expected
        for wire_req, actual in ordinary_results:
            oracle_messages = ((question, *wire_req.messages.tail) if isinstance(wire_req.messages, NativeRightMessages)
                               else tuple(wire_req.messages))
            assert actual == expected(WireShape.OPENAI_RESPONSE, replace(wire_req, messages=oracle_messages))
        for anchor_message, out in zip(variants, native_results, strict=True):
            for pin, expected_message in ((out.messages.batch.raw_handle, anchor_message),
                                          (out.messages.batch.handle, _sanitize_message(anchor_message, marker_evidence=True))):
                status, detail, payload = native_module.read_compact_input(pin)
                assert status == 0, detail
                assert json.loads(payload) == [message_to_payload(expected_message), message_to_payload(expected_tail)]
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_local_channel_and_context_metadata_keep_native_active_projection(native_module, table_factory):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR, PromptRegionIR
    from pal.memory.turn_ir import L1TurnIR, L1TurnStore, L1TurnState
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("hello"),), message_id="u",
        metadata={"from_user_id": "legacy", "source_metadata": {"channel": "local"}})
    context = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("current instruction"),),
        message_id="c", semantic_kind="pal_prompt_context",
        metadata={"pal_authored": True, "scope_turn_id": "turn", "context_key": "runtime:state",
                  "context_kind": "state", "source_revision": 1, "withdrawn": False, "context_action": "replace"})
    checklist = LLMMessageIR(MessageRole.USER, (TextPartIR("Checklist: 1 unfinished step."),),
        message_id="fact", semantic_kind="pal_prompt_context", metadata={"pal_authored": True,
        "history_fact": "checklist", "scope_turn_id": "turn", "context_kind": "fact",
        "checklist_active": True, "remaining": ["step"], "remaining_count": 1})
    artifact = LLMMessageIR(MessageRole.USER, (TextPartIR("background observation"),),
        message_id="observation:1", semantic_kind="runtime_context_artifact",
        metadata={"source": "background", "session_id": 42, "event_id": "observation:1",
                  "origin_turn": "prior", "event_kind": "terminal", "delivery_failed": False,
                  "result_snapshots": [], "observation_id": "observation:1", "source_revision": 1,
                  "opening_turn_id": "prior"})
    store = L1TurnStore(table_factory=table_factory)
    turn = L1TurnIR("turn", (user, context, checklist, artifact))
    store.append(turn)
    selected = store.native_active_projection(turn)
    assert selected is not None and selected.batch.message_ids == ("u", "c", "fact", "observation:1")
    assert tuple(m.metadata for m in selected.projected_right()) == tuple(m.metadata for m in turn.messages)
    assert not selected.batch.facts.compact_scope_clean
    from pal.llm.ir import NativeRightMessages, LLMRequestIR, GenerationPolicyIR
    from pal.llm.compaction_engine import _replay_scope_safe
    request = LLMRequestIR(NativeRightMessages(selected.batch, (), selected.projected_right),
                           (), GenerationPolicyIR(128))
    assert not _replay_scope_safe(request, preserve_turn_scoped=False)
    settled = replace(turn, revision=1, state=L1TurnState.SETTLED)
    store.replace(settled)
    batch = store.native_projection_batch(settled)
    assert batch is not None and batch.message_ids == ("u", "fact", "observation:1")
    assert store.get("turn").messages == turn.messages


@pytest.mark.parametrize("change", ["ordinary_user", "assistant", "unknown", "invalid_wire"])
def test_native_history_owner_metadata_does_not_change_semantic_admission(table_factory, change):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.turn_ir import L1TurnIR, L1TurnStore
    artifact = LLMMessageIR(MessageRole.USER, (TextPartIR("observation"),),
        message_id="observation", semantic_kind="runtime_context_artifact", metadata={"source": "background"})
    if change == "ordinary_user":
        artifact = replace(artifact, semantic_kind="user_request")
    elif change == "assistant":
        artifact = replace(artifact, role=MessageRole.ASSISTANT)
    elif change == "invalid_wire":
        artifact = replace(artifact, metadata={"preserve_replay_for_output_recovery": True})
    else:
        artifact = replace(artifact, metadata={"source": "background", "new_owner_field": True})
    store = L1TurnStore(table_factory=table_factory)
    turn = L1TurnIR("turn", (artifact,))
    store.append(turn)
    selection = store.native_active_projection(turn)
    if change in ("assistant", "invalid_wire"):
        assert selection is None
    else:
        assert selection is not None
        assert store.get("turn").messages == turn.messages


@pytest.mark.parametrize("eligible", [False, True])
@pytest.mark.parametrize("typed_hooks", [False, True])
def test_native_legacy_anchor_binding_matches_portable_without_history_materialization(native_module, table_factory, monkeypatch,
                                                                                       eligible, typed_hooks):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.turn_ir import L1TurnState
    if getattr(native_module, "HISTORY_CONTINUITY_ANCHOR_ENABLED", 0) != 1:
        pytest.skip("native continuity anchor contract required")
    def m(identity, role=MessageRole.USER, kind=""):
        return LLMMessageIR(role, (TextPartIR(identity),), message_id=identity, semantic_kind=kind)
    seed = m("seed", MessageRole.ASSISTANT, "runtime_context_summary")
    ignored, first, later, transient = (m(x) for x in ("ignored", "first", "later", "transient"))
    context = m("context", kind="pal_prompt_context")
    rows = (L1TurnIR("summary", (seed,), L1TurnState.SETTLED),
            L1TurnIR("old", (ignored, context, first), L1TurnState.SETTLED),
            L1TurnIR("later", (later,)))
    direct, portable = L1TurnStore(table_factory=table_factory), L1TurnStore()
    for row in rows:
        direct.append(row)
        portable.append(row)
    visible = [transient, context, later, first] if eligible else [transient, context]
    expected = portable.project_continuity(visible)
    expected_anchor = "first" if eligible else "continuity:seed"
    assert portable.continuity.anchor == expected_anchor
    initial = direct.continuity_identity
    assert direct.continuity is not None and not direct.continuity.anchor
    observed = []
    def forbidden(*_, **kw):
        pytest.fail("native anchor binding materialized the history or used the wrong observer")
    if typed_hooks:
        direct.add_change_listener(forbidden, validate=forbidden,
            validate_references=lambda turn, facts: observed.append(("validate", turn)),
            changed_references=lambda turn, facts: observed.append(("changed", turn)))
    else:
        def validate(rows):
            assert len(rows) == 1 and rows[0].metadata["continuity_anchor"] == expected_anchor
            observed.append(("validate", rows[0].turn_id))
        def changed(old, new):
            assert len(old) == len(new) == 1 and old[0].revision + 1 == new[0].revision
            assert new[0].metadata["continuity_anchor"] == expected_anchor
            observed.append(("changed", new[0].turn_id))
        direct.add_change_listener(changed, validate=validate)
    get = direct.get
    with monkeypatch.context() as patch:
        patch.setattr(L1TurnStore, "turns", property(forbidden))
        if typed_hooks:
            patch.setattr(direct, "get", forbidden)
        else:
            def summary_only(turn_id):
                assert turn_id == "summary"
                return get(turn_id)
            patch.setattr(direct, "get", summary_only)
        assert direct.project_continuity(visible) == expected
        assert direct.continuity.anchor == expected_anchor
        committed = direct.continuity_identity
        assert committed[:2] == initial[:2] and committed[2] != initial[2]
        assert direct.project_continuity(visible) == expected
        assert direct.continuity_identity == committed
    assert observed == [("validate", "summary"), ("changed", "summary")]
    assert direct.get("summary") == portable.get("summary")
    with pytest.raises(NativeTurnTableError) as stale:
        direct._records.prepare_continuity_anchor(initial, ("later",), references=False)
    assert stale.value.code == TableCode.STALE
    unchanged = direct._records.prepare_continuity_anchor(committed, ("later",), references=False)
    assert unchanged.anchor == expected_anchor and unchanged.token == committed[2] and unchanged.mutation is None


@pytest.mark.parametrize("typed_hooks", [False, True])
def test_native_legacy_anchor_binding_aborts_before_observer_refusal(native_module, table_factory, typed_hooks):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.turn_ir import L1TurnState
    if getattr(native_module, "HISTORY_CONTINUITY_ANCHOR_ENABLED", 0) != 1:
        pytest.skip("native continuity anchor contract required")
    store = L1TurnStore(table_factory=table_factory)
    seed = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("old summary"),), message_id="seed",
                        semantic_kind="runtime_context_summary")
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="user")
    store.append(L1TurnIR("summary", (seed,), L1TurnState.SETTLED))
    store.append(L1TurnIR("later", (user,)))
    before = store.continuity_identity
    def reject(*_):
        raise ValueError("observer refusal")
    def forbidden(*_):
        pytest.fail("unpublished anchor notified observer")
    if typed_hooks:
        store.add_change_listener(forbidden, validate_references=reject, changed_references=forbidden)
    else:
        store.add_change_listener(forbidden, validate=reject)
    with pytest.raises(ValueError, match="observer refusal"):
        store.project_continuity([user])
    assert store.continuity_identity == before and not store.continuity.anchor
    assert "continuity_anchor" not in store.get("summary").metadata
    assert store._records._native.prepare_continuity_anchor((before[0], before[1], before[2], None, False))[0][0] == TableCode.INVALID
    assert store.continuity_identity == before
    store.remove_change_listener(forbidden)
    assert store.project_continuity([user])[0].metadata["continuity_id"] == "seed"
    assert store.continuity.anchor == "user"


def test_native_summary_identity_is_published_by_table_not_python_view(table_factory, monkeypatch):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.turn_ir import L1TurnState
    from pal.memory.turn_storage import TurnChange

    def seed(turn_id, source, body, revision=0):
        return L1TurnIR(turn_id, (LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR(body),),
            message_id=source, semantic_kind="runtime_context_summary"),), L1TurnState.SETTLED, revision=revision)

    store = L1TurnStore(table_factory=table_factory)
    first = seed("first", "s1", "first summary")
    second = seed("second", "s2", "second summary")
    store.append(first)
    store.append(second)
    original = store.continuity
    assert original is not None and original.source_id == "s1"
    assert store.summary_turn_id == "first"
    identity = store._records.summary_identity()
    assert identity[:2] == ("first", "s1")
    with monkeypatch.context() as patch:
        def forbidden(*args, **kwargs):
            pytest.fail("unchanged summary identity materialized its record")
        patch.setattr(store._records, "get", forbidden)
        assert store.continuity is original
        assert store.summary_turn_id == "first"

    # Actual native publication, without updating a Python L1TurnStore cache.
    changed = seed("first", "s3", "updated", revision=1)
    with store._records.prepare(TurnChange.REPLACE, (changed,)) as prepared:
        assert store.continuity is original
        prepared.publish()
    assert store._records.summary_identity()[:2] == ("first", "s3")
    with monkeypatch.context() as patch:
        patch.setattr(store._records, "get", forbidden)
        assert store.continuity.source_id == "s3"
        assert store.continuity.entry.summary == "updated"
    with store._records.prepare(TurnChange.REPLACE_ALL, (second, changed)) as prepared:
        assert store.summary_turn_id == "first"
        prepared.publish()
    assert store.summary_turn_id == "second"
    assert store.continuity.source_id == "s2"
    store.replace_all(())
    assert not store.summary_turn_id and store.continuity is None


@pytest.mark.parametrize("body", ["  中文摘要　", "<conversation_summary>old</conversation_summary>", "<compact_context>old</compact_context>"])
def test_native_summary_presentation_matches_portable_record_without_decoding_turn(table_factory, monkeypatch, body):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.continuity import Continuity
    from pal.memory.turn_ir import L1TurnState
    from pal.memory.turn_storage import TurnChange

    message = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR(body),), message_id="summary",
        semantic_kind="runtime_context_summary", metadata={
            "summary": {"summary": ["legacy", True], "search_text": {"key": 42}},
            "provider_response_metadata": {"diagnostic": "local"},
        })
    original = L1TurnIR("seed", (message,), L1TurnState.SETTLED,
                       metadata={"continuity_anchor": {"old": 3}})
    expected = Continuity.from_message(message, original.metadata)
    store = L1TurnStore(table_factory=table_factory)
    with store._records.prepare(TurnChange.APPEND, (original,)) as prepared:
        prepared.publish()
    def forbidden(*args, **kwargs):
        pytest.fail("native summary view materialized the full turn")
    monkeypatch.setattr(store._records, "get", forbidden)
    assert store.continuity == expected
    assert "provider_response_metadata" not in store.continuity.entry.payload


@pytest.mark.parametrize("preserve_scoped", [False, True])
def test_native_history_pack_observes_summary_identity_without_presentation(table_factory, monkeypatch, preserve_scoped):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.contracts import MemoryPackRequest
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnState
    from pal.memory.turn_storage import TurnChange

    def seed(source, revision):
        return L1TurnIR("seed", (LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR(source),),
            message_id=source, semantic_kind="runtime_context_summary"),), L1TurnState.SETTLED, revision=revision)

    store = L1TurnStore(table_factory=table_factory)
    memory = MemoryService(l1_store=InMemoryL1Store(store), l2_store=None)
    query = MemoryPackRequest(native_history_projection=True, include_l1_recent_context=False,
                              include_summary_presentation=False, preserve_scoped_instructions=preserve_scoped)
    with store._records.prepare(TurnChange.APPEND, (seed("first", 0),)) as prepared:
        prepared.publish()

    def forbidden(*args, **kwargs):
        pytest.fail("identity-only history pack materialized the frozen summary")

    with monkeypatch.context() as patch:
        patch.setattr(store._records, "summary_presentation", forbidden)
        patch.setattr(store._records, "summary_identity", forbidden)
        first = memory.build_pack(query)
        assert first.current_summary is None and first.metadata["continuity_id"] == "first"
        assert first.l1_turns.continuity_id == "first"
        assert memory.build_pack(query).l1_turns is first.l1_turns
        with store._records.prepare(TurnChange.REPLACE, (seed("second", 1),)) as prepared:
            assert memory.build_pack(query).metadata["continuity_id"] == "first"
            prepared.publish()
        after = memory.build_pack(query)
        assert after.current_summary is None and after.metadata["continuity_id"] == "second"
        assert after.l1_turns.continuity_id == "second" and first.l1_turns.continuity_id == "first"
        assert memory.build_pack(query).l1_turns is after.l1_turns
    # Public presentation keeps the existing exact summary contract.
    normal = memory.build_pack(MemoryPackRequest(native_history_projection=True, include_l1_recent_context=False))
    assert normal.metadata["continuity_id"] == "second"
    assert normal.current_summary is not None and normal.current_summary.rendered == "second"
    store.replace_all(())
    with monkeypatch.context() as patch:
        patch.setattr(store._records, "summary_presentation", forbidden)
        patch.setattr(store._records, "summary_identity", forbidden)
        assert memory.build_pack(query).metadata["continuity_id"] == ""
