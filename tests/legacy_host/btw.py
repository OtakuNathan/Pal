"""Slash-command side turns: borrowed context, independent transient ownership."""
from __future__ import annotations

import asyncio
from copy import deepcopy
from dataclasses import dataclass, replace
from typing import Any
from uuid import uuid4

from pal.control.contracts import ControlAction
from pal.core.main_context import MainContext
from pal.foundation import EventEnvelope
from tests.legacy_host.agent_turn_runtime import AgentTurnGuardHost, AgentTurnRuntime
from pal.core.core_events import TURN_END, TURN_START
from tests.legacy_host.turn_executor import TurnExecutor
from pal.core.turns import (
    EffectResult, LLMPreflightEffect, LLMRequestEffect, MemoryCompactEffect,
    TurnContinuation, TurnOutcome,
)
from tests.legacy_host.turn_programs import channel_turn_program
from pal.foundation.diagnostics import exception_reason
from pal.llm.contracts import LLMGenerationResult, LLMPreflightRequest
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.memory.persistence.contracts import RESIDENT_HISTORY
from pal.memory.prompt_context import legacy_dated_preamble
from pal.memory.effort_pin import pinned_think_levels
from pal.shared import EventKind, LLMFinishReason, LLMPreflightStatus, RuntimeStatus, TurnDeliveryBinding
from pal.shared.ports import PortRegistry


BTW_INSTRUCTION = (
    "This is a one-shot side question, not a continuing conversation. "
    "Prefer answering directly from the available context. "
    "If tools are needed, perform read-only operations only. Do not modify files, configuration "
    "or runtime state, send messages, or perform any other operation with write side effects. "
    "Do not start background tasks, long-lived processes, or shell sessions requiring later management. "
    "If a shell query is needed, finish it within this request and leave no session behind. "
    "There is no handoff of side-question sessions to the main conversation. "
    "If a change is needed, explain the recommendation and leave execution to the main conversation."
)


class BtwTurnExecutor(TurnExecutor):
    """Use ordinary generation/tool handling with a temporary history port."""

    include_live_execution_context = False
    borrows_history = True
    failed = False

    def build_turn_prompt(self, *args, **kwargs):
        prompt = super().build_turn_prompt(*args, **kwargs)
        return replace(prompt, metadata={**dict(prompt.metadata), "transient_history": True, "projection_scope_id": self._scope_id})

    def _history_submission_observer(self, request):
        # The closed L captured at admission never advances during a side turn.
        return None

    async def execute_turn_effect_async(self, continuation, effect):
        if isinstance(effect, LLMPreflightEffect):
            self._ensure_not_interrupted(continuation)
            self._begin_l1_turn(continuation, effect.assembly_context)
            prompt = self.build_turn_prompt(
                continuation, effect.assembly_context,
                max_output_tokens=effect.max_output_tokens,
                tools=self._resolve_llm_tools(continuation, effect.tools_override),
            )
            advice = await self.context.require_port("llm:llm").preflight(LLMPreflightRequest(request=prompt))
            continuation.prompt_budget_snapshot = dict(advice.breakdown or {})
            if advice.status != LLMPreflightStatus.READY or self._is_hard_budget_overflow(advice):
                self.failed = True
                continuation.budget_failure_feedback_text = (
                    "The side question exceeds the available context budget. "
                    "Please shorten the question or continue in the main conversation."
                )
                advice = replace(advice, status=LLMPreflightStatus.READY)
            return EffectResult(status=RuntimeStatus.OK, payload=advice)
        if isinstance(effect, MemoryCompactEffect):
            self.failed = True
            return EffectResult(status=RuntimeStatus.ERROR, text=(
                "The side question exceeds the available context budget; "
                "the main conversation was not compacted. Please shorten the question."
            ))
        result = await super().execute_turn_effect_async(continuation, effect)
        if isinstance(effect, LLMRequestEffect) and (
            result.status == RuntimeStatus.ERROR
            or (isinstance(result.payload, LLMGenerationResult) and result.payload.finish_reason == LLMFinishReason.ERROR)
        ):
            self.failed = True
        return result

    async def _queue_llm_waiting_status(self, continuation, *, elapsed_seconds):
        output = self._agent_output_port()
        if output is not None and continuation.delivery_binding is not None:
            await self._call_output_port_async(
                output.queue_status, continuation.delivery_binding, "llm_waiting",
                payload={"elapsed_seconds": elapsed_seconds,
                         "text": f"Side question is still processing · {int(elapsed_seconds)}s elapsed."},
            )


@dataclass
class BtwServices:
    turn_id: str
    event: EventEnvelope
    binding: TurnDeliveryBinding
    settings: dict[str, Any]
    endpoint_id: str | None
    model_id: str | None
    max_output_tokens: int
    memory: Any
    context: MainContext
    execution: Any
    snapshots: Any
    llm: Any
    runtime: AgentTurnRuntime


def prepare_btw_services(core: Any, action: ControlAction, *,
                         guard_host: AgentTurnGuardHost | None = None) -> BtwServices:
    """Borrow the same read-only business context for either scheduler."""
    turn_id = "btw:" + str(action.args.get("input_id") or uuid4().hex)
    envelope = core._route_to_channel_envelope(action.route)
    if envelope is None or envelope.opening_delivery_binding is None or action.route is None:
        raise ValueError("A side question requires a reply route")
    event = replace(
        envelope.event, event_id=turn_id, event_kind=EventKind.USER_MESSAGE,
        payload=LLMMessageIR(
            role=MessageRole.USER,
            parts=(TextPartIR(BTW_INSTRUCTION + "\n\nUser question:\n" + str(action.args["text"])),),
            message_id=turn_id, semantic_kind="user_request",
        ),
    )
    source = core.context.require_port("memory:memory")
    memory = source.borrow_context()
    ports = PortRegistry(dict(core.context.port_registry))
    ports.pop(RESIDENT_HISTORY.name, None)
    ports["memory:memory"] = memory
    context = MainContext(execution_runtime=core.context.execution_runtime.fork_transient(),
                          prompt_layout=core.context.prompt_layout,
        port_registry=ports, prompt_fragment_registry=core.context.prompt_fragment_registry,
        module_registry=core.context.module_registry)
    execution = context.execution_runtime
    snapshots = execution.result_snapshots
    llm = core.context.require_port("llm:llm")
    try:
        snapshots.bind_history(memory.history)
        main = core.active_main_turn_context()
        settings = deepcopy(main.turn_settings_snapshot) if main is not None else core.snapshot_turn_settings()
        facts = llm.metadata()
        endpoint_id = (main.preferred_llm_endpoint_id if main is not None else None) or facts.endpoint_id
        model_id = (main.preferred_llm_model_id if main is not None else None) or facts.model_id
        settings["think_levels"] = pinned_think_levels(
            memory, llm.metadata(preferred_endpoint_id=endpoint_id).to_payload(),
            settings.get("think_levels") or {})
        # Retain the captured generation's immutable schemas; deepcopy would
        # try to mutate frozen tool definitions.
        tools = core.turn_executor._build_llm_tool_contracts()
        runtime = AgentTurnRuntime.build(
            context=context, config=core.config, guard_host=guard_host,
            debug_log_prompt=lambda *_: None, debug_log_outcome=lambda *_: None,
            debug_log_reply=lambda *_: None, build_llm_tool_contracts=lambda: tools,
            handle_failure_async=None, render_failure_feedback_text=lambda value: str(value),
            should_enter_failure_flow_for_tool_result=lambda _: False,
            handle_llm_provider_errors=False, executor_type=BtwTurnExecutor,
        )
        runtime.executor._scope_id = turn_id
        runtime.executor.borrowed_stable_prompt = source.frozen_preamble() or legacy_dated_preamble(source)
        output_budget = core.resolve_turn_output_budget(preferred_endpoint_id=endpoint_id)
    except BaseException:
        try:
            llm.release_context(turn_id)
        finally:
            execution.unbind_result_history(memory)
        raise
    return BtwServices(turn_id, event, envelope.opening_delivery_binding, settings, endpoint_id,
        model_id, output_budget, memory, context, execution, snapshots, llm, runtime)


class BtwTurn:
    """One legacy resident-session side slot; cleanup covers pre-start cancellation."""

    def __init__(self, core: Any, action: ControlAction) -> None:
        self.core = core
        self.action = action
        services = prepare_btw_services(core, action)
        self.turn_id = services.turn_id
        self.memory, self.context = services.memory, services.context
        self.execution, self.snapshots, self.llm = services.execution, services.snapshots, services.llm
        self.runtime = services.runtime
        self.continuation = TurnContinuation(
            turn_id=self.turn_id, opening_event=services.event, delivery_binding=services.binding,
            correlation_id=action.route.correlation_id or self.turn_id,
            control_scope_key=action.route.control_scope_key,
            program=channel_turn_program(services.event, core_mode=core.state.mode,
                max_output_tokens=services.max_output_tokens),
            turn_settings_snapshot=services.settings,
            preferred_llm_endpoint_id=services.endpoint_id,
            preferred_llm_model_id=services.model_id,
        )
        self.task: asyncio.Task | None = None

    def start(self) -> None:
        core = self.core
        core.state.btw_turn_id = self.turn_id
        core.state.active_turns[self.turn_id] = self.continuation
        core.state.turn_scopes[self.turn_id] = self.continuation.control_scope_key
        self.event_payload = {**core._tracked_turn_event_payload(self.continuation), "turn_kind": "btw"}
        core.context.core_event_bus.emit(TURN_START, self.event_payload)
        self.task = asyncio.create_task(self.run())
        core.state.turn_tasks[self.turn_id] = self.task
        self.task.add_done_callback(self.finished)

    async def run(self) -> str:
        continuation = self.continuation
        result = None
        status = "failed"
        try:
            self.execution.begin_tool_result_turn(turn_id=self.turn_id, scope_key=self.turn_id, input_id=self.turn_id)
            while True:
                try:
                    effect = (next(continuation.program) if not continuation.started
                              else continuation.program.send(result))
                    continuation.started = True
                except StopIteration as stop:
                    if not isinstance(stop.value, TurnOutcome):
                        raise RuntimeError("Side turn ended without an outcome")
                    status = "failed" if self.runtime.executor.failed else "success"
                    break
                result = await self.runtime.executor.execute_turn_effect_async(continuation, effect)
        except asyncio.CancelledError:
            raise
        except Exception as exc:
            self.core.state.diagnostics.append({"kind": "btw.failed", "turn_id": self.turn_id,
                                                "error": f"{type(exc).__name__}: {exc}"})
            await self.core._reply_to_route_async(self.action.route, f"Side question failed: {exception_reason(exc)}")
        finally:
            cleanup = asyncio.create_task(self.execution.finish_transient_turn(self.turn_id))
            cancelled = False
            try:
                while True:
                    try:
                        await asyncio.shield(cleanup)
                        break
                    except asyncio.CancelledError:
                        if cleanup.cancelled():
                            raise
                        # Reset/shutdown may arrive after cleanup has already
                        # started. Keep the slot and snapshot leases until the
                        # independently owned cleanup has actually exited.
                        cancelled = True
            except Exception as exc:
                status = "failed"
                self.core.state.diagnostics.append({"kind": "btw.cleanup", "turn_id": self.turn_id,
                                                    "error": f"{type(exc).__name__}: {exc}"})
            if cancelled:
                raise asyncio.CancelledError
        return status

    def finished(self, task: asyncio.Task[str]) -> None:
        status = "interrupted" if task.cancelled() else "failed"
        if not task.cancelled():
            try:
                status = task.result()
            except Exception as exc:
                self.core.state.diagnostics.append({"kind": "btw.cleanup", "error": str(exc)})
        try:
            # Each owner must get a chance to release even if another cleanup
            # fails. In particular, an output-file error cannot retain a slot.
            cleanup = (
                self.continuation.program.close,
                self.memory.history.clear,
                lambda: self.snapshots.finish_turn(self.turn_id),
                lambda: self.execution.unbind_result_history(self.memory),
                lambda: self.llm.release_context(self.turn_id),
                self.execution.logical_state.close,
            )
            for release in cleanup:
                try:
                    release()
                except Exception as exc:
                    status = "failed"
                    self.core.state.diagnostics.append({"kind": "btw.cleanup", "turn_id": self.turn_id,
                                                        "error": f"{type(exc).__name__}: {exc}"})
        finally:
            core = self.core
            core.state.active_turns.pop(self.turn_id, None)
            core.state.turn_tasks.pop(self.turn_id, None)
            core.state.turn_scopes.pop(self.turn_id, None)
            if core.state.btw_turn_id == self.turn_id:
                core.state.btw_turn_id = None
                core._btw_turn = None
            core.context.core_event_bus.emit(TURN_END, {**self.event_payload, "status": status})
            core.notify_ready()


async def start_btw(core: Any, action: ControlAction) -> None:
    if core.state.resident_quiescing:
        await core._reply_to_route_async(action.route, "The runtime is stopping; please try the side question later.")
        return
    if core.state.btw_turn_id is not None:
        await core._reply_to_route_async(action.route, "A side question is already running; please wait for it to finish.")
        return
    try:
        turn = BtwTurn(core, action)
    except Exception as exc:
        await core._reply_to_route_async(action.route, f"Could not start side question: {exception_reason(exc)}")
        return
    core._btw_turn = turn
    turn.start()


async def cancel_btw(core: Any) -> None:
    turn = core._btw_turn
    if turn is not None and turn.task is not None:
        turn.task.cancel()
        try:
            await turn.task
        except asyncio.CancelledError:
            pass
