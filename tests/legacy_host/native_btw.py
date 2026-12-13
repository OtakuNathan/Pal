"""Temporary native turn with a borrowed, non-persistent read-only context."""
from __future__ import annotations

import asyncio
from typing import Any, Mapping, TYPE_CHECKING

from pal.control.contracts import ControlAction
from tests.legacy_host.btw import BtwServices, prepare_btw_services
from tests.legacy_host.agent_turn_runtime import AgentTurnGuardHost
from pal.core.native_backend import load_native_extension
from tests.legacy_host.tool_stagnation import NativeToolStagnationGuard
from pal.core.core_events import TURN_END, TURN_START
from tests.legacy_host.native_bridge import NativeLease, NativeResidentBridge
from tests.legacy_host.native_control_admission import NativeControlLease
from tests.legacy_host.native_effects import NativeRoundEffects
from pal.core.turns import ExternalTurnContext
from pal.foundation import EventEnvelope
from pal.foundation.diagnostics import exception_reason
from pal.shared import ChannelEnvelope, TurnDeliveryBinding

if TYPE_CHECKING:
    from tests.legacy_host.native_host import NativeCoreHost


class _SideEffects(NativeRoundEffects):
    def __init__(self, services: BtwServices, core_mode: str, terminal: asyncio.Event) -> None:
        self.terminal = terminal
        self.exit_kind = "aborted"
        services.runtime.state.resident_execution_lifetime_id = services.turn_id

        def context_factory(lease: NativeLease, event: EventEnvelope, binding: TurnDeliveryBinding,
                            correlation: str) -> ExternalTurnContext:
            return ExternalTurnContext(turn_id=lease.turn, opening_event=event,
                delivery_binding=binding, correlation_id=correlation,
                control_scope_key=binding.control_scope_key, turn_settings_snapshot=dict(services.settings),
                preferred_llm_endpoint_id=services.endpoint_id, preferred_llm_model_id=services.model_id)

        super().__init__(services.runtime, capacity=1, core_mode=core_mode,
            transient=True, context_factory=context_factory)

    async def execute_effect(self, operation: str, args: list[Any]) -> Mapping[str, Any]:
        try:
            return await super().execute_effect(operation, args)
        finally:
            if operation == "close_turn":
                self.exit_kind = args[3]
                self.terminal.set()


class NativeBtwSession:
    """The parent FF slot covers the entire lifetime of this native child.

    The child has its own native program and borrowed Memory/Execution
    owner; it never creates a resident L1 checkpoint or a Python TurnProgram.
    """

    def __init__(self, core: NativeCoreHost, action: ControlAction, lease: NativeControlLease) -> None:
        self.core = core
        self.action = action
        self.lease = lease
        self.services = prepare_btw_services(core, action,
            guard_host=AgentTurnGuardHost(NativeToolStagnationGuard(load_native_extension(), core.config)))
        self.turn_id = self.services.turn_id
        self.terminal = asyncio.Event()
        self.stop_requested = asyncio.Event()
        self.effects = _SideEffects(self.services, core.state.mode, self.terminal)
        try:
            self.bridge = NativeResidentBridge(self.effects, queued_users=1, queued_events=8, transient=True)
        except BaseException:
            self._release_business()
            raise
        self.task: asyncio.Task[None] | None = None
        binding = self.services.binding
        self.event_payload = {"turn_id": self.turn_id, "turn_kind": "btw", "scope_key": binding.control_scope_key,
            "endpoint_id": binding.endpoint.endpoint_id, "channel_kind": binding.endpoint.channel_kind,
            "reply_target": dict(binding.response_handle.reply_target)}

    def start(self) -> None:
        self.task = asyncio.create_task(self._run(), name=f"native.btw:{self.turn_id}")

    def request_stop(self) -> None:
        self.stop_requested.set()
        self.bridge.request_stop()

    def _release_business(self) -> None:
        services = self.services
        for release in (services.memory.history.clear,
                        lambda: services.snapshots.finish_turn(self.turn_id),
                        lambda: services.execution.unbind_result_history(services.memory),
                        lambda: services.llm.release_context(self.turn_id),
                        services.execution.logical_state.close):
            try:
                release()
            except Exception as error:
                self.core.state.diagnostics.append({"kind": "native.btw.cleanup", "turn_id": self.turn_id,
                    "error": exception_reason(error)})

    async def _run(self) -> None:
        status = "failed"
        announced = False
        try:
            if not self.stop_requested.is_set():
                self.core.context.core_event_bus.emit(TURN_START, self.event_payload)
                announced = True
                binding = self.services.binding
                envelope = ChannelEnvelope(self.services.event, binding.endpoint, binding.response_handle, binding)
                result = await self.effects.post_user_async(self.bridge, envelope)
                if result != "queued":
                    raise RuntimeError(f"temporary native ingress {result}")
                finished = asyncio.create_task(self.terminal.wait())
                stopped = asyncio.create_task(self.stop_requested.wait())
                try:
                    await asyncio.wait({finished, stopped}, return_when=asyncio.FIRST_COMPLETED)
                finally:
                    for waiter in (finished, stopped):
                        waiter.cancel()
                    await asyncio.gather(finished, stopped, return_exceptions=True)
            report = await self.bridge.close()
            if self.stop_requested.is_set() or self.effects.exit_kind == "interrupted":
                status = "interrupted"
            elif report["clean"] and self.effects.exit_kind == "completed":
                status = "success"
            else:
                self.core.state.diagnostics.append({"kind": "native.btw.drain", "turn_id": self.turn_id, "report": report})
                await self.core._reply_to_route_async(self.action.route, "Side question did not complete.")
        except Exception as error:
            self.core.state.diagnostics.append({"kind": "native.btw.failed", "turn_id": self.turn_id,
                "error": exception_reason(error)})
            if not self.stop_requested.is_set():
                await self.core._reply_to_route_async(self.action.route, f"Side question failed: {exception_reason(error)}")
        finally:
            try:
                await self.bridge.close()
                self.effects.release_unadmitted_inputs()
                await self.services.execution.finish_transient_turn(self.turn_id)
            except Exception as error:
                status = "failed"
                self.core.state.diagnostics.append({"kind": "native.btw.cleanup", "turn_id": self.turn_id,
                    "error": exception_reason(error)})
            finally:
                self._release_business()
                try:
                    if announced:
                        self.core.context.core_event_bus.emit(TURN_END, {**self.event_payload, "status": status})
                finally:
                    try:
                        if not await self.core.bridge.controls.release(self.lease):
                            raise RuntimeError("temporary native parent lease was not current")
                    finally:
                        self.core.retire_btw(self)
