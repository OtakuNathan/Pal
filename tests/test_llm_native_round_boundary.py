"""The native scheduler's Generate/Accept split uses production LLM effects."""

import asyncio

import pytest

from pal.core.turns import ExternalTurnContext, LLMRequestEffect
from pal.llm.ir import MessageRole
from pal.memory import MemoryService
from pal.shared import PromptAssemblyContext
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_v3_n1_root_lifecycle import user
from tests.test_v3_n3_vertical_trace import CapturingTransport, _executor, _request_for, _runtime
from tests.test_v3_review_95373ef_fixes import ToolCallAnswerTransport


@pytest.fixture(params=["portable", "native"])
def round_lifecycle(request):
    if request.param == "portable":
        return lambda: None
    module = request.getfixturevalue("native_module")
    if module.__dict__.get("ROUND_RESOURCE_OWNER_ENABLED") != 1:
        pytest.skip("native resource ownership required")
    return lambda: module.RoundResource(True)


def _assistants(memory):
    return [message for message in memory.active_l1_turn("T").messages
            if message.role == MessageRole.ASSISTANT]


@pytest.mark.parametrize("tool_batch", [False, True])
def test_deferred_generation_shares_production_projection_and_accepts_once(tool_batch, round_lifecycle):
    memory = MemoryService()
    memory.begin_l1_turn("T", user_message=user("Q", "q"))
    transport = ToolCallAnswerTransport() if tool_batch else CapturingTransport(["answer"])
    runtime = _runtime(transport)
    executor = _executor(memory, runtime)
    executor.build_turn_prompt = lambda *args, **kwargs: _request_for(memory, ())
    continuation = ExternalTurnContext(turn_id="T", correlation_id="T")
    assert not hasattr(continuation, "program")

    async def scenario():
        effect = LLMRequestEffect(assembly_context=PromptAssemblyContext())
        prepared = executor.prepare_llm_round(effect, continuation, deferred=True, lifecycle=round_lifecycle())
        assert prepared.projection is not None
        with pytest.raises(ValueError, match="no completed generation"):
            await executor.accept_prepared_llm_round(prepared)
        result = await executor.generate_prepared_llm_round(prepared)
        assert bool(result.tool_calls) is tool_batch
        assert _assistants(memory) == []
        assert not continuation.pending_tool_call_batch
        session = runtime.endpoint_projection_session("pal:resident", rebind=False)
        assert session.active_attempt is not None
        with pytest.raises(ValueError, match="already started"):
            await executor.generate_prepared_llm_round(prepared)
        accepted = await executor.accept_prepared_llm_round(prepared)
        assert accepted is result
        assert len(_assistants(memory)) == 1
        assert _assistants(memory)[0].tool_calls == result.tool_calls
        assert _assistants(memory)[0].replay == result.response.message.replay
        assert continuation.pending_tool_call_batch == list(result.tool_calls)
        assert session.active_attempt is None
        assert len(session.chunks) == 1
        with pytest.raises(ValueError, match="not an open resource"):
            await executor.accept_prepared_llm_round(prepared)
        executor.abandon_prepared_llm_round(prepared)
        assert len(session.chunks) == 1

    try:
        asyncio.run(scenario())
    finally:
        runtime.close()


def test_abandon_generated_round_keeps_l1_private_and_releases_projection(round_lifecycle):
    memory = MemoryService()
    memory.begin_l1_turn("T", user_message=user("Q", "q"))
    runtime = _runtime(CapturingTransport(["discarded", "accepted"]))
    executor = _executor(memory, runtime)
    executor.build_turn_prompt = lambda *args, **kwargs: _request_for(memory, ())
    continuation = ExternalTurnContext(turn_id="T", correlation_id="T")
    effect = LLMRequestEffect(assembly_context=PromptAssemblyContext())

    async def scenario():
        first = executor.prepare_llm_round(effect, continuation, deferred=True, lifecycle=round_lifecycle())
        await executor.generate_prepared_llm_round(first)
        executor.abandon_prepared_llm_round(first)
        session = runtime.endpoint_projection_session("pal:resident", rebind=False)
        assert session.active_attempt is None
        assert _assistants(memory) == []

        second = executor.prepare_llm_round(effect, continuation, deferred=True, lifecycle=round_lifecycle())
        await executor.generate_prepared_llm_round(second)
        executor.abandon_prepared_llm_round(first)
        assert session.active_attempt is not None
        accepted = await executor.accept_prepared_llm_round(second)
        assert accepted.text == "accepted"
        assert [message.text for message in _assistants(memory)] == ["accepted"]

    try:
        asyncio.run(scenario())
    finally:
        runtime.close()


def test_deferred_stream_preview_does_not_publish_assistant_or_terminal(round_lifecycle):
    from pal.shared import EndpointConfig, ResponseHandle, TurnDeliveryBinding, ChannelStreamUpdateKind
    memory=MemoryService(); memory.begin_l1_turn('T',user_message=user('Q','q'))
    runtime=_runtime(CapturingTransport(['preview answer']))
    executor=_executor(memory,runtime)
    executor.build_turn_prompt=lambda *args,**kwargs:_request_for(memory,())
    updates=[]
    class Output:
        def supports_stream_delivery(self, binding): return True
        def queue_stream_update(self,binding,update): updates.append(update); return str(len(updates))
        def queue_status(self,*args,**kwargs): return None
    executor.context.port_registry['agent_io:output']=Output()
    continuation=ExternalTurnContext(turn_id='T',correlation_id='T',delivery_binding=TurnDeliveryBinding(
        EndpointConfig('id','fixture','route'),ResponseHandle('id',{}),'scope'))
    async def scenario():
        prepared=executor.prepare_llm_round(LLMRequestEffect(assembly_context=PromptAssemblyContext()),continuation,
            deferred=True,preview_stream=True,lifecycle=round_lifecycle())
        result=await executor.generate_prepared_llm_round(prepared)
        assert result.text=='preview answer'
        assert not _assistants(memory)
        assert all(update.kind in {ChannelStreamUpdateKind.TEXT_DELTA,ChannelStreamUpdateKind.REASONING_DELTA} for update in updates)
        assert continuation.channel_preview_text in ('','preview answer')
        await executor.accept_prepared_llm_round(prepared)
        assert [m.text for m in _assistants(memory)]==['preview answer']
        assert not any(update.kind==ChannelStreamUpdateKind.DONE for update in updates)
    try: asyncio.run(scenario())
    finally:
        executor.context.execution_runtime.shutdown(); runtime.close()


def test_projection_lookup_only_preserves_existing_lineage_without_resolving_endpoint(monkeypatch):
    runtime = _runtime(CapturingTransport(["answer"]))
    try:
        session = runtime.endpoint_projection_session("pal:resident")
        assert session is not None and session.binding is not None
        original_binding = session.binding
        def no_endpoint():
            pytest.fail("lookup-only projection attempted to resolve an endpoint")
        monkeypatch.setattr(runtime, "active_endpoint", no_endpoint)
        assert runtime.endpoint_projection_session(" pal:resident ", rebind=False) is session
        assert session.binding is original_binding
        assert runtime.endpoint_projection_session("never-hosted", rebind=False) is None
        assert tuple(runtime._projection_sessions) == ("pal:resident",)
    finally:
        runtime.close()
