from __future__ import annotations

import pytest

from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture(params=["portable", "native"])
def make_store(request):
    if request.param == "portable":
        return L1TurnStore
    module = request.getfixturevalue("native_module")
    if not getattr(module, "HISTORY_TOOL_SUCCESS_ENABLED", False):
        pytest.skip("native L1 tool success index required")
    factory = native_turn_table_factory(module)
    return lambda turns=(): L1TurnStore(turns, table_factory=factory)


def turn(identity: str, alias: str, *, ok: bool = True, indirect: bool = False, active: bool = False) -> L1TurnIR:
    call = ToolCallIR(call_id=f"{identity}:call", name="call_tool" if indirect else alias,
                      arguments={"name": alias, "args": {}} if indirect else {})
    return L1TurnIR(identity, (
        LLMMessageIR(MessageRole.USER, (TextPartIR("request"),), message_id=f"{identity}:user"),
        LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id=f"{identity}:assistant"),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR(call_id=call.call_id, name=call.name,
                    content="result", ok=ok),), message_id=f"{identity}:result"),
    ), L1TurnState.ACTIVE if active else L1TurnState.SETTLED)


def test_successes_follow_retained_results_without_scanning(make_store, monkeypatch):
    a = turn("a", "grown", indirect=True)
    b = turn("b", "grown")
    c = turn("c", "different", ok=False)
    store = make_store((a, b, c))
    assert store.has_successful_tool("grown")
    assert not store.has_successful_tool("call_tool")
    assert not store.has_successful_tool("different")
    # A hot lookup must not read/materialize any retained turn, including L.
    monkeypatch.setattr(store._records, "get", lambda *_: pytest.fail("success query read history"))
    assert store.has_successful_tool("grown")
    assert not store.has_successful_tool("missing")
    monkeypatch.undo()
    store.replace_all((b, c))
    assert store.has_successful_tool("grown")
    store.replace_all((c,))
    assert not store.has_successful_tool("grown")
    restored = make_store((a, c))
    assert restored.has_successful_tool("grown")
    restored.clear()
    assert not restored.has_successful_tool("grown")


def test_prepared_publication_and_streaming_preserve_exact_successes(make_store):
    old = turn("active", "a", active=True)
    store = make_store((old,))
    table = store._records
    from pal.memory.turn_storage import TurnChange, L1TurnProtocolError
    candidate = table.prepare(TurnChange.REPLACE, (turn("active", "b", active=True),))
    assert table.has_successful_tool("a") and not table.has_successful_tool("b")
    table.stream_assistant("active", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("draft"),), message_id="draft"))
    assert table.has_successful_tool("a")
    with pytest.raises(L1TurnProtocolError):
        with candidate:
            candidate.publish()
    assert table.has_successful_tool("a") and not table.has_successful_tool("b")
    with table.prepare(TurnChange.REPLACE, (turn("active", "b", active=True),)) as accepted:
        accepted.publish()
    assert not table.has_successful_tool("a") and table.has_successful_tool("b")


def test_first_committed_success_delivers_unbound_hint_only_once(make_store, monkeypatch):
    import asyncio
    import json
    from types import SimpleNamespace

    from pydantic import BaseModel, ConfigDict
    from pal.execution.tool_facade import EmptyToolInput, EmptyToolOutput, NextToolHint, ToolGuidance
    from pal.execution.tool_semantics import DIRECT_NONE
    from pal.memory.service import MemoryService, InMemoryL1Store
    from pal.memory.capabilities import register_with_core as register_memory
    from pal.shared.tool_protocol import ToolExecutionResult
    from tests.capability_fixture import mount_test_capability
    from tests.core_factory import build_core

    class TargetInput(BaseModel):
        model_config = ConfigDict(strict=True, extra="forbid")
        path: str
        limit: int = 5

    core = build_core()
    memory = MemoryService(l1_store=InMemoryL1Store(make_store()))
    register_memory(core.context, memory)
    runtime = core.context.execution_runtime
    try:
        mount_test_capability(runtime, alias="continue_work", canonical_path="op_continue_work",
            InputModel=TargetInput, OutputModel=EmptyToolOutput,
            handler=lambda _: {}, examples=({"path": "example.txt"},))
        mount_test_capability(runtime, alias="start_work", canonical_path="op_start_work",
            InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, execution=DIRECT_NONE(is_parallel_safe=False),
            handler=lambda _: {}, guidance=ToolGuidance(purpose="Start", use_when="start", do_not_use_when="done",
                next_tool_hints=(NextToolHint(name="continue_work", use_when="Continue after start"),)))
        assert "continue_work" not in runtime.registry_generation.provider_specs["start_work"]["function"]["description"]
        record = runtime.registry_generation.record_for_alias("start_work")
        hint = record.success_hint
        assert hint is not None and hint.alias == "start_work"
        assert runtime.registry_generation.success_hint_for_alias("start_work") is hint
        assert runtime.registry_generation.success_hint_for_alias("missing") is None
        monkeypatch.setattr("pal.execution.tool_registry.render_structured_for_llm",
                            lambda *_a, **_k: pytest.fail("hint rendered after registry compilation"))
        turn_id = "hint-turn"
        runtime.begin_tool_result_turn(turn_id=turn_id, scope_key="hint-scope", input_id="input")
        memory.begin_l1_turn(turn_id, user_text="start")
        for i, succeeded in enumerate((False, True, True)):
            call = ToolCallIR(f"call-{i}", "start_work", {})
            memory.upsert_l1_assistant(turn_id, LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id=f"assistant-{i}"))
            result = ToolExecutionResult("start_work", succeeded, "body", text="body", call_id=call.call_id)
            with monkeypatch.context() as patch:
                if getattr(memory.l1_store.turns._records, "_tool_hint", False):
                    def forbidden(*_a, **_k):
                        pytest.fail("native publication queried the success index through Python")
                    patch.setattr(memory, "has_successful_tool", forbidden)
                    patch.setattr(memory.l1_store.turns._records, "has_successful_tool", forbidden)
                asyncio.run(core.turn_executor._append_l1_tool_result_async(SimpleNamespace(turn_id=turn_id), call, result))
            content = memory.active_l1_turn(turn_id).messages[-1].parts[0].content
            if i == 1:
                body, meta = content.split("\n\nTool result metadata: ")
                assert body == "body" and json.loads(meta) == {"next_tool_hints": json.loads(hint.body)}
                assert json.loads(meta)["next_tool_hints"] == [{"name": "continue_work", "signature": 'call_tool(name="continue_work", args={path: string, limit?: integer})',
                                              "use_when": "Continue after start"}]
            else:
                assert content == "body"
            assert memory.has_successful_tool("start_work") is succeeded
    finally:
        core.close()


def test_native_hinted_publication_joins_alias_ledger_and_rollback(native_module, monkeypatch):
    from pal.memory.native_turn_storage import NativeTurnTableError, TableCode
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_storage import NativeToolPublication
    from pal.shared.tool_protocol import ToolSuccessHint

    if not getattr(native_module, "HISTORY_TOOL_HINT_ENABLED", False):
        pytest.skip("native success hint publication required")
    store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    table = store._records
    hint = ToolSuccessHint("starter", '[{"name":"next","signature":"next()","use_when":"继续"}]')
    suffix = '\n\nTool result metadata: {"next_tool_hints":' + hint.body + '}'

    def pending(identity, call_id):
        return L1TurnIR(identity, (
            LLMMessageIR(MessageRole.USER, (TextPartIR("request"),), message_id=identity + ":user"),
            LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR(call_id, "\u00a0call_tool\u00a0",
                {"name": " starter "}),), message_id=identity + ":assistant"),
        ))

    store.append(pending("t", "c"))
    result = ToolResultIR("c", "\u00a0call_tool\u00a0", "result")
    def no_query(*_a, **_k):
        pytest.fail("hint publication performed Python history or success read")

    with monkeypatch.context() as patch:
        patch.setattr(table, "get", no_query)
        patch.setattr(table, "has_successful_tool", no_query)
        with pytest.raises(NativeTurnTableError) as mismatch:
            memory.publish_hinted_l1_tool_result("t", result, ToolSuccessHint("wrong", hint.body), rollback=False)
        assert mismatch.value.code is TableCode.SCHEMA
        # Two candidates can prepare independently from the same ledger;
        # publication CAS permits exactly one to consume the success.
        first = table.prepare_tool_result("t", result, "time", rollback=True, references=False, hint=hint)
        stale = table.prepare_tool_result("t", result, "time", rollback=False, references=False, hint=hint)
    assert not table.has_successful_tool("starter")
    with first.reservation:
        first.reservation.publish()
    with pytest.raises(NativeTurnTableError) as rejected:
        with stale.reservation:
            stale.reservation.publish()
    assert rejected.value.code is TableCode.STALE
    assert store.get("t").messages[-1].parts[0].content == "result" + suffix
    assert table.has_successful_tool("starter") and not table.has_successful_tool("call_tool")

    memory.rollback_native_l1_tool_result(NativeToolPublication("t", "c", first.rollback))
    assert not table.has_successful_tool("starter")
    failed = memory.publish_hinted_l1_tool_result("t", ToolResultIR("c", result.name, "failed", ok=False), hint, rollback=False)
    assert failed is not None and not table.has_successful_tool("starter")
    assert store.get("t").messages[-1].parts[0].content == "failed"

    def append_call(call_id):
        memory.upsert_l1_assistant("t", LLMMessageIR(MessageRole.ASSISTANT,
            (ToolCallIR(call_id, "starter", {}),), message_id=call_id + ":assistant"))
        return ToolResultIR(call_id, "starter", "result")
    for call_id, expected in (("d", "result" + suffix), ("e", "result")):
        call = append_call(call_id)
        with monkeypatch.context() as patch:
            patch.setattr(table, "get", no_query)
            patch.setattr(table, "has_successful_tool", no_query)
            assert memory.publish_hinted_l1_tool_result("t", call, hint, rollback=False) is not None
        assert store.get("t").messages[-1].parts[0].content == expected
    # Removing the retained successes resets eligibility, not a second flag.
    store.replace_all((pending("fresh", "f"),))
    assert not table.has_successful_tool("starter")
    assert memory.publish_hinted_l1_tool_result("fresh", ToolResultIR("f", result.name, "result"), hint, rollback=False) is not None
    assert store.get("fresh").messages[-1].parts[0].content == "result" + suffix

    # The real compact installation retires only the covered records. A
    # retained success keeps the hint suppressed; removing the last one
    # invalidates a prepared candidate before the next publication.
    if table.compact_install_enabled:
        store.replace_all((turn("old1", "starter"), turn("old2", "starter"), pending("active", "g")))
        assert table.has_successful_tool("starter")
        def compact(whole, identity):
            proof = table.capture_frozen_span(whole, 0, identity)
            assert proof is not None
            seed = L1TurnIR(identity, (LLMMessageIR(MessageRole.USER, (TextPartIR("summary"),),
                message_id=identity + ":summary"),), L1TurnState.SETTLED)
            mutation = table.prepare_compact_install(seed, proof, references=False)
            assert mutation is not None
            with mutation.reservation:
                mutation.reservation.publish()
        compact(1, "compact1")
        assert table.has_successful_tool("starter")
        new_result = ToolResultIR("g", result.name, "result")
        obsolete = table.prepare_tool_result("active", new_result, "time", rollback=False, references=False, hint=hint)
        compact(2, "compact2")
        assert not table.has_successful_tool("starter")
        with pytest.raises(NativeTurnTableError) as stale:
            with obsolete.reservation:
                obsolete.reservation.publish()
        assert stale.value.code is TableCode.STALE
        assert memory.publish_hinted_l1_tool_result("active", new_result, hint, rollback=False) is not None
        assert store.get("active").messages[-1].parts[0].content == "result" + suffix
