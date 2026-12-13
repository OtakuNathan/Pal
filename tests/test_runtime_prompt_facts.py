from types import SimpleNamespace
from dataclasses import replace

import pytest

from pal.checklist.capabilities import ChecklistIntrospectionProvider
from pal.checklist.prompt import ChecklistPromptFragmentProvider
from pal.checklist.service import ChecklistService
from pal.core.turns import TurnContinuation
from pal.execution.contracts import CapabilityCall
from pal.identity.prompt import IdentityPromptFragmentProvider
from pal.llm.contracts import LLMMetadata
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR, WireShape
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext
from pal.memory.capabilities import register_with_core as register_memory
from pal.memory.context_view import projected_messages
from pal.memory.contracts import L2Entry
from pal.memory.prompt_context import prepare_context, legacy_dated_preamble
from pal.llm.serde import message_from_payload, message_to_payload
from pal.shared.json_values import thaw_json
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import MemoryService
from pal.memory.turn_ir import L1TurnIR
from pal.shared import PromptAssemblyContext
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
from tests.core_factory import build_core
from tests.llm_fakes import scripted_llm


def append(turn, **options):
    frozen, added, state = prepare_context(turn, [], [], **options)
    return turn.append_prompt_contexts(added, state), added


def commit_tool(turn, name, args, result):
    call = ToolCallIR(name, name, args)
    turn = turn.upsert_assistant(LLMMessageIR(MessageRole.ASSISTANT, (call,)))
    return turn.append_tool_result(ToolResultIR(name, name, result.llm_text,
                                               structured=result.structured))


def test_checklist_real_tool_results_and_missing_plan_recovery():
    service = ChecklistService()
    provider = ChecklistIntrospectionProvider(service)
    plan = [{"step": "first"}, {"step": "second"}]
    turn = L1TurnIR.begin("old", user_text="work")
    turn, _ = append(turn, checklist={"active": False, "remaining": []})
    turn = commit_tool(turn, "upsert_checklist", {"plan": plan},
                       provider.upsert(CapabilityCall("upsert_checklist", {"plan": plan})))
    state = {"active": True, "remaining": ["first", "second"]}
    turn, added = append(turn, checklist=state)
    assert not added
    turn = commit_tool(turn, "complete_checklist_step", {"step": "first"},
                       provider.check(CapabilityCall("complete_checklist_step", {"step": "first"})))
    state = {"active": True, "remaining": ["second"]}
    turn, added = append(turn, checklist=state)
    assert not added
    settled = turn.settle()
    new = L1TurnIR.begin("new", user_text="resume")
    new, added = append(new, checklist=state, settled_history=projected_messages(settled, settled=True))
    assert len(added) == 1 and "second" not in added[0].text
    for _ in range(50):
        new, added = append(new, checklist=state, settled_history=projected_messages(settled, settled=True))
        assert not added
    new, added = append(new, checklist=state, boundary="compacted")
    assert len(added) == 1 and "- second" in added[0].text and "first" not in added[0].text
    new, added = append(new, checklist=state, boundary="compacted")
    assert not added
    new, added = append(new, checklist={"active": False, "remaining": []}, boundary="compacted")
    assert len(added) == 1 and "closed" in added[0].text
    new, added = append(new, checklist={"active": False, "remaining": []}, boundary="compacted")
    assert not added


def add_legacy_date_pin(memory, turn_id, date="2026-11-26"):
    """Model a persisted pre-upgrade prompt without reintroducing its renderer."""
    active = memory.active_l1_turn(turn_id)
    state = thaw_json(active.metadata["prompt_context_state"])
    stable = [message_from_payload(message) for message in state["stable"]]
    indexes = [i for i, message in enumerate(stable) if message.role == MessageRole.DEVELOPER]
    date_text = f"UTC context date: {date}"
    if indexes:
        i = indexes[-1]
        stable[i] = replace(stable[i], parts=(*stable[i].parts, TextPartIR("\n\n" + date_text)))
    else:
        stable.append(LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR(date_text),)))
    state["stable"] = [message_to_payload(message) for message in stable]
    state.pop("preamble_epoch", None)
    state["date_pin"] = {"epoch": [memory.history_root.incarnation, memory.history_root.left_generation],
                         "date": date}
    memory.append_l1_prompt_contexts(turn_id, (), state, expected_revision=active.revision)
    return tuple(stable)


def test_legacy_preamble_survives_restore_and_cancel_but_retires_on_compact():
    memory = MemoryService()
    memory.begin_l1_turn("old", user_text="long task")
    memory.prepare_l1_prompt_context("old", [], [], boundary="old")
    dated = add_legacy_date_pin(memory, "old")
    memory.upsert_l1_assistant("old", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),)))
    memory.settle_l1_turn("old")
    memory.history_root.promote()
    saved = MemoryRuntimeStatePort(memory).snapshot_state()
    restored = MemoryService()
    restore = MemoryRuntimeStatePort(restored)
    restore.install_prepared_state(restore.prepare_restore_state(saved))
    assert legacy_dated_preamble(restored) == dated
    restored.begin_left_compaction("cancel", reason="manual")
    restored.history_root.cancel("cancel", reason="cancelled")
    assert legacy_dated_preamble(restored) == dated
    restored.begin_left_compaction("commit", reason="manual")
    restored.compact_left("commit", L2Entry(entry_id="seed", kind="summary", scope="session",
                                            title="Summary", summary="done", rendered="done"))
    assert not legacy_dated_preamble(restored)


def test_date_retirement_leaves_live_prefix_unchanged_and_creates_no_new_date():
    core = build_core()
    memory = MemoryService()
    register_memory(core.context, memory)
    core.context.prompt_fragment_registry.register(IdentityPromptFragmentProvider(
        SimpleNamespace(native_prompt_supported=False, get_persona=lambda: None, get_preferences=lambda: None)))
    facts = LLMMetadata(endpoint_id="sol", model_id="gpt-6.2-sol", supports_suffix_instructions=True)
    core.context.port_registry["llm:llm"] = scripted_llm(metadata=lambda **_: facts)
    def build(turn_id):
        return core.turn_executor.build_turn_prompt(TurnContinuation(turn_id, iter(()), "request"),
            PromptAssemblyContext(metadata={"prompt_utc_date": "2026-11-29"}), max_output_tokens=128)
    memory.begin_l1_turn("old", user_text="work")
    first = build("old")
    assert not any("UTC context date:" in message.text for message in first.messages)
    dated = add_legacy_date_pin(memory, "old")
    legacy = build("old")
    assert [(m.role, m.text) for m in legacy.messages[:len(dated)]] == [(m.role, m.text) for m in dated]
    assert not any("UTC date update:" in message.text for message in legacy.messages)
    memory.upsert_l1_assistant("old", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),)))
    memory.settle_l1_turn("old")
    memory.history_root.promote()
    memory.begin_l1_turn("fresh", user_text="next")
    refreshed = build("fresh")
    assert [(m.role, m.text) for m in refreshed.messages[:len(dated)]] == [(m.role, m.text) for m in dated]
    assert not any("UTC date update:" in message.text for message in refreshed.messages)
    assert "date_pin" not in memory.active_l1_turn("fresh").metadata["prompt_context_state"]
    memory.upsert_l1_assistant("fresh", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),)))
    memory.settle_l1_turn("fresh")
    memory.history_root.promote()
    memory.begin_left_compaction("commit", reason="manual")
    memory.compact_left("commit", L2Entry(entry_id="seed", kind="summary", scope="session",
                                          title="Summary", summary="done", rendered="done"))
    memory.begin_l1_turn("new", user_text="after compact")
    rebuilt = build("new")
    assert not any("UTC context date:" in message.text for message in rebuilt.messages)
    core.close()


@pytest.mark.parametrize("shape", [WireShape.OPENAI_COMPLETION, WireShape.ANTHROPIC_MESSAGES, WireShape.GEMINI_INTERACTIONS])
def test_compatible_route_temporary_control_does_not_enter_l1(shape):
    core = build_core()
    memory = MemoryService()
    register_memory(core.context, memory)
    facts = LLMMetadata(endpoint_id="node", model_id="compatible",
                        wire_shape=shape.value, supports_request_instructions=True)
    core.context.port_registry["llm:llm"] = scripted_llm(metadata=lambda **_: facts)
    memory.begin_l1_turn("turn", user_text="task")
    cont = TurnContinuation("turn", iter(()), "request")
    cont.finalization_only = True
    cont.finalization_reason = "TEMPORARY CONTROL"
    prompt = core.turn_executor.build_turn_prompt(cont, PromptAssemblyContext(), max_output_tokens=128)
    assert "TEMPORARY CONTROL" in prompt.request_instructions
    assert all("TEMPORARY CONTROL" not in m.text for m in memory.active_l1_turn("turn").messages)
    assert not any(k.startswith("runtime:") for k in memory.active_l1_turn("turn").metadata["prompt_context_state"]["sources"])
    ctx = ShapeContext(shape, "node", "compatible", "proxy", "https://example.test")
    assert "TEMPORARY CONTROL" in str(codec_for_shape(shape).encode(prompt, ctx).payload)
    cont.finalization_only = False
    successor = core.turn_executor.build_turn_prompt(cont, PromptAssemblyContext(), max_output_tokens=128)
    assert not successor.request_instructions
    assert "TEMPORARY CONTROL" not in str(codec_for_shape(shape).encode(successor, ctx).payload)


@pytest.mark.parametrize("shape", ["openai", "anthropic", "gemini", "legacy"])
def test_compiler_resident_50_rounds_without_clock_dependent_prefix(shape):
    core = build_core()
    memory = MemoryService()
    register_memory(core.context, memory)
    identity = IdentityPromptFragmentProvider(SimpleNamespace(native_prompt_supported=False, get_persona=lambda: None, get_preferences=lambda: None))
    core.context.prompt_fragment_registry.register(identity)
    checklist = ChecklistService()
    core.context.prompt_fragment_registry.register(ChecklistPromptFragmentProvider(checklist))
    from tests.test_scoped_instructions import claude, gemini
    ctx = {"openai": ShapeContext(WireShape.OPENAI_RESPONSE, "sol", "gpt-6.2-sol", "openai", "https://api.openai.com/v1"),
           "anthropic": claude(), "gemini": gemini(),
           "legacy": ShapeContext(WireShape.OPENAI_RESPONSE, "old", "gpt-6-sol", "openai", "https://api.openai.com/v1")}[shape]
    facts = LLMMetadata(endpoint_id=ctx.endpoint_id, model_id=ctx.model_id,
        supports_suffix_instructions=shape == "openai", supports_turn_scoped_instructions=shape == "anthropic",
        supports_interaction_instructions=shape == "gemini")
    core.context.port_registry["llm:llm"] = scripted_llm(metadata=lambda **_: facts)
    today = ["2026-11-26"]
    cont = TurnContinuation("turn", iter(()), "request")
    memory.begin_l1_turn("turn", user_text="hi")
    codec = codec_for_shape(ctx.wire_shape)
    def build():
        request = core.turn_executor.build_turn_prompt(cont, PromptAssemblyContext(metadata={"prompt_utc_date": today[0]}), max_output_tokens=128)
        assert request.request_instructions == ""
        payload = codec.encode(request, ctx).payload
        assert "instructions" not in payload
        assert "clear_at" not in str(payload)
        return request.messages, payload
    first = build()
    assert "UTC context date:" not in str(first[1])
    for _ in range(50):
        assert build()[1] == first[1]
    today[0] = "2026-11-27"
    second = build()
    assert [(m.role, m.text) for m in second[0][:len(first[0])]] == [(m.role, m.text) for m in first[0]]
    assert second[1] == first[1]
    assert "UTC date update:" not in str(second[1])
    assert build()[1] == second[1]
    checklist.upsert([{"step": "unfinished task"}])
    third = build()
    assert [(m.role, m.text) for m in third[0][:len(second[0])]] == [(m.role, m.text) for m in second[0]]
    assert "unfinished task" in third[0][-1].text
    assert build()[1] == third[1]
