"""Owner-local Python effects; the native resident alone schedules turns.

This composition supplies production services to AgentTurnRuntime. It never
constructs PalCore, TurnManager, a resident mailbox, or a Python TurnProgram.
Only the fixture model transport and fixture capability bodies replace I/O.
"""

from __future__ import annotations

import asyncio
import sys
from pathlib import Path
from contextlib import ExitStack
from typing import Any

# The isolated demo omits the checkout root. Load only its test package here.
_checkout = str(Path(__file__).resolve().parents[3])
sys.path.insert(0, _checkout)
try:
    import tests.legacy_host
finally:
    sys.path.remove(_checkout)
from tests.legacy_host.agent_turn_runtime import AgentTurnRuntime, AgentTurnRuntimeState
from pal.core.main_context import MainContext
from tests.legacy_host.prompt import MinimalOperatingRulesPromptFragmentProvider
from pal.core.runtime_config import RuntimeConfig
from pal.core.runtime_state import RuntimeSnapshotCoordinator
from pal.core.tool_surface import ToolSurface
from pal.core.turns import ExternalTurnContext, LLMPreflightEffect, LLMRequestEffect, ToolCallEffect
from pal.execution.backend import build_execution_runtime
from pal.foundation import EventEnvelope, PalV2Database
from pal.llm import EndpointResolver, LLMRuntime
from tests.legacy_host.llm_registration import register_with_core as register_llm
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.repository import PalRuntimeSettingModel, RuntimeSettingRepository
from pal.llm.shapes.base import _JSONFrame
from pal.memory import register_with_core as register_memory
from pal.memory.persistence.contracts import RESIDENT_HISTORY
from pal.memory.persistence.owner import ResidentHistory, ResidentHistoryPromptProvider
from pal.shared import EventKind, LLMFinishReason, LLMPreflightStatus, PromptAssemblyContext, SourceKind

from pal_native_fixture_contract import endpoint_model, fixture_tool_handle, fixture_tool_result
from pal_native_provider_observation import provider_observation


class FixtureModelTransport:
    def __init__(self) -> None:
        self.rows = ()
        self.request = None

    def attach(self, rows: Any) -> None:
        if not rows:
            raise ValueError("the fixture has no provider frames for this generation")
        self.rows = tuple(rows)
        self.request = None

    def frames(self, endpoint: Any, request: Any):
        if self.request is not None or not self.rows:
            raise RuntimeError("fixture generation attempted a second or unbound model send")
        self.request = request
        for index, row in enumerate(self.rows, start=1):
            yield _JSONFrame(index, row["payload"])

    def activate_endpoint(self, endpoint_id: str) -> None:
        pass

    def close(self) -> None:
        self.rows = ()


class NativeRoundHost:
    """One interpreter owner and its real LLM, Memory and Execution effects."""

    def __init__(self, config: Any, memory: Any, journal: Any, spec_hash: str,
                 diagnostics: list[dict[str, Any]], tool_rows: Any) -> None:
        self.loop = asyncio.new_event_loop()
        self.closed = False
        with ExitStack() as cleanup:
            cleanup.callback(self._close_loop)
            self._assemble(config, memory, journal, spec_hash, diagnostics, tool_rows, cleanup)
            self._cleanup = cleanup.pop_all()

    def _assemble(self, config, memory, journal, spec_hash, diagnostics, tool_rows, cleanup):
        self.runtime_config = RuntimeConfig(runtime_root=config.recovery_root)
        self.database = PalV2Database(config.recovery_root / "runtime.sqlite3")
        cleanup.callback(self.database.close)
        self.database.initialize([PalRuntimeSettingModel])
        self.transport = FixtureModelTransport()
        endpoint = endpoint_model(config.wire)
        self.llm = LLMRuntime(
            EndpointResolver(endpoints=(endpoint,)), RuntimeSettingRepository(),
            endpoint_invoker=ShapeEndpointInvoker(transport=self.transport), config=self.runtime_config,
        )
        cleanup.callback(self.llm.close)
        self.llm.refresh_runtime_settings()
        self.llm.refresh_llm_endpoints()
        self.llm.set_active_endpoint(endpoint.endpoint_id)
        execution = build_execution_runtime()
        cleanup.callback(lambda: self.run(execution.shutdown_async()))
        self.context = MainContext(execution_runtime=execution)
        self.context.execution_runtime.runtime_root = config.recovery_root
        register_memory(self.context, memory)
        register_llm(self.context, self.llm)
        self.context.prompt_fragment_registry.register(MinimalOperatingRulesPromptFragmentProvider())
        self.context.prompt_fragment_registry.register(ResidentHistoryPromptProvider(config.recovery_root))
        self.coordinator = RuntimeSnapshotCoordinator(self.context.module_registry)
        self.history = ResidentHistory(config.recovery_root, self.context, diagnostics,
            coordinator=self.coordinator, spec_hash=lambda: spec_hash, timezone_name="UTC")
        # One journal object for restore and all actual history checkpoints.
        self.history.store = journal
        self.context.port_registry.register(RESIDENT_HISTORY, self.history)
        self._pending_tool_response: tuple[str, str, Any] | None = None
        self.tools = fixture_tool_handle(tool_rows, self._fixture_tool, self._fixture_tool_async)
        self.context.execution_runtime.mount_subtree(self.tools)
        self.agent = AgentTurnRuntime.build(
            context=self.context, config=self.runtime_config,
            state=AgentTurnRuntimeState(diagnostics=diagnostics),
            debug_log_prompt=lambda *_: None, debug_log_outcome=lambda *_: None,
            debug_log_reply=lambda *_: None,
            build_llm_tool_contracts=ToolSurface(self.context).build_llm_tool_contracts,
            handle_failure_async=self._unsupported_failure,
            render_failure_feedback_text=str,
            should_enter_failure_flow_for_tool_result=lambda _: False,
            handle_llm_provider_errors=False,
        )
        self.turn: ExternalTurnContext | None = None
        self.assembly: PromptAssemblyContext | None = None

    def _fixture_tool(self, name: str, call: Any) -> Any:
        pending = self._pending_tool_response
        call_id = str(getattr((call.meta or {}).get("tool_call"), "call_id", ""))
        if pending is None or pending[:2] != (call_id, name):
            raise RuntimeError(f"fixture tool {name} has no response bound to this call")
        self._pending_tool_response = None
        return fixture_tool_result(pending[2])

    async def _fixture_tool_async(self, name: str, call: Any) -> Any:
        return self._fixture_tool(name, call)

    @staticmethod
    async def _unsupported_failure(*args: Any, **kwargs: Any) -> Any:
        raise RuntimeError("resident failure orchestration is not in this fixture slice")

    def run(self, coroutine):
        return self.loop.run_until_complete(coroutine)

    def restore(self, snapshot: Any) -> None:
        self.history.protect(snapshot)
        self.run(self.coordinator.restore(snapshot))

    def open(self, turn: str, message_id: str, text: str, delivery_binding: Any) -> None:
        event = EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind=SourceKind.CHANNEL,
            payload={"text": text}, event_id=message_id, correlation_id=message_id)
        self.open_event(turn, event, delivery_binding, message_id)

    def open_event(self, turn: str, event: EventEnvelope, delivery_binding: Any, correlation_id: str) -> None:
        if self.turn is not None and self.agent.executor.memory.current.active_l1_turn(self.turn.turn_id) is not None:
            raise ValueError("cannot replace an open native effect context")
        self.turn = ExternalTurnContext(turn_id=turn, correlation_id=correlation_id,
            opening_event=event, delivery_binding=delivery_binding,
            control_scope_key=delivery_binding.control_scope_key,
            turn_settings_snapshot={**self.llm.snapshot_turn_settings().to_payload(), "prompt_log_enabled": False})
        self.assembly = PromptAssemblyContext(event=event)
        self.agent.executor._begin_l1_turn(self.turn, self.assembly)

    def preflight(self) -> str:
        if self.turn is None or self.assembly is None:
            raise ValueError("no open native turn")
        effect = LLMPreflightEffect(assembly_context=self.assembly,
            max_output_tokens=self.llm.resolve_output_budget())
        result = self.run(self.agent.executor.execute_turn_effect_async(self.turn, effect))
        if self.turn.budget_failure_feedback_text:
            raise ValueError(self.turn.budget_failure_feedback_text)
        return "needs_compaction" if result.payload.status == LLMPreflightStatus.COMPACT_REQUIRED else "prepared"

    def generate(self, turn: str, number: int, rows: Any):
        if self.turn is None or self.assembly is None or self.turn.turn_id != turn:
            raise ValueError("generation belongs to a different native turn")
        if self.turn.accepted_tool_batch_open:
            raise ValueError("generation cannot enter an unsealed tool batch")
        if self.turn.llm_round_index + 1 != number:
            raise ValueError("generation has an unexpected round ordinal")
        self.transport.attach(rows)
        executor = self.agent.executor
        effect = LLMRequestEffect(assembly_context=self.assembly,
            max_output_tokens=self.llm.resolve_output_budget())
        prepared = executor.prepare_llm_round(effect, self.turn, deferred=True)
        try:
            outcome = self.run(executor.generate_prepared_llm_round(prepared))
            if outcome.finish_reason in {LLMFinishReason.ERROR, LLMFinishReason.COMPACT_REQUIRED}:
                raise RuntimeError(f"fixture generation did not finish: {outcome.finish_reason}: {outcome.text}")
            if self.transport.request is None:
                raise RuntimeError("generation returned without an observed provider request")
            evidence = provider_observation(self.llm.last_request, self.transport.request,
                self.llm.active_endpoint_id)
            return prepared, evidence
        except BaseException:
            executor.abandon_prepared_llm_round(prepared)
            raise

    def accept(self, prepared):
        executor = self.agent.executor
        try:
            return self.run(executor.accept_prepared_llm_round(prepared)).response.message
        finally:
            executor.abandon_prepared_llm_round(prepared)

    def abandon(self, prepared) -> None:
        self.agent.executor.abandon_prepared_llm_round(prepared)

    def next_tool_call(self, turn: str, call_id: str):
        if self.turn is None or self.turn.turn_id != turn or not self.turn.accepted_tool_batch_open:
            return None
        if self.agent.executor.memory.current.active_l1_turn(turn) is None:
            return None
        index = len(self.turn.pending_tool_results)
        if index >= len(self.turn.pending_tool_call_batch):
            return None
        call = self.turn.pending_tool_call_batch[index]
        if call.call_id != call_id or self.context.execution_runtime.get_tool_spec(call.name) is None:
            return None
        return call

    def invoke(self, turn: str, call_id: str, name: str, response: Any) -> bool:
        call = self.next_tool_call(turn, call_id)
        if call is None or call.name != name or self._pending_tool_response is not None:
            raise ValueError("fixture response does not bind the next published tool call")
        self._pending_tool_response = (call_id, name, response)
        try:
            result = self.run(self.agent.executor.invoke_tool_effect(
                ToolCallEffect(tool_call=call), self.turn, deferred_seal=True))
            if self._pending_tool_response is not None:
                raise RuntimeError("production Execution did not invoke the bound fixture body")
            return bool(result.payload.ok)
        finally:
            self._pending_tool_response = None

    def seal_round(self, turn: str, number: int) -> str:
        if self.turn is None or self.turn.turn_id != turn or self.turn.llm_round_index != number:
            raise ValueError("round seal belongs to another native round")
        executor = self.agent.executor
        if self.turn.accepted_tool_batch_open:
            saved = self.run(executor.seal_completed_tool_batch(self.turn))
        else:
            saved = self.run(executor._checkpoint_resident_async(turn, "round", self.turn))
        return "saved" if saved else "degraded"

    def checkpoint(self, reason: str) -> str:
        saved = self.run(self.history.checkpoint_async(reason, rebase=reason in {"close_turn", "clean_shutdown", "restore"}))
        return "saved" if saved else "degraded"

    def shutdown(self) -> None:
        if self.closed:
            return
        self.closed = True
        async def drain() -> None:
            if self.history.tasks:
                await asyncio.gather(*tuple(self.history.tasks))
        try:
            self.run(drain())
        finally:
            self._cleanup.close()

    def _close_loop(self) -> None:
        try:
            self.run(self.loop.shutdown_asyncgens())
            self.run(self.loop.shutdown_default_executor())
        finally:
            self.loop.close()
