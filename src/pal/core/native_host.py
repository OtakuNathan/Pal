"""Native resident composition over the real Pal service owners.

There is no PalCore, MainLoop, TurnManager, Python turn program, or Python
admission queue here. The production bootstrap can mount this owner alongside
the same module registry, provider contracts, Memory and Execution runtimes.
"""
from __future__ import annotations

import asyncio
from collections.abc import Awaitable, Callable
from dataclasses import dataclass, field
from typing import Any, TypeVar, cast

from pal.channel.ingress import ChannelIngressCompiler
from pal.channel.runtime import ChannelRuntime
from pal.control.contracts import ControlAction, ControlRoute
from pal.control.runtime_contracts import BackgroundObservation, BackgroundObservationRun, ControlBusyError, ControlRuntimeSnapshot
from pal.control.service import ControlPlane
from pal.core.agent_turn_runtime import AgentTurnGuardHost, AgentTurnRuntime
from pal.core.contracts import ControlScopeState, CoreSnapshot
from pal.core.control_requests import ControlRequests
from pal.core.control_runtime import ResidentControlRuntimeBusiness
from pal.core.mailbox import Mailbox
from pal.core.main_context import MainContext
from pal.core.memory_maintenance import SLEEP_REPLY
from pal.core.module_lifecycle import ModuleLifecycle
from pal.core.module_registry import ModuleHandle
from pal.core.native_backend import load_native_extension
from pal.core.native_bridge import NativeLease, NativeResidentBridge
from pal.core.native_btw import NativeBtwSession
from pal.core.native_control_admission import NativeControlLease
from pal.core.native_control_transactions import NativeContextChange, NativeControlTransactions
from pal.core.native_effects import NativeRoundEffects
from pal.core.native_event_owner import NativeEventOwner
from pal.core.runtime_state import RuntimeSnapshotCoordinator
from pal.core.resident_agent_services import ResidentAgentServices
from pal.core.resident_control_delivery import ResidentControlDelivery
from pal.core.runtime_config import RuntimeConfig
from pal.core.scheduling import ResidentTurnKind
from pal.core.tool_surface import ToolSurface
from pal.core.tool_stagnation import NativeToolStagnationGuard
from pal.core.turns import ExternalTurnContext, TurnContinuation, TurnOutcome
from pal.failure.contracts import FAILURE_RECOVERY
from pal.foundation import EventEnvelope
from pal.foundation.workers import join_owned_task
from pal.llm.contracts import LLM_RUNTIME
from pal.llm.native_compact_policy import bind_native_compaction_policy
from pal.memory.contracts import MEMORY
from pal.memory.persistence.contracts import RESIDENT_HISTORY
from pal.shared import ChannelEnvelope, EventKind, SourceKind, TurnDeliveryBinding
from pal.shared.maintenance import MaintenanceToken
from pal.shared.timers import TimerScopePort

T = TypeVar("T")


@dataclass
class NativeCoreState:
    """Owner-local business state, not a mirror of the resident scheduler."""
    resident_execution_lifetime_id: str = "pal:resident"
    diagnostics: list[dict[str, Any]] = field(default_factory=list)
    mode: str = "default"
    prompt_log_enabled: bool = False
    control_scopes: dict[str, ControlScopeState] = field(default_factory=dict)
    compaction_user_turn_count: int = 0
    detached_modules: set[str] = field(default_factory=set)


@dataclass
class _DirectIngress:
    mailbox: Mailbox[EventEnvelope]
    source_id: str = "core.direct"

    def prepare(self, context: MainContext) -> bool:
        return self.mailbox.has_pending()

    def drain(self, context: MainContext) -> list[EventEnvelope]:
        return self.mailbox.drain()

    def drain_bounded(self, context: MainContext, *, limit: int) -> list[EventEnvelope]:
        return self.mailbox.drain(limit=limit)


class NativeCoreHost(ResidentControlDelivery, ResidentAgentServices):
    """One owner-loop service composition, governed by the native resident."""

    state: NativeCoreState

    def __init__(self, context: MainContext, config: RuntimeConfig, *,
                 queued_users: int = 64, queued_events: int = 128) -> None:
        self.context = context
        self.config = config
        self.state = NativeCoreState()
        self.tool_surface = ToolSurface(context)
        self.module_lifecycle = ModuleLifecycle(context, self.state)
        self.failure_recovery = context.port_registry.observe(FAILURE_RECOVERY)
        native_module = load_native_extension()
        self.agent_turn_runtime = AgentTurnRuntime.build(
            context=context, config=config, state=self.state,
            guard_host=AgentTurnGuardHost(NativeToolStagnationGuard(native_module, config)),
            compaction_policy=bind_native_compaction_policy(native_module),
            debug_log_prompt=self._debug_log_prompt, debug_log_outcome=self._debug_log_outcome,
            debug_log_reply=self._debug_log_reply, build_llm_tool_contracts=self._build_llm_tool_contracts,
            frozen_llm_tool_definitions=self._frozen_llm_tool_definitions,
            handle_failure_async=self.handle_failure_async,
            render_failure_feedback_text=self._render_failure_feedback_text,
            should_enter_failure_flow_for_tool_result=self._should_enter_failure_flow_for_tool_result,
            compaction_clock_provider=lambda: self.state.compaction_user_turn_count,
        )
        self.prompt_compiler = self.agent_turn_runtime.prompt_compiler
        self.turn_executor = self.agent_turn_runtime.executor
        self.effects = NativeRoundEffects(self.agent_turn_runtime,
            capacity=queued_users + queued_events,
            settings=lambda: (self.state.mode, self.state.prompt_log_enabled),
            on_settled=self._turn_settled)
        self.event_owner = NativeEventOwner(context, prepare_user=self._prepare_user,
            submit_user=self._submit_user)
        self.bridge = NativeResidentBridge(self.effects, queued_users=queued_users, queued_events=queued_events,
            module_registry=context.module_registry, event_owner=self.event_owner,
            record_diagnostic=self._record_diagnostic)
        if self.bridge.set_serving(False) != "queued":
            raise RuntimeError("native resident could not suspend startup admission")
        self._started = False
        self._closed = False
        self._close_task: asyncio.Task[dict[str, Any]] | None = None
        self._btw_session: NativeBtwSession | None = None
        self._direct_ingress = _DirectIngress(Mailbox(on_put=self.notify_ready))
        context.event_source_registry.attach("core", self._direct_ingress)
        self.control_runtime = NativeCoreControlRuntime(self)
        context.execution_runtime.lifecycle_controller = self
        context.execution_runtime.register_provider_ref("core:turn_io", self, owner_id="core")

    def _record_diagnostic(self, kind: str, payload: dict[str, Any]) -> None:
        self.state.diagnostics.append({**payload, "kind": kind})

    def _channel(self) -> ChannelRuntime | None:
        return cast(ChannelRuntime | None, self.context.port_registry.get("channel:channel"))

    def _control_plane(self) -> ControlPlane | None:
        return cast(ControlPlane | None, self.context.port_registry.get("control:control"))

    def notify_ready(self) -> None:
        if self._started and not self._closed:
            self.bridge.notify_sources()

    def bind_async_wakeup_sources(self) -> None:
        if self._closed:
            raise RuntimeError("native resident is closed")
        channel = self._channel()
        plane = self._control_plane()
        if channel is not None:
            channel.on_ready = self.notify_ready
        if plane is not None:
            plane.on_ready = self.notify_ready
        if self.bridge.set_serving(True) != "queued":
            raise RuntimeError("native resident could not activate service ownership")
        self._started = True
        self.notify_ready()

    def receive_event(self, envelope: EventEnvelope) -> None:
        self._direct_ingress.mailbox.put(envelope)

    async def _prepare_user(self, envelope: ChannelEnvelope) -> ChannelEnvelope | None:
        # The raw user reference is already counted by native admission, so
        # a maintenance claim cannot slip between this check and transfer.
        channel = self._channel()
        if self.control_runtime.snapshot().memory_maintenance:
            if channel is not None:
                channel.queue_reply(self._delivery_binding_for_envelope(envelope), SLEEP_REPLY)
            return None
        if channel is not None:
            channel.remember_user_route(self._route_from_channel_envelope(envelope))
        await self.control_runtime.user_activity()
        return ChannelIngressCompiler(
            artifact_manager_provider=lambda: self.context.port_registry.get("artifact:artifact"),
            scope_key=self.state.resident_execution_lifetime_id,
        ).compile(envelope)

    def _submit_user(self, envelope: ChannelEnvelope) -> str:
        result = self.effects.post_user(self.bridge, envelope)
        # A notice follows a successful native queue transfer, never a claim
        # that the input has already entered the canonical conversation.
        if result == "queued" and self.bridge.snapshot()["compaction_active"]:
            channel = self._channel()
            if channel is not None:
                try:
                    channel.queue_reply(self._delivery_binding_for_envelope(envelope),
                        "A context compaction is in progress; your message is queued and has NOT entered "
                        "the conversation yet. It will be handled as soon as the compaction finishes — no need to resend.")
                except Exception as error:
                    self._record_diagnostic("busy_retry_notice_failed", {"event_id": envelope.event.event_id, "error": str(error)})
        return result

    async def _turn_settled(self, turn: ExternalTurnContext) -> None:
        event = turn.opening_event
        if event is not None and event.event_kind == EventKind.USER_MESSAGE and event.source_kind == SourceKind.CHANNEL:
            self.state.compaction_user_turn_count += 1
        binding = turn.delivery_binding
        if binding is not None and not self.bridge.snapshot()["pending_users"]:
            await self.control_runtime.notify("core.turn.settled", {
                "turn_id": turn.turn_id, "event_kind": event.event_kind if event else "",
                "source_kind": event.source_kind if event else "",
                "route": ControlRoute(binding.endpoint.endpoint_id, binding.endpoint.channel_kind,
                    dict(binding.response_handle.reply_target), binding.control_scope_key, binding.correlation_id),
            })

    def active_turn_context(self, turn_id: str | None) -> ExternalTurnContext | None:
        ctx = self.effects.context_for_turn(turn_id)
        if ctx is None and self._btw_session is not None:
            ctx = self._btw_session.effects.context_for_turn(turn_id)
        return ctx

    def active_main_turn_context(self) -> ExternalTurnContext | None:
        owner = self.bridge.snapshot()["owner"]
        return self.effects.context_for_turn(owner["turn"]) if owner is not None else None

    def snapshot_turn_settings(self) -> dict[str, Any]:
        settings = self.context.require_port(LLM_RUNTIME).snapshot_turn_settings().to_payload()
        return {**settings, "prompt_log_enabled": self.state.prompt_log_enabled}

    def resolve_turn_output_budget(self, *, preferred_endpoint_id: str | None = None) -> int:
        llm = self.context.port_registry.optional(LLM_RUNTIME)
        return (llm.resolve_output_budget(preferred_endpoint_id=preferred_endpoint_id)
            if llm is not None else self.config.fallback_max_output_tokens)

    def inspect_core_snapshot(self) -> CoreSnapshot:
        view = self.bridge.snapshot()
        return CoreSnapshot(queued_events=int(view["pending_owner_events"]),
            active_turns=int(view["phase"] != "idle") + int(view["temporary_hold"] is not None), mode=self.state.mode,
            detached_modules=sorted(self.state.detached_modules), scheduler=view)

    async def handle_control_action_async(self, action: ControlAction, *, require_provider: bool = False) -> bool | None:
        sleeping = self.control_runtime.snapshot().memory_maintenance
        spec = self.context.control_action_registry.resolve(action.action_kind)
        if sleeping and action.delivery is None and (spec is None or not spec.allow_during_maintenance):
            await self._reply_to_route_async(action.route, SLEEP_REPLY)
            return False
        channel = self._channel()
        if not sleeping and channel is not None and action.delivery is None and action.route is not None:
            channel.remember_user_route(action.route)
        return await self._handle_admitted_control_action_async(action, require_provider=require_provider)

    async def _handle_show_status_async(self, action: ControlAction) -> None:
        view = self.bridge.snapshot()
        status = self.control_runtime.snapshot()
        if status.quiescing:
            activity = "quiescing (preparing to stop)"
        elif status.memory_maintenance:
            activity = "memory_maintenance (sleeping)"
        elif view["phase"] == "finalizing":
            activity = "finalizing (finishing a turn)"
        elif view["phase"] == "running":
            activity = "in_turn (processing a turn)"
        elif view["temporary_hold"] is not None:
            activity = "in_turn (processing a side question)"
        elif status.queued_inputs:
            activity = "queued (waiting to start a turn)"
        else:
            activity = "idle"
        await self._deliver_resident_status_async(action, activity, status.active_turns, status.queued_inputs)

    async def _handle_interrupt_turn_async(self, action: ControlAction) -> None:
        if action.route is None:
            return
        view = self.bridge.snapshot()
        owner = view["owner"]
        if owner is None:
            message = "No active turn to interrupt."
        else:
            lease = NativeLease.decode(owner)
            result = self.bridge.interrupt(lease)
            if result == "queued":
                self.context.require_port(MEMORY).interrupt_compaction_for_turn(lease.turn)
                active = self.active_turn_context(lease.turn)
                message = ("Stop requested; finishing the accepted tool batch before ending this turn."
                           if active is not None and active.accepted_tool_batch_open
                           else "Interrupt requested for the current turn.")
            else:
                message = "Interrupt was not accepted. Retry when the resident can accept control input."
        await self._complete_action_reply_async(action, message)

    async def _handle_compact_memory_async(self, action: ControlAction) -> None:
        if action.route is None:
            return
        try:
            change = await self.control_runtime.begin_context_change("manual")
        except ControlBusyError as error:
            await self._complete_compact_reply_async(action, f"Compaction is unavailable: {error}.")
            return
        try:
            if not self.context.require_port(MEMORY).settled_transcripts():
                await self.control_runtime.notify("core.context_change.started", {"trigger": "manual"})
                await self._complete_compact_reply_async(action, "Nothing to compact - memory is already minimal.")
                return
            result = await change.compact()
        finally:
            await change.close()
        await self._finish_manual_compact_async(action, result)

    async def _execute_soft_reset_async(self, request: Any) -> bool:
        # A reset offer reserves native quiescence before requesting the
        # active turn's stop, but does not expose business authority until
        # native close and other active owner work have joined.
        await self.cancel_btw()
        await self.control_runtime.cancel_context_change(reason="reset")
        try:
            decision = await asyncio.wait_for(self.bridge.controls.claim("reset"), timeout=2.0)
        except asyncio.TimeoutError:
            self._record_diagnostic("native.reset.drain_timeout", {"request_id": request.request_id})
            return False
        lease = decision.lease
        if lease is None:
            self._record_diagnostic("native.reset.refused", {"reason": decision.reason})
            return False
        # The reset may have committed in Memory even when the initiating UI
        # coroutine is cancelled. Join the transaction, including its exact
        # native release, rather than inferring commit from caller cancellation.
        return await join_owned_task(asyncio.create_task(self._commit_soft_reset(lease)))

    async def _commit_soft_reset(self, lease: NativeControlLease) -> bool:
        committed = False
        try:
            self.control_runtime.requests.invalidate_context()
            self.context.require_port(MEMORY).cancel_active_compaction(reason="reset")
            await self.control_runtime.notify("core.context_change.started", {"trigger": "reset"})
            # Retiring a projection is safe even if the later Memory reset
            # fails. Retire it before exposing the new history incarnation.
            llm = self.context.require_port(LLM_RUNTIME)
            projection = llm.projection_port
            if projection is not None:
                projection.retire_projection_sessions()
            history = self.context.port_registry.optional(RESIDENT_HISTORY)
            if history is not None:
                await history.reset_async()
            else:
                await RuntimeSnapshotCoordinator(self.context.module_registry).reset("soft_reset")
            committed = True
            return True
        except Exception as error:
            self._record_diagnostic("native.reset.failed", {"error": str(error)})
            return False
        finally:
            if not await self.bridge.controls.release(lease, reset_committed=committed):
                raise RuntimeError("native reset lost its matching release")

    def turn_execution_options(self) -> dict[str, Any]:
        llm = self.context.port_registry.optional(LLM_RUNTIME)
        return {"core_mode": self.state.mode,
                "max_output_tokens": llm.resolve_output_budget() if llm is not None else self.config.fallback_max_output_tokens}

    def memory_notification_route(self) -> ControlRoute | None:
        channel = self._channel()
        return channel.last_user_route() if channel is not None else None

    def artifact_scope_for_turn(self, turn_id: str | None) -> str | None:
        if self._btw_session is not None and self._btw_session.turn_id == turn_id:
            return turn_id
        return self.state.resident_execution_lifetime_id if self.active_turn_context(turn_id) is not None else None

    def llm_capabilities_for_turn(self, turn_id: str | None) -> dict[str, Any]:
        ctx = self.active_turn_context(turn_id)
        return self.turn_executor._resolve_llm_capabilities(ctx) if ctx is not None else {}

    def capture_delivery_binding(self, turn_id: str | None) -> dict[str, Any]:
        ctx = self.active_turn_context(turn_id)
        binding = ctx.delivery_binding if ctx is not None else None
        if binding is None:
            return {}
        return {"channel_id": binding.endpoint.endpoint_id, "channel_kind": binding.endpoint.channel_kind,
                "reply_target": dict(binding.response_handle.reply_target), "control_scope_key": binding.control_scope_key}

    async def close_async(self) -> dict[str, Any]:
        if self._close_task is None:
            self._close_task = asyncio.create_task(self._close(), name="native.core.close")
        return await asyncio.shield(self._close_task)

    def begin_shutdown(self) -> None:
        self._started = False
        if self._btw_session is not None:
            self._btw_session.request_stop()
        self.bridge.request_stop()

    async def wait_effects_drained(self) -> None:
        changed = asyncio.Event()
        unsubscribe = self.bridge.subscribe_view(changed.set)
        try:
            while True:
                changed.clear()
                view = self.bridge.snapshot()
                if view["phase"] == "idle" and not view["owner_work_active"] and view["temporary_hold"] is None:
                    return
                await changed.wait()
        finally:
            unsubscribe()

    async def _close(self) -> dict[str, Any]:
        self.begin_shutdown()
        await self.cancel_btw()
        self.control_runtime.requests.close()
        try:
            await self.control_runtime.transactions.close()
            result = await self.bridge.close()
        except BaseException:
            self._close_task = None
            raise
        self._closed = True
        self.effects.release_unadmitted_inputs()
        return result

    async def _handle_start_btw_async(self, action: ControlAction) -> None:
        decision = await self.bridge.controls.claim("temporary_turn")
        if decision.lease is None:
            message = ("A side question is already running; please wait for it to finish."
                       if decision.reason == "owner_busy" else "The runtime cannot start a side question right now.")
            await self._reply_to_route_async(action.route, message)
            return
        try:
            session = NativeBtwSession(self, action, decision.lease)
            self._btw_session = session
            session.start()
        except Exception as error:
            await self.bridge.controls.release(decision.lease)
            await self._reply_to_route_async(action.route, f"Could not start side question: {error}")

    def retire_btw(self, session: NativeBtwSession) -> None:
        if self._btw_session is session:
            self._btw_session = None
        self.notify_ready()

    async def cancel_btw(self) -> None:
        session = self._btw_session
        if session is not None:
            session.request_stop()
            if session.task is not None:
                await asyncio.shield(session.task)


class NativeCoreControlRuntime(ResidentControlRuntimeBusiness):
    """The production CORE_CONTROL business port with native admission."""

    def __init__(self, core: NativeCoreHost) -> None:
        self._core = core
        self.transactions = NativeControlTransactions(core.bridge, core.context, core.turn_executor, self.notify)
        self.requests = ControlRequests(core.state.control_scopes, core.bridge.open_timer_scope(),
                                        lambda delivery: self.deliver(delivery))

    def notify_ready(self) -> None:
        self._core.notify_ready()

    async def idle_operation(self, operation: Callable[[], T]) -> T:
        return await self.transactions.idle_operation(operation)

    def can_start_background_turn(self, *, kind: ResidentTurnKind = ResidentTurnKind.BACKGROUND) -> bool:
        return bool(self._core.bridge.snapshot()["background_admission"] == "eligible")

    def delivery_binding_for_turn(self, turn_id: str | None) -> TurnDeliveryBinding | None:
        return self._core.effects.delivery_binding_for_turn(turn_id)

    async def offer_background_observation(self, observation: BackgroundObservation, *,
                                           owner: ModuleHandle | None) -> BackgroundObservationRun | None:
        return await self._core.bridge.offer_background_observation(observation, owner=owner)

    # Old third-party Python-program callers do not have native scheduling
    # authority. Built-in producers use the typed observation port above.
    def start_background_turn(self, continuation: TurnContinuation, runner: Callable[[], Awaitable[T]], *,
                              owner: ModuleHandle | None, kind: ResidentTurnKind = ResidentTurnKind.BACKGROUND) -> None:
        return None

    async def run_turn(self, continuation: TurnContinuation) -> TurnOutcome:
        raise RuntimeError("native resident accepts typed observations, not Python turn programs")

    def finish_interrupted_turn(self, turn_id: str, *, reason: str) -> None:
        raise RuntimeError("native resident owns turn interruption and joined teardown")

    async def try_enter_memory_maintenance_async(self) -> MaintenanceToken | None:
        return await self.transactions.try_enter_memory_maintenance_async()

    async def wait_for_memory_maintenance_async(self) -> None:
        await self.transactions.wait_for_memory_maintenance_async()

    def begin_memory_sleep(self, token: MaintenanceToken, *, component: str = "maintenance") -> None:
        self.transactions.begin_memory_sleep(token, component=component)

    async def leave_memory_maintenance_async(self, token: MaintenanceToken) -> bool:
        return await self.transactions.leave_memory_maintenance_async(token)

    def snapshot(self) -> ControlRuntimeSnapshot:
        view = self._core.bridge.snapshot()
        holds = view["barriers"]
        return ControlRuntimeSnapshot(active_turns=int(view["phase"] != "idle") + int(view["temporary_hold"] is not None),
            queued_inputs=int(view["pending_users"]), quiescing=any(name.startswith("quiescing") for name in holds),
            memory_maintenance="memory_maintenance" in holds, prompt_log_enabled=self._core.state.prompt_log_enabled,
            memory_maintenance_component=self.transactions.maintenance_component,
            memory_maintenance_token=self.transactions.maintenance_token)

    def busy_reason(self) -> str:
        view = self._core.bridge.snapshot()
        if view["phase"] != "idle":
            return "a turn is active or finishing"
        if view["temporary_hold"] is not None:
            return "a side question is active or finishing"
        if view["pending_users"]:
            return "earlier messages are waiting"
        if view["barriers"] or view["other_work"]:
            return "compaction or maintenance is in progress"
        return ""

    async def begin_context_change(self, trigger: str, *, claim: Callable[[], None] | None = None,
                                   max_attempts: int | None = None) -> NativeContextChange:
        return await self.transactions.begin_context_change(trigger, claim=claim, max_attempts=max_attempts)

    async def cancel_context_change(self, *, reason: str) -> None:
        await self.transactions.cancel_context_change(reason=reason)

    async def configuration_change(self, operation: Callable[[], T], *, reason: str) -> T:
        self.requests.invalidate_context()
        await self.transactions.cancel_context_change(reason=reason)
        return operation()

    def open_timer_scope(self) -> TimerScopePort:
        return self._core.bridge.open_timer_scope()
