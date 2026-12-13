from __future__ import annotations
from tests.core_factory import build_context

import asyncio
import unittest

from tests.llm_fakes import NonStreamingLLM
from dataclasses import replace

from pal.channel.contracts import (
    ChannelEnvelope,
    EndpointConfig,
    ResponseHandle,
    TurnDeliveryBinding,
)
from tests.legacy_host.agent_turn_runtime import AgentTurnRuntime, AgentTurnGuardHost
from tests.legacy_host.interjection import inject_pending_interjection_async
from tests.legacy_host.resident_state import CoreRuntimeState
from pal.core.main_context import MainContext
from tests.legacy_host.runtime import TurnManager
from pal.core.runtime_config import RuntimeConfig
from tests.legacy_host.turn_executor import TurnExecutor
from pal.core.turns import TurnOutcome
from pal.foundation.io import EventEnvelope
from pal.llm.contracts import LLMGenerationResult, LLMPreflightAdvice, LLMPreflightRequest
from pal.llm.ir import (
    ImagePartIR,
    LLMFinishReason,
    LLMMessageIR,
    LLMResponseIR,
    MessageRole,
    TextPartIR,
)
from pal.memory import MemoryService
from pal.memory.contracts import L1MessageKind
from pal.shared import (
    EventKind,
    LLMPreflightStatus,
    LLMResponseMode,
    SourceKind,
    ToolExecutionResult,
)
from pal.shared.tool_protocol import ToolResultIR, new_tool_call


def _make_envelope(
    *,
    turn_id: str,
    text: str,
    session_id: str = "interjection-session",
) -> ChannelEnvelope:
    return ChannelEnvelope(
        event=EventEnvelope(
            event_kind=EventKind.USER_MESSAGE,
            source_kind=SourceKind.CHANNEL,
            payload={"text": text, "session_id": session_id},
            correlation_id=turn_id,
            event_id=turn_id,
        ),
        endpoint=EndpointConfig(
            endpoint_id="interjection_endpoint",
            channel_kind="memory",
            binding_key="memory://interjection",
        ),
        response_handle=ResponseHandle(
            endpoint_id="interjection_endpoint",
            reply_target={"session_id": session_id},
        ),
    )


class _FakeLLMPort(NonStreamingLLM):
    projection_port = None
    def supports_streaming(self, request=None):
        return False
    """Non-streaming fake LLM: first generation issues one tool call,
    subsequent generations return a plain text reply."""

    def __init__(self) -> None:
        self.generation_index = 0
        self.requests = []

    async def preflight(self, request: LLMPreflightRequest) -> LLMPreflightAdvice:
        self.requests.append(request.request)
        return LLMPreflightAdvice(
            status=LLMPreflightStatus.READY.value,
            breakdown={},
        )

    async def respond(self, request, *, on_submitted=None, **options) -> LLMGenerationResult:
        self.requests.append(request)
        self.generation_index += 1
        if self.generation_index == 1:
            return LLMGenerationResult(
                response=LLMResponseIR(
                    message=LLMMessageIR(
                        role=MessageRole.ASSISTANT,
                        parts=(
                            TextPartIR("calling the stub tool"),
                            new_tool_call(
                                call_id="call_1",
                                name="stub_tool",
                                args={"x": 1},
                            ),
                        ),
                        semantic_kind=L1MessageKind.ASSISTANT_TOOL_CALL,
                    ),
                    finish_reason=LLMFinishReason.TOOL_CALLS,
                ),
                response_mode=LLMResponseMode.OPERATIONAL,
            )
        return LLMGenerationResult(
            response=LLMResponseIR(
                message=LLMMessageIR(
                    role=MessageRole.ASSISTANT,
                    parts=(TextPartIR("done."),),
                ),
                finish_reason=LLMFinishReason.STOP,
            ),
            response_mode=LLMResponseMode.CHAT,
        )


class _FakeOutputPort:
    def __init__(self) -> None:
        self.replies: list[tuple[TurnDeliveryBinding, str]] = []

    def supports_stream_delivery(self, binding: TurnDeliveryBinding) -> bool:
        return False

    def queue_reply(self, binding: TurnDeliveryBinding, text: str) -> str:
        self.replies.append((binding, text))
        return "reply-1"


class InterjectionInjectionTests(unittest.TestCase):
    """Interjection injection: messages arriving while a turn is busy
    executing a tool batch are consumed from the head of the pending queue
    and injected into the next LLM generation, right after the tool results.
    """

    def setUp(self) -> None:
        self.context = build_context()
        self.context.port_registry["memory:memory"] = MemoryService()
        self.fake_llm = _FakeLLMPort()
        self.context.port_registry["llm:llm"] = self.fake_llm
        self.state = CoreRuntimeState()
        self.turn_manager = TurnManager(
            context=self.context,
            state=self.state,
            config=RuntimeConfig.defaults(),
        )
        self.captured_prompts = self.fake_llm.requests
        self.interjection_enqueued = False

        async def execute_tool_async(call, *, allow_tools, budget, turn_id):
            # Simulate the user sending a message while the tool runs.
            if not self.interjection_enqueued:
                self.interjection_enqueued = True
                self.state.pending_channel_turns.append(
                    _make_envelope(
                        turn_id="interjection-1",
                        text="wait, hold on",
                    )
                )
            return ToolExecutionResult(
                name=call.name,
                ok=True,
                text="tool returned",
                llm_text="tool returned",
                call_id=call.call_id,
            )

        async def after_tool_batch(continuation) -> None:
            await inject_pending_interjection_async(
                context=self.context,
                state=self.state,
                continuation=continuation,
            )

        self.runtime = AgentTurnRuntime.build(
            context=self.context,
            config=RuntimeConfig.defaults(),
            debug_log_prompt=lambda *_: None,
            debug_log_outcome=lambda *_: None,
            debug_log_reply=lambda *_: None,
            build_llm_tool_contracts=lambda: [],
            handle_failure_async=lambda *_, **__: None,
            render_failure_feedback_text=lambda _: "",
            should_enter_failure_flow_for_tool_result=lambda _: False,
            state=self.state,
            guard_host=AgentTurnGuardHost(guard=self.turn_manager.guard),
            execute_tool_async=execute_tool_async,
            after_tool_batch=after_tool_batch,
        )
        self.executor: TurnExecutor = self.runtime.executor

    def _drive(self, continuation) -> TurnOutcome:
        async def scenario() -> TurnOutcome:
            current = None
            while True:
                yielded = self.turn_manager.resume(continuation, current)
                if isinstance(yielded, TurnOutcome):
                    return yielded
                current = await self.executor.execute_turn_effect_async(
                    continuation,
                    yielded,
                )

        return asyncio.run(scenario())

    def test_interjection_during_tool_batch_is_injected_into_next_generation(self) -> None:
        envelope = _make_envelope(turn_id="turn-main", text="run the batch")
        continuation = self.turn_manager.start(envelope)

        outcome = self._drive(continuation)

        # The turn ran to a normal completion.
        self.assertIsNotNone(outcome)
        # The pending queue was consumed by the injection; the interjection
        # never starts as its own turn afterwards.
        self.assertEqual(len(self.state.pending_channel_turns), 0)
        # Two LLM generations happened: tool-call generation and final reply.
        self.assertGreaterEqual(len(self.captured_prompts), 2)

        second_prompt = self.captured_prompts[-1]
        messages = list(second_prompt.messages)
        # The injected interjection appears as a USER message, positioned
        # right after the tool result (the tail of the active transcript).
        self.assertEqual(messages[-1].role, MessageRole.USER)
        self.assertIn("wait, hold on", messages[-1].text)
        self.assertEqual(messages[-1].semantic_kind, "user_interjection")
        # The message before the interjection is the tool result.
        self.assertEqual(messages[-2].role, MessageRole.TOOL)
        self.assertTrue(
            any(isinstance(part, ToolResultIR) for part in messages[-2].parts)
        )

    def test_queue_snapshot_is_injected_as_one_ordered_message(self) -> None:
        # Pre-seeded queue; disable the execute_tool_async auto-enqueue so
        # the queue is exactly the two pre-seeded interjections.
        self.interjection_enqueued = True
        envelope = _make_envelope(turn_id="turn-main", text="run the batch")
        self.state.pending_channel_turns.append(
            _make_envelope(turn_id="interjection-1", text="first interjection")
        )
        self.state.pending_channel_turns.append(
            _make_envelope(turn_id="interjection-2", text="second interjection")
        )
        continuation = self.turn_manager.start(envelope)

        outcome = self._drive(continuation)

        self.assertIsNotNone(outcome)
        self.assertEqual(len(self.state.pending_channel_turns), 0)

        second_prompt = self.captured_prompts[-1]
        messages = list(second_prompt.messages)
        self.assertEqual(messages[-1].role, MessageRole.USER)
        self.assertIn("first interjection", messages[-1].text)
        self.assertEqual(messages[-1].text, "first interjection\n\nsecond interjection")
        self.assertEqual(sum(m.semantic_kind == "user_interjection" for m in messages), 1)

    def test_batch_preserves_images_and_leaves_later_arrivals_queued(self) -> None:
        backing = self.context.port_registry["memory:memory"]
        continuation = self.turn_manager.start(_make_envelope(turn_id="main", text="run"))
        backing.begin_l1_turn("main", user_text="run")
        first = _make_envelope(turn_id="first", text="first")
        second = _make_envelope(turn_id="second", text="")
        picture = ImagePartIR(source="https://example.test/image.png", media_type="image/png")
        second = replace(second, event=replace(second.event, payload=LLMMessageIR(
            role=MessageRole.USER, parts=(picture, TextPartIR("look")), message_id="image-message",
        )))
        late = _make_envelope(turn_id="late", text="later")
        self.state.pending_channel_turns.extend([first, second])
        state = self.state

        class Memory(MemoryService):
            async def append_interjection(inner_self, turn_id, message):
                state.pending_channel_turns.append(late)
                return backing.append_l1_user(turn_id, message)

        self.context.port_registry["memory:memory"] = Memory(l1_store=backing.l1_store)
        asyncio.run(inject_pending_interjection_async(
            context=self.context, state=self.state, continuation=continuation,
        ))
        self.assertEqual(list(self.state.pending_channel_turns), [late])
        message = backing.active_l1_turn("main").messages[-1]
        self.assertIn(picture, message.parts)
        self.assertEqual(message.text, "first\n\nlook")
        self.assertEqual([x["message_id"] for x in message.metadata["interjection_sources"]],
                         ["first", "image-message"])

    def test_failed_batch_retains_every_envelope_and_retry_commits_once(self) -> None:
        backing = self.context.port_registry["memory:memory"]
        continuation = self.turn_manager.start(_make_envelope(turn_id="main", text="run"))
        backing.begin_l1_turn("main", user_text="run")
        batch = [_make_envelope(turn_id=str(i), text=f"message {i}") for i in range(3)]
        self.state.pending_channel_turns.extend(batch)

        class Memory(MemoryService):
            fail = True

            def append_l1_user(inner_self, turn_id, message):
                if inner_self.fail:
                    raise RuntimeError("before commit")
                backing.append_l1_user(turn_id, message)
                raise RuntimeError("after commit")

            def contains_l1_message(inner_self, turn_id, message_id):
                return backing.contains_l1_message(turn_id, message_id)

        memory = Memory(l1_store=backing.l1_store)
        self.context.port_registry["memory:memory"] = memory

        async def scenario():
            await inject_pending_interjection_async(
                context=self.context, state=self.state, continuation=continuation,
            )
            self.assertEqual(list(self.state.pending_channel_turns), batch)
            memory.fail = False
            await inject_pending_interjection_async(
                context=self.context, state=self.state, continuation=continuation,
            )

        asyncio.run(scenario())
        self.assertFalse(self.state.pending_channel_turns)
        messages = backing.active_l1_turn("main").messages
        self.assertEqual(sum(m.semantic_kind == "user_interjection" for m in messages), 1)
        self.assertEqual(messages[-1].text, "message 0\n\nmessage 1\n\nmessage 2")

    def test_injection_restores_envelope_when_l1_unavailable(self) -> None:
        # No L1 turn has been begun (preflight never ran), so appending the
        # interjection fails; the envelope must be restored at the head.
        envelope = _make_envelope(turn_id="turn-main", text="run the batch")
        continuation = self.turn_manager.start(envelope)
        queued = _make_envelope(turn_id="interjection-1", text="wait, hold on")
        self.state.pending_channel_turns.append(queued)

        async def scenario() -> None:
            await inject_pending_interjection_async(
                context=self.context, state=self.state, continuation=continuation
            )

        asyncio.run(scenario())

        # The envelope is back at the head of the queue — nothing lost.
        self.assertEqual(len(self.state.pending_channel_turns), 1)
        self.assertIs(self.state.pending_channel_turns[0], queued)
        # Nothing was injected into L1 (the turn has no L1 transcript).
        self.assertIsNone(self.context.port_registry["memory:memory"].active_l1_turn("turn-main"))

    def test_injection_restores_envelope_when_payload_text_is_empty(self) -> None:
        # A message with no extractable text must not be lost: it is popped,
        # found empty, and restored at the head for the normal queue flow.
        envelope = _make_envelope(turn_id="turn-main", text="run the batch")
        continuation = self.turn_manager.start(envelope)
        queued = _make_envelope(turn_id="interjection-1", text="")
        self.state.pending_channel_turns.append(queued)

        async def scenario() -> None:
            await inject_pending_interjection_async(
                context=self.context, state=self.state, continuation=continuation
            )

        asyncio.run(scenario())

        self.assertEqual(len(self.state.pending_channel_turns), 1)
        self.assertIs(self.state.pending_channel_turns[0], queued)

    def test_invalid_memory_cannot_replace_published_service(self) -> None:
        from pal.shared.ports import PortContractError
        memory = self.context.port_registry["memory:memory"]
        with self.assertRaises(PortContractError):
            self.context.port_registry["memory:memory"] = object()
        self.assertIs(self.context.port_registry["memory:memory"], memory)
        envelope = _make_envelope(turn_id="turn-main", text="run the batch")
        continuation = self.turn_manager.start(envelope)
        queued = _make_envelope(turn_id="interjection-1", text="wait, hold on")
        self.state.pending_channel_turns.append(queued)

        async def scenario() -> None:
            await inject_pending_interjection_async(
                context=self.context, state=self.state, continuation=continuation
            )

        asyncio.run(scenario())

        self.assertEqual(len(self.state.pending_channel_turns), 1)
        self.assertIs(self.state.pending_channel_turns[0], queued)

    def test_interjection_does_not_replace_opening_delivery_authority(self) -> None:
        opening = _make_envelope(
            turn_id="turn-main", text="run", session_id="opening-session"
        )
        continuation = self.turn_manager.start(opening)
        self.context.port_registry["memory:memory"].begin_l1_turn(
            "turn-main", user_text="run"
        )
        self.state.pending_channel_turns.append(
            _make_envelope(
                turn_id="interjection-other",
                text="additional context",
                session_id="other-session",
            )
        )

        asyncio.run(
            inject_pending_interjection_async(
                context=self.context,
                state=self.state,
                continuation=continuation,
            )
        )

        self.assertEqual(
            continuation.delivery_binding.response_handle.reply_target["session_id"],
            "opening-session",
        )

    def test_cross_scope_interjection_finishes_its_source_request(self) -> None:
        opening = _make_envelope(
            turn_id="turn-main", text="run", session_id="opening-session"
        )
        continuation = self.turn_manager.start(opening)
        self.context.port_registry["memory:memory"].begin_l1_turn(
            "turn-main", user_text="run"
        )
        queued = _make_envelope(
            turn_id="interjection-other",
            text="additional context",
            session_id="other-session",
        )
        queued = ChannelEnvelope(
            event=queued.event,
            endpoint=queued.endpoint,
            response_handle=queued.response_handle,
            opening_delivery_binding=TurnDeliveryBinding.from_envelope(
                queued,
                control_scope_key="scope:other",
            ),
        )
        output = _FakeOutputPort()
        self.context.port_registry["agent_io:output"] = output
        self.state.pending_channel_turns.append(queued)

        asyncio.run(
            inject_pending_interjection_async(
                context=self.context,
                state=self.state,
                continuation=continuation,
            )
        )

        self.assertEqual(len(output.replies), 1)
        binding, text = output.replies[0]
        self.assertEqual(binding.response_handle.reply_target["session_id"], "other-session")
        self.assertIn("active conversation", text)
        self.assertEqual(len(self.state.pending_channel_turns), 0)

    def test_cancellation_waits_for_async_l1_append_and_does_not_lose_message(self) -> None:
        backing = self.context.port_registry["memory:memory"]
        opening = _make_envelope(turn_id="turn-main", text="run")
        continuation = self.turn_manager.start(opening)
        backing.begin_l1_turn("turn-main", user_text="run")
        queued = _make_envelope(turn_id="interjection-cancel", text="must survive")
        queued = ChannelEnvelope(
            event=queued.event,
            endpoint=queued.endpoint,
            response_handle=queued.response_handle,
            opening_delivery_binding=TurnDeliveryBinding.from_envelope(
                queued,
                control_scope_key="scope:cancel-source",
            ),
        )
        self.state.pending_channel_turns.append(queued)
        output = _FakeOutputPort()
        self.context.port_registry["agent_io:output"] = output
        started = asyncio.Event()
        release = asyncio.Event()

        class AsyncMemory(MemoryService):
            async def append_interjection(inner_self, turn_id, message):
                started.set()
                await release.wait()
                return backing.append_l1_user(turn_id, message)

        self.context.port_registry["memory:memory"] = AsyncMemory(l1_store=backing.l1_store)

        async def scenario() -> None:
            task = asyncio.create_task(
                inject_pending_interjection_async(
                    context=self.context,
                    state=self.state,
                    continuation=continuation,
                )
            )
            await started.wait()
            task.cancel()
            release.set()
            with self.assertRaises(asyncio.CancelledError):
                await task

        asyncio.run(scenario())

        self.assertEqual(len(self.state.pending_channel_turns), 0)
        active = backing.active_l1_turn("turn-main")
        self.assertEqual(
            [message.text for message in active.messages].count("must survive"),
            1,
        )
        self.assertEqual(len(output.replies), 1)

    def test_double_cancellation_cannot_start_committed_interjection_as_new_turn(self) -> None:
        backing = self.context.port_registry["memory:memory"]
        opening = _make_envelope(turn_id="turn-main", text="run")
        continuation = self.turn_manager.start(opening)
        backing.begin_l1_turn("turn-main", user_text="run")
        queued = _make_envelope(
            turn_id="interjection-double-cancel",
            text="commit exactly once",
        )
        self.state.pending_channel_turns.append(queued)
        committed = asyncio.Event()
        release = asyncio.Event()

        class AsyncMemory(MemoryService):
            async def append_interjection(inner_self, turn_id, message):
                result = backing.append_l1_user(turn_id, message)
                committed.set()
                await release.wait()
                return result

            def contains_l1_message(inner_self, turn_id, message_id):
                return backing.contains_l1_message(turn_id, message_id)

        self.context.port_registry["memory:memory"] = AsyncMemory(l1_store=backing.l1_store)

        async def dequeue_next_turn():
            async with self.state.channel_turn_transition_lock:
                if not self.state.pending_channel_turns:
                    return None
                return self.state.pending_channel_turns.popleft()

        async def scenario() -> ChannelEnvelope | None:
            injection = asyncio.create_task(
                inject_pending_interjection_async(
                    context=self.context,
                    state=self.state,
                    continuation=continuation,
                )
            )
            await committed.wait()

            injection.cancel()
            await asyncio.sleep(0)
            injection.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await injection

            competing_dequeue = asyncio.create_task(dequeue_next_turn())
            await asyncio.sleep(0)
            self.assertFalse(competing_dequeue.done())
            release.set()
            return await competing_dequeue

        dequeued = asyncio.run(scenario())

        self.assertIsNone(dequeued)
        self.assertEqual(len(self.state.pending_channel_turns), 0)
        active = backing.active_l1_turn("turn-main")
        self.assertEqual(
            [message.text for message in active.messages].count("commit exactly once"),
            1,
        )

    def test_commit_then_adapter_error_acknowledges_interjection(self) -> None:
        backing = self.context.port_registry["memory:memory"]
        opening = _make_envelope(turn_id="turn-main", text="run")
        continuation = self.turn_manager.start(opening)
        backing.begin_l1_turn("turn-main", user_text="run")
        queued = _make_envelope(
            turn_id="interjection-commit-then-error",
            text="durable before error",
        )
        self.state.pending_channel_turns.append(queued)

        class CommitThenErrorMemory(MemoryService):
            def append_l1_user(inner_self, turn_id, message):
                backing.append_l1_user(turn_id, message)
                raise RuntimeError("adapter failed after durable commit")

            def contains_l1_message(inner_self, turn_id, message_id):
                return backing.contains_l1_message(turn_id, message_id)

        self.context.port_registry["memory:memory"] = CommitThenErrorMemory(l1_store=backing.l1_store)

        asyncio.run(
            inject_pending_interjection_async(
                context=self.context,
                state=self.state,
                continuation=continuation,
            )
        )

        self.assertEqual(len(self.state.pending_channel_turns), 0)
        active = backing.active_l1_turn("turn-main")
        self.assertEqual(
            [message.text for message in active.messages].count("durable before error"),
            1,
        )

    def test_input_admission_observation_follows_durable_append_and_ack(self) -> None:
        opening = _make_envelope(turn_id="turn-main", text="run")
        opening.response_handle.reply_target["request_id"] = "chat_main"
        continuation = self.turn_manager.start(opening)
        memory = self.context.port_registry["memory:memory"]
        memory.begin_l1_turn("turn-main", user_text="run")
        queued = _make_envelope(turn_id="voice-input", text="additional condition")
        queued.response_handle.reply_target["request_id"] = "chat_voice"
        queued = replace(queued, opening_delivery_binding=TurnDeliveryBinding.from_envelope(
            queued, control_scope_key=continuation.control_scope_key))
        self.state.pending_channel_turns.append(queued)
        observed = []
        def observe(topic, payload):
            self.assertFalse(self.state.pending_channel_turns)
            self.assertIn("additional condition", [m.text for m in memory.active_l1_turn("turn-main").messages])
            observed.append(payload)
        self.context.core_event_bus.subscribe("turn.input_admitted", observe)
        asyncio.run(inject_pending_interjection_async(context=self.context, state=self.state, continuation=continuation))
        self.assertEqual(len(observed), 1)
        self.assertEqual(observed[0]["request_id"], "chat_voice")
        self.assertEqual(observed[0]["reply_request_id"], "chat_main")
        self.assertEqual(observed[0]["turn_id"], "turn-main")


if __name__ == "__main__":
    unittest.main()
