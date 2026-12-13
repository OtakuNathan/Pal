from __future__ import annotations

from dataclasses import replace
from types import SimpleNamespace

import pytest

from pal.core.turns import TurnContinuation
from pal.identity.prompt import IdentityPromptFragmentProvider
from pal.llm.contracts import LLMMetadata
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.llm.serde import message_to_payload
from pal.memory.capabilities import register_with_core as register_memory
from pal.memory.contracts import L2Entry
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnStore
from pal.memory.turn_storage import L1TurnProtocolError
from pal.shared.prompting import PromptAssemblyContext
from pal.shared.json_values import thaw_json
from tests.core_factory import build_core
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.llm_fakes import scripted_llm


@pytest.fixture(params=["portable", "native"])
def make_memory(request):
    if request.param == "portable":
        return MemoryService
    module = request.getfixturevalue("native_module")
    if not getattr(module, "HISTORY_PREAMBLE_ENABLED", False):
        pytest.skip("native L1 frozen preamble required")
    from pal.memory.history_owner import native_history_owner_factory
    table = native_turn_table_factory(module)
    owner = native_history_owner_factory(module)
    return lambda: MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=table)), history_owner_factory=owner)


def test_frozen_epoch_reads_no_history_and_refuses_conflicting_publication(make_memory, monkeypatch):
    memory = make_memory()
    memory.begin_l1_turn("first", user_text="request")
    stable = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("old"),), message_id="system")
    frozen, _ = memory.prepare_l1_prompt_context("first", [stable], [], boundary="a", freeze_preamble=True)
    assert frozen == (stable,)
    store = memory.l1_store.turns
    monkeypatch.setattr(store._records, "get", lambda *_: pytest.fail("preamble lookup scanned history"))
    assert memory.frozen_preamble() == frozen
    assert memory.frozen_preamble() == frozen
    monkeypatch.undo()
    turn = memory.active_l1_turn("first")
    metadata = thaw_json(turn.metadata)
    changed = replace(stable, parts=(TextPartIR("changed"),))
    metadata["prompt_context_state"]["stable"] = [message_to_payload(changed)]
    with pytest.raises(L1TurnProtocolError):
        store.replace_all((replace(turn, metadata=metadata),))
    assert memory.frozen_preamble() == frozen


def test_persona_activates_only_after_committed_compact_and_restores(make_memory, monkeypatch, request):
    memory = make_memory()
    core = build_core()
    register_memory(core.context, memory)
    from pal.identity.service import IdentityService
    from pal.identity.native_projection import NativeIdentityProjection

    current = SimpleNamespace(persona_id="default", display_name="Original Name", core_policy=["Original Policy"],
                              language="Original Language", vibe="", tone="")
    repository = SimpleNamespace(get_persona=lambda: current, get_user_preferences=lambda: None)
    owner = None if make_memory is MemoryService else NativeIdentityProjection(request.getfixturevalue("native_module"))
    identity = IdentityService(repository, native_projection=owner)
    core.context.prompt_fragment_registry.register(IdentityPromptFragmentProvider(identity))
    core.context.port_registry["llm:llm"] = scripted_llm(metadata=lambda **_: LLMMetadata(endpoint_id="e", model_id="m"))

    def build(turn_id):
        request = core.turn_executor.build_turn_prompt(TurnContinuation(turn_id, iter(()), "request"),
            PromptAssemblyContext(), max_output_tokens=128)
        return request.messages

    def text(messages):
        return "\n".join(message.text for message in messages)

    try:
        memory.begin_l1_turn("old", user_text="request")
        original = build("old")
        assert "Original Name" in text(original) and "Original Language" in text(original)
        current.display_name = "Pending Name"
        current.core_policy = ["Pending Policy"]
        current.language = "Pending Language"
        identity.refresh_projection()
        with monkeypatch.context() as patch:
            patch.setattr(core.prompt_compiler, "_render_system_blocks", lambda *a: pytest.fail("warm epoch re-rendered stable system"))
            changed = build("old")
        assert "Original Name" in text(changed) and "Pending Name" not in text(changed)
        assert "Pending Language" not in text(changed)
        memory.upsert_l1_assistant("old", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),)))
        memory.settle_l1_turn("old")
        memory.history_root.promote()
        memory.begin_l1_turn("fresh", user_text="next")
        assert "Pending Name" not in text(build("fresh"))
        frozen = memory.frozen_preamble()
        saved = MemoryRuntimeStatePort(memory).snapshot_state()
        restored = make_memory()
        port = MemoryRuntimeStatePort(restored)
        port.install_prepared_state(port.prepare_restore_state(saved))
        assert restored.frozen_preamble() == frozen
        memory.begin_left_compaction("cancel", reason="manual")
        memory.history_root.cancel("cancel", reason="cancelled")
        assert memory.frozen_preamble() == frozen
        assert "Pending Name" not in text(build("fresh"))
        memory.begin_left_compaction("commit", reason="manual")
        memory.compact_left("commit", L2Entry(entry_id="seed", kind="summary", scope="session",
            title="Summary", summary="done", rendered="done"))
        assert memory.frozen_preamble() is None
        new = build("fresh")
        assert "Pending Name" in text(new) and "Pending Language" in text(new)
        assert "Original Name" not in text(new)
    finally:
        core.close()


def test_dynamic_instruction_change_is_not_mistaken_for_frozen_prefix(make_memory):
    memory = make_memory()
    stable = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("Original plugin guidance"),), message_id="developer")
    key = "instruction:plugin:operating_guidance:Guide"
    def candidate(content):
        return {"key": key, "role": "developer", "title": "Guide", "content": content, "instruction": True}
    memory.begin_l1_turn("first", user_text="request")
    preamble, first = memory.prepare_l1_prompt_context("first", [stable], [candidate("Original plugin guidance")],
                                                       boundary="same", freeze_preamble=True)
    assert preamble == (stable,)
    assert not any("Original plugin guidance" in m.text for m in first.messages)
    memory.upsert_l1_assistant("first", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),)))
    memory.settle_l1_turn("first")
    memory.begin_l1_turn("next", user_text="next")
    newer = replace(stable, parts=(TextPartIR("Updated plugin guidance"),))
    preamble, second = memory.prepare_l1_prompt_context("next", [newer], [candidate("Updated plugin guidance")],
                                                        boundary="same", freeze_preamble=True)
    assert preamble == (stable,)
    assert any("Updated plugin guidance" in message.text for message in second.messages)
    _, third = memory.prepare_l1_prompt_context("next", [newer], [candidate("Updated plugin guidance")],
                                                 boundary="same", freeze_preamble=True)
    assert third.revision == second.revision


@pytest.mark.parametrize("metadata,plain,wire", [
    ({}, True, True),
    ({"conversation_origin": "system", "conversation_timestamp": "recorded"}, True, True),
    ({"pal_effort_update": {"previous": "low"}}, False, True),
    # Trusted owner-only annotations survive history but are not wire features.
    ({"extension_owned": "semantic"}, True, True),
])
def test_native_preamble_pin_survives_epoch_replacement(native_module, metadata, plain, wire):
    from pal.llm.ir import GenerationPolicyIR, LLMRequestIR, NativeHistoryProjection, NativeProjectedMessages, PromptRegionIR
    from pal.llm.native_model_service import NativeModelHost

    if not getattr(native_module, "HISTORY_PREAMBLE_BATCH_ENABLED", False):
        pytest.skip("native preamble batch required")
    store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    message = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("big system 中文" * 50),),
        message_id="system", prompt_region=PromptRegionIR.STABLE_SYSTEM, metadata=metadata)
    memory.begin_l1_turn("t", user_text="original")
    stable, _ = memory.prepare_l1_prompt_context_record("t", [message], [], boundary="b", freeze_preamble=True)
    pin = memory.frozen_preamble_value().native
    assert pin.messages is stable and pin.plain_instruction is plain
    assert pin.messages[0].metadata == message.metadata
    assert (pin.wire_handle is not None) is wire
    r = (LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="q", prompt_region=PromptRegionIR.ACTIVE_INPUT),)
    host = NativeModelHost(native_module)
    try:
        view = NativeProjectedMessages(stable, (), r, lambda: ())
        recipe = NativeHistoryProjection(len(stable), (), view, pin)
        request = LLMRequestIR(view, (), GenerationPolicyIR(128), native_history_projection=recipe)
        compatibility = replace(request, native_history_projection=replace(recipe, frozen_preamble=None))
        value = host._budget_value("ep", "s", "b", request)
        assert value[3] == "[]" and value[4] == (pin.handle,)
        measured = host.measure_budget("ep", "s", "b", request)
        expected = host.measure_budget("ep", "other", "b", compatibility)
        assert measured == expected
        with pytest.raises(ValueError, match="does not own"):
            replace(recipe, source_messages=NativeProjectedMessages((replace(message),), (), r, lambda: ()))
        token = host.synchronize_left("ep", "s", pin, ()) if wire else None
        store.replace_all(())
        assert memory.frozen_preamble_value() is None
        assert host.measure_budget("ep", "s", "b", request).estimate == expected.estimate
        if token is not None:
            assert host.synchronize_left("ep", "s", pin, (), base=token) == token
    finally:
        host.close()
