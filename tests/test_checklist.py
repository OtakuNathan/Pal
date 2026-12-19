from __future__ import annotations
from pal.shared.ports import PortRegistry
from tests.core_factory import build_core

import asyncio
from types import SimpleNamespace

import pytest

from pal.channel.tool_echo import render_tool_echo
from pal.checklist.capabilities import (
    ChecklistIntrospectionProvider,
    register_with_core as register_checklist_with_core,
)
from pal.checklist.prompt import ChecklistPromptFragmentProvider
from pal.checklist.service import ChecklistService
from tests.legacy_host.runtime import PalCore
from tests.legacy_host.capabilities import register_with_core as register_core_with_core
from tests.legacy_host.turn_executor import TurnExecutor
from pal.core.turns import MailboxReplyEffect, MailboxReplyStreamUpdateEffect, TurnContinuation
from tests.legacy_host.turn_programs import channel_turn_program
from pal.execution import register_with_core as register_execution_with_core
from pal.execution.contracts import CapabilityCall
from pal.foundation import EventEnvelope
from pal.shared import (
    ChannelEnvelope,
    ChannelMessage,
    ChannelStreamUpdateKind,
    EndpointConfig,
    EventKind,
    PromptAssemblyContext,
    ResponseHandle,
    RuntimeStatus,
    SourceKind,
    TurnDeliveryBinding,
)
from pal.shared.tool_protocol import ToolExecutionResult


def _continuation() -> TurnContinuation:
    event = EventEnvelope(
        event_kind=EventKind.USER_MESSAGE,
        source_kind=SourceKind.CHANNEL,
        payload={"text": "test"},
        event_id="test-turn",
    )
    envelope = ChannelEnvelope(
        event=event,
        endpoint=EndpointConfig("test", "memory", "memory://test"),
        response_handle=ResponseHandle("test", {}),
    )
    binding = TurnDeliveryBinding.from_envelope(envelope, control_scope_key="test")
    return TurnContinuation(
        turn_id="test-turn",
        opening_event=event,
        delivery_binding=binding,
        program=channel_turn_program(event),
        correlation_id="test",
    )


def _tool_result(name: str, *, structured: dict | None) -> ToolExecutionResult:
    return ToolExecutionResult(
        name=name,
        ok=True,
        llm_text="ok",
        text="ok",
        structured=structured or {},
        call_id="call-1",
    )


class TestChecklistService:
    def test_upsert_show_clear_lifecycle(self):
        service = ChecklistService()
        assert service.show() is None

        snapshot = service.upsert(
            [
                {"step": "inspect the contract", "status": "completed"},
                {"step": "implement the behavior"},
                {"step": "run the tests"},
            ]
        )
        assert snapshot.active is True
        assert snapshot.done == 1
        assert snapshot.total == 3
        assert [item["step"] for item in snapshot.plan] == [
            "inspect the contract",
            "implement the behavior",
            "run the tests",
        ]
        assert "✅ inspect the contract" in snapshot.markdown
        assert "⬜ implement the behavior" in snapshot.markdown
        assert snapshot.markdown.startswith("Checklist progress 1/3")

        shown = service.show()
        assert shown is not None and shown.total == 3

        assert service.clear() is True
        assert service.show() is None
        assert service.clear() is False

    def test_nonfinal_check_marks_completed_and_is_idempotent(self):
        service = ChecklistService()
        service.upsert([{"step": "step one"}, {"step": "step two"}])

        outcome = service.check("step one")
        assert outcome.changed is True
        assert outcome.found is True
        assert outcome.snapshot is not None
        assert outcome.snapshot.done == 1
        assert outcome.snapshot.plan[0]["status"] == "completed"

        again = service.check("step one")
        assert again.changed is False
        assert again.found is True
        assert again.snapshot is not None and again.snapshot.done == 1

    def test_check_unknown_step_and_no_active(self):
        service = ChecklistService()
        assert service.check("anything").found is False
        assert service.check("anything").snapshot is None

        service.upsert([{"step": "known"}])
        outcome = service.check("missing")
        assert outcome.found is False
        assert outcome.changed is False
        assert outcome.snapshot is not None and outcome.snapshot.done == 0

    def test_last_check_clears_active_slot_and_keeps_completed_snapshot(self):
        service = ChecklistService()
        service.upsert([{"step": "one"}, {"step": "two"}])
        first = service.check("one")
        assert not first.cleared
        assert service.show() is not None
        last = service.check("two")
        assert last.cleared
        assert last.snapshot.done == last.snapshot.total == 2
        assert not last.snapshot.active
        assert service.show() is None
        assert not service.clear()
        service.upsert([{"step": "new task"}])
        assert not service.check("two").cleared
        assert service.show().plan[0]["step"] == "new task"

    def test_upsert_replaces_previous_plan(self):
        service = ChecklistService()
        service.upsert([{"step": "old"}])
        snapshot = service.upsert([{"step": "new one"}, {"step": "new two"}])
        assert [item["step"] for item in snapshot.plan] == ["new one", "new two"]

    def test_upsert_validation(self):
        service = ChecklistService()
        with pytest.raises(ValueError):
            service.upsert([])
        with pytest.raises(ValueError):
            service.upsert([{"step": "  "}])
        with pytest.raises(ValueError):
            service.upsert([{"step": "ok", "status": "bogus"}])
        with pytest.raises(ValueError):
            service.upsert([{"step": f"x{i}"} for i in range(65)])


class TestChecklistCapabilities:
    def setup_method(self) -> None:
        self.provider = ChecklistIntrospectionProvider(service=ChecklistService())

    def test_tool_guidance_is_a_concise_local_contract(self):
        blueprint = ChecklistIntrospectionProvider.upsert.__capability_action_blueprints__[0]
        assert blueprint.guidance is not None
        assert "full checklist" in blueprint.guidance.purpose
        assert "pending, in progress or completed" in blueprint.guidance.purpose
        assert "before the first mutation" in blueprint.guidance.use_when
        assert "multiple delivery phases" in blueprint.guidance.use_when
        assert "Strongly prefer" not in blueprint.guidance.use_when
        assert "start_bunshin_workflow" not in blueprint.guidance.use_when
        assert "remember_memory" not in blueprint.guidance.do_not_use_when

    def test_upsert_returns_structured_snapshot(self):
        result = self.provider.upsert(
            CapabilityCall(name="upsert_checklist", args={"plan": [{"step": "a"}, {"step": "b"}]})
        )
        assert result.status == RuntimeStatus.OK
        assert result.structured is not None
        assert result.structured["active"] is True
        assert result.structured["total"] == 2
        assert result.structured["echo"]["tag"] == "checklist"
        assert result.structured["echo"]["payload"]["action"] == "upsert"
        assert result.llm_text.strip()
        assert "echo" not in result.llm_text
        assert "markdown" not in result.llm_text
        assert "plan" not in result.llm_text

    def test_identical_upsert_is_a_noop_without_broadcast(self):
        call = CapabilityCall(name="upsert_checklist", args={"plan": [{"step": "a"}]})
        self.provider.upsert(call)
        repeated = self.provider.upsert(call)
        assert repeated.structured is not None
        assert repeated.structured["changed"] is False
        assert "echo" not in repeated.structured

    def test_check_emits_echo_declaration(self):
        self.provider.upsert(CapabilityCall(name="upsert_checklist", args={"plan": [{"step": "a"}, {"step": "b"}]}))
        result = self.provider.check(CapabilityCall(name="complete_checklist_step", args={"step": "a"}))
        assert result.status == RuntimeStatus.OK
        assert result.structured is not None
        assert result.structured["changed"] is True
        echo = result.structured["echo"]
        assert echo["tag"] == "checklist"
        assert echo["payload"]["action"] == "check"
        assert echo["payload"]["done"] == 1
        assert "markdown" not in echo
        message = render_tool_echo(echo)
        assert message and "✅ a" in message.text

    def test_check_without_active_returns_error(self):
        result = self.provider.check(CapabilityCall(name="complete_checklist_step", args={"step": "a"}))
        assert result.status == RuntimeStatus.ERROR
        assert result.structured is not None and result.structured["error"] == "no_active_checklist"

    def test_last_check_emits_independent_clear_event_with_completed_result(self):
        self.provider.upsert(CapabilityCall(name="upsert_checklist", args={"plan": [{"step": "a"}]}))
        result = self.provider.check(CapabilityCall(name="complete_checklist_step", args={"step": "a"}))
        assert result.status == RuntimeStatus.OK
        assert result.structured["cleared"] is True
        assert result.structured["active"] is False
        assert self.provider.service.show() is None
        assert "echo" not in result.structured
        event = result.structured["channel_event"]
        assert event["payload"] == {"action": "clear", "active": False}
        assert "plan" not in event["payload"]
        assert "✅ a" in result.structured["markdown"]
        assert "completed and closed" in result.llm_text

    def test_completed_upsert_closes_without_an_extra_clear_call(self):
        plan = [{"step": "a", "status": "completed"}, {"step": "b", "status": "completed"}]
        result = self.provider.upsert(CapabilityCall(name="upsert_checklist", args={"plan": plan}))
        assert self.provider.service.show() is None
        assert result.structured["cleared"] is True
        assert result.structured["done"] == result.structured["total"] == 2
        assert result.structured["plan"] == plan
        assert result.structured["channel_event"]["payload"]["action"] == "clear"
        assert result.structured["channel_event"]["payload"]["active"] is False

    def test_long_active_card_is_bounded_and_full_plan_remains_available(self):
        plan = [{"step": f"phase-{i}: " + "x" * 900,
                 "status": "completed" if i < 50 else "pending"} for i in range(64)]
        result = self.provider.upsert(CapabilityCall(name="upsert_checklist", args={"plan": plan}))
        echo = result.structured["echo"]
        assert len(echo["payload"]["steps"]) == 8
        assert all(len(row["step"]) <= 160 and row["clipped"] for row in echo["payload"]["steps"])
        message = render_tool_echo(echo)
        assert message and len(message.text) < 2000
        assert "phase-50:" in message.text
        assert "48 earlier steps" in message.text
        assert "8 more steps" in message.text
        shown = self.provider.show(CapabilityCall(name="read_checklist", args={}))
        assert shown.structured["plan"] == plan
        assert result.structured["plan"] == plan

    def test_check_unknown_step_returns_error_without_echo(self):
        self.provider.upsert(CapabilityCall(name="upsert_checklist", args={"plan": [{"step": "a"}]}))
        result = self.provider.check(CapabilityCall(name="complete_checklist_step", args={"step": "zzz"}))
        assert result.status == RuntimeStatus.ERROR
        assert result.structured is not None and result.structured["error"] == "step_not_found"
        assert result.structured["plan"] == [{"step": "a", "status": "pending"}]
        assert '"step":"a"' in result.llm_text
        assert "read_checklist" not in result.llm_text
        assert "echo" not in result.structured

    def test_show_and_clear(self):
        self.provider.upsert(CapabilityCall(name="upsert_checklist", args={"plan": [{"step": "a"}]}))
        shown = self.provider.show(CapabilityCall(name="read_checklist", args={}))
        assert shown.status == RuntimeStatus.OK
        assert shown.structured is not None and shown.structured["total"] == 1

        cleared = self.provider.clear(CapabilityCall(name="close_checklist", args={}))
        assert cleared.status == RuntimeStatus.OK
        assert cleared.structured is not None
        assert cleared.structured["cleared"] is True
        assert cleared.structured["retired_checklist"]["active"] is False
        assert cleared.structured["retired_checklist"]["plan"] == [
            {"step": "a", "status": "pending"},
        ]
        assert cleared.structured["channel_event"] == {
            "text": "Checklist cleared.", "tag": "checklist",
            "payload": {"action": "clear", "active": False},
        }
        assert "echo" not in cleared.structured
        repeated = self.provider.clear(CapabilityCall(name="close_checklist", args={}))
        assert repeated.structured == {"cleared": False}

        clear_blueprint = ChecklistIntrospectionProvider.clear.__capability_action_blueprints__[0]
        assert "cancelled, replaced, or made stale" in clear_blueprint.guidance.use_when
        assert "still expected to continue" in clear_blueprint.guidance.do_not_use_when


class TestChecklistPrompt:
    def test_task_flow_matches_checklist_lifecycle_guidance(self):
        provider = ChecklistPromptFragmentProvider(service=ChecklistService())

        fragments = provider.build_prompt_fragments(PromptAssemblyContext())

        assert len(fragments) == 3
        assert fragments[2].metadata["history_state"] == {"active": False, "remaining": []}
        operating_rule, task_flow = fragments[:2]
        assert operating_rule.section == "operating_guidance"
        assert operating_rule.metadata["prompt_target"] == "developer"
        assert "multiple independent" in operating_rule.content
        assert "before the first mutation" in operating_rule.content
        assert task_flow.section == "task_flow"
        assert "complete_checklist_step" in task_flow.content
        assert "close_checklist" in task_flow.content
        assert "automatically close" in task_flow.content
        assert "cancel or replace" in task_flow.content
        assert "review the user's requirements" in task_flow.content
        assert "Do not perform remaining work just to clear" in task_flow.content
        assert "Summarize from actual execution evidence" in task_flow.content
        assert "Simple answers" in task_flow.content
        assert "not truth, evidence, or permission" in task_flow.content

    def test_active_checklist_exports_state_without_a_repeated_prompt(self):
        service = ChecklistService()
        service.upsert(
            [
                {"step": "inspect the current state", "status": "completed"},
                {"step": "apply <the change>"},
            ]
        )
        provider = ChecklistPromptFragmentProvider(service=service)

        fragments = provider.build_prompt_fragments(PromptAssemblyContext())

        assert len(fragments) == 3
        reminder = fragments[2]
        assert reminder.metadata["prompt_target"] == "runtime_reminder"
        assert reminder.metadata["block_id"] == "checklist_state"
        assert reminder.content == "Checklist: 1 unfinished steps."
        assert reminder.metadata["history_state"] == {"active": True, "remaining": ["apply <the change>"]}
        assert "close_checklist" not in reminder.content

    def test_clear_retires_checklist_from_next_prompt_tail(self):
        core = build_core()
        register_core_with_core(core)
        service = ChecklistService()
        handle = register_checklist_with_core(core.context, service)
        service.upsert([{"step": "do the work"}])

        active_prompt = core.build_canonical_prompt(PromptAssemblyContext())

        assert handle.prompt_fragment_providers
        assert active_prompt.messages[1].role.value == "developer"
        assert "<task_flow>" in str(active_prompt.messages[1].text)
        assert active_prompt.metadata["reminder_sections"] == ()
        assert active_prompt.metadata["runtime_reminder_text"] == ""
        assert active_prompt.metadata["history_states"]["checklist_state"]["remaining"] == ("do the work",)

        service.clear()
        retired_prompt = core.build_canonical_prompt(PromptAssemblyContext())

        assert active_prompt.messages[0].text == retired_prompt.messages[0].text
        assert active_prompt.messages[1].text == retired_prompt.messages[1].text
        assert "routine edit plus tests" in active_prompt.messages[1].text
        assert "before the first mutation" in active_prompt.messages[1].text
        assert retired_prompt.metadata["reminder_sections"] == ()
        assert retired_prompt.metadata["runtime_reminder_text"] == ""
        assert retired_prompt.metadata["history_states"]["checklist_state"]["active"] is False

    def test_progress_and_retirement_tools_are_direct_but_show_stays_indirect(self):
        core = build_core()
        register_execution_with_core(core.context)
        register_checklist_with_core(core.context, ChecklistService())
        core.publish_module_capabilities("execution")
        core.publish_module_capabilities("checklist")

        generation = core.context.execution_runtime.registry_generation

        for alias in ("upsert_checklist", "complete_checklist_step", "close_checklist"):
            assert alias in generation.direct_aliases
        assert "read_checklist" in generation.indirect_aliases
        from pal.shared.tool_protocol import new_tool_call
        result = core.context.execution_runtime.execute_tool(new_tool_call(
            name="upsert_checklist", args={"plan": [{"step": "one"}, {"step": "two"}]}
        ))
        assert result.ok
        assert result.structured["echo"]["payload"]["total"] == 2
        assert "echo" not in result.llm_text
        assert "markdown" not in result.llm_text

    def test_control_event_survives_tool_result_budget_without_reaching_llm_text(self):
        from pal.execution.contracts import ToolCallBudget
        from pal.shared.tool_protocol import new_tool_call
        core = build_core()
        register_execution_with_core(core.context)
        register_checklist_with_core(core.context, ChecklistService())
        core.publish_module_capabilities("execution")
        core.publish_module_capabilities("checklist")
        runtime = core.context.execution_runtime
        try:
            result = runtime.execute_tool(new_tool_call(name="upsert_checklist", args={"plan": [
                {"step": str(i) + "x" * 899, "status": "completed"} for i in range(64)
            ]}), budget=ToolCallBudget(max_output_chars=500))
            assert result.ok
            assert result.structured["channel_event"]["payload"] == {"action": "clear", "active": False}
            assert len(result.structured["plan"]) == 64
            assert "channel_event" not in result.llm_text
            assert "echo" not in result.structured
        finally:
            runtime.shutdown()
            core.close()


class TestToolEchoFanOut:
    def _executor_with_echo_capture(self, captured: list):
        executor = object.__new__(TurnExecutor)

        async def fake_execute(continuation, effect):
            captured.append((continuation, effect))

        executor.execute_turn_effect_async = fake_execute  # type: ignore[attr-defined]
        return executor

    def test_echo_fans_out_mailbox_reply(self):
        captured: list = []
        executor = self._executor_with_echo_capture(captured)
        continuation = _continuation()
        result = _tool_result(
            "complete_checklist_step",
            structured={"echo": {"markdown": "Checklist progress 1/1\n✅ a", "dedupe_key": "checklist:check:a"}},
        )
        asyncio.run(executor._maybe_echo_tool_result_async(continuation, result, result))
        assert len(captured) == 1
        effect = captured[0][1]
        assert effect.text == "Checklist progress 1/1\n✅ a"
        assert effect.terminal is False
        assert not hasattr(effect, "delivery_binding")
        assert "checklist:check:a" in continuation.echoed_keys

    def test_streaming_tagged_echo_uses_ordered_message_event(self):
        captured: list = []
        executor = self._executor_with_echo_capture(captured)
        continuation = _continuation()
        continuation.channel_stream_active = True
        result = _tool_result(
            "complete_checklist_step",
            structured={
                "echo": {
                    "markdown": "Checklist progress 1/1",
                    "dedupe_key": "checklist:stream:a",
                    "tag": "checklist",
                    "payload": {"action": "check", "done": 1, "total": 1},
                }
            },
        )

        asyncio.run(executor._maybe_echo_tool_result_async(continuation, result, result))

        assert len(captured) == 1
        effect = captured[0][1]
        assert isinstance(effect, MailboxReplyStreamUpdateEffect)
        assert effect.update.kind == ChannelStreamUpdateKind.MESSAGE
        assert effect.update.text == "Checklist progress 1/1"
        assert effect.update.message == ChannelMessage(
            text="Checklist progress 1/1",
            tag="checklist",
            payload={"action": "check", "done": 1, "total": 1},
        )
        assert continuation.emitted_reply_texts == ["Checklist progress 1/1"]

    def test_nonterminal_echo_marks_only_the_queued_reply_as_continuing(self):
        captured: list[tuple[TurnDeliveryBinding, ChannelMessage]] = []

        class _OutputPort:
            def queue_reply(self, binding: TurnDeliveryBinding, message: ChannelMessage) -> str:
                captured.append((binding, message))
                return "reply-1"

        executor = object.__new__(TurnExecutor)
        executor.context = SimpleNamespace(
            port_registry=PortRegistry({"agent_io:output": _OutputPort()})
        )
        executor._debug_log_reply = lambda *_args: None
        continuation = _continuation()

        asyncio.run(
            executor._handle_mailbox_reply(
                MailboxReplyEffect(text="Checklist progress 1/3", terminal=False),
                continuation,
            )
        )

        assert captured[0][0].response_handle.reply_target["_pal_turn_continues"] is True
        assert captured[0][1].text == "Checklist progress 1/3"
        assert "_pal_turn_continues" not in continuation.delivery_binding.response_handle.reply_target
        assert continuation.emitted_reply_texts == ["Checklist progress 1/3"]

    def test_no_echo_without_declaration(self):
        captured: list = []
        executor = self._executor_with_echo_capture(captured)
        continuation = _continuation()
        result = _tool_result("complete_checklist_step", structured={"changed": True})
        asyncio.run(executor._maybe_echo_tool_result_async(continuation, result, result))
        assert captured == []

    def test_control_event_survives_oversized_echo_and_is_idempotent(self):
        captured = []
        executor = self._executor_with_echo_capture(captured)
        continuation = _continuation()
        result = _tool_result("complete_checklist_step", structured={
            "echo": {"markdown": "x" * 5000},
            "channel_event": {"tag": "checklist", "payload": {"action": "clear", "active": False}},
        })
        for _ in range(2):
            asyncio.run(executor._maybe_echo_tool_result_async(continuation, result, result))
        assert len(captured) == 1
        assert captured[0][1].message.payload == {"action": "clear", "active": False}
        assert captured[0][1].message.text == ""

    def test_empty_or_oversized_markdown_ignored(self):
        captured: list = []
        executor = self._executor_with_echo_capture(captured)
        continuation = _continuation()
        for markdown in ("", "   "):
            result = _tool_result("t", structured={"echo": {"markdown": markdown, "dedupe_key": "k"}})
            asyncio.run(executor._maybe_echo_tool_result_async(continuation, result, result))
        assert captured == []
        oversized = _tool_result(
            "t", structured={"echo": {"markdown": "x" * 5000, "dedupe_key": "k2"}}
        )
        asyncio.run(executor._maybe_echo_tool_result_async(continuation, oversized, oversized))
        assert captured == []

    def test_dedupe_prevents_repeated_echo(self):
        captured: list = []
        executor = self._executor_with_echo_capture(captured)
        continuation = _continuation()
        result = _tool_result(
            "complete_checklist_step",
            structured={"echo": {"markdown": "m", "dedupe_key": "same"}},
        )
        asyncio.run(executor._maybe_echo_tool_result_async(continuation, result, result))
        asyncio.run(executor._maybe_echo_tool_result_async(continuation, result, result))
        assert len(captured) == 1

    def test_no_envelope_ignores_echo(self):
        captured: list = []
        executor = self._executor_with_echo_capture(captured)
        continuation = _continuation()
        continuation.delivery_binding = None
        result = _tool_result("t", structured={"echo": {"markdown": "m", "dedupe_key": "k"}})
        asyncio.run(executor._maybe_echo_tool_result_async(continuation, result, result))
        assert captured == []

    def test_fallback_dedupe_key_from_tool_call(self):
        captured: list = []
        executor = self._executor_with_echo_capture(captured)
        continuation = _continuation()
        result = _tool_result("complete_checklist_step", structured={"echo": {"markdown": "m"}})
        asyncio.run(executor._maybe_echo_tool_result_async(continuation, result, result))
        assert len(captured) == 1
        assert "complete_checklist_step:call-1" in continuation.echoed_keys


def test_duplicate_steps_rejected_without_replacing_current_plan():
    service = ChecklistService()
    service.upsert([{"step": "original"}])
    before = service.show()
    with pytest.raises(ValueError, match="duplicate checklist step"):
        service.upsert([{"step": "run tests"}, {"step": " run tests "}])
    assert service.show() == before


@pytest.mark.parametrize("query", ["check checklist", "check plan", "check checklist step"])
def test_inspection_search_and_invocation_preserve_unfinished_steps(query):
    from pal.shared.tool_protocol import new_tool_call

    core = build_core()
    register_execution_with_core(core.context)
    service = ChecklistService()
    register_checklist_with_core(core.context, service)
    for module in ("execution", "checklist"):
        core.publish_module_capabilities(module)
    before = service.upsert([{"step": "inspect"}, {"step": "implement"}])
    runtime = core.context.execution_runtime
    try:
        found = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": query, "top_k": 5}))
        assert found.ok
        assert [hit["alias"] for hit in found.structured["hits"]] == ["read_checklist"]
        result = runtime.execute_tool(new_tool_call(name="call_tool", args={
            "name": found.structured["hits"][0]["alias"], "args": {},
        }))
        assert result.ok
        assert result.structured["done"] == 0
        assert service.show() == before
    finally:
        runtime.shutdown()
        core.close()


def test_unknown_step_large_plan_remains_visible_outside_output_budget():
    import json
    from pal.execution.contracts import ToolCallBudget
    from pal.shared.tool_protocol import new_tool_call
    core = build_core()
    register_execution_with_core(core.context)
    service = ChecklistService()
    register_checklist_with_core(core.context, service)
    core.publish_module_capabilities("execution")
    core.publish_module_capabilities("checklist")
    plan = [{"step": f"phase-{i}: " + "x" * 900} for i in range(64)]
    service.upsert(plan)
    runtime = core.context.execution_runtime
    try:
        result = runtime.execute_tool(new_tool_call(name="complete_checklist_step", args={"step": "missing"}),
                                      budget=ToolCallBudget(max_output_chars=2000))
        assert not result.ok
        assert not result.snapshot_refs
        payload, _ = json.JSONDecoder().raw_decode(result.llm_text.split("\n", 1)[1])
        assert [item["step"] for item in payload["plan"]] == [item["step"] for item in plan]
        assert service.show().done == 0
    finally:
        runtime.shutdown()
