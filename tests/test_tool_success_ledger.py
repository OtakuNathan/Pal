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


def test_first_committed_success_delivers_unbound_hint_only_once(make_store):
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
            InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, execution=DIRECT_NONE,
            handler=lambda _: {}, guidance=ToolGuidance(purpose="Start", use_when="start", do_not_use_when="done",
                next_tool_hints=(NextToolHint(name="continue_work", use_when="Continue after start"),)))
        assert "continue_work" not in runtime.registry_generation.provider_specs["start_work"]["function"]["description"]
        turn_id = "hint-turn"
        runtime.begin_tool_result_turn(turn_id=turn_id, scope_key="hint-scope", input_id="input")
        memory.begin_l1_turn(turn_id, user_text="start")
        for i, succeeded in enumerate((False, True, True)):
            call = ToolCallIR(f"call-{i}", "start_work", {})
            memory.upsert_l1_assistant(turn_id, LLMMessageIR(MessageRole.ASSISTANT, (call,), message_id=f"assistant-{i}"))
            result = ToolExecutionResult("start_work", succeeded, "body", text="body", call_id=call.call_id)
            asyncio.run(core.turn_executor._append_l1_tool_result_async(SimpleNamespace(turn_id=turn_id), call, result))
            content = memory.active_l1_turn(turn_id).messages[-1].parts[0].content
            if i == 1:
                body, hints = content.split("\n\nNext tool hints: ")
                assert body == "body"
                assert json.loads(hints) == [{"name": "continue_work", "signature": 'call_tool(name="continue_work", args={path: string, limit?: integer})',
                                              "use_when": "Continue after start"}]
            else:
                assert content == "body"
            assert memory.has_successful_tool("start_work") is succeeded
    finally:
        core.close()
