"""Resident owner-side control presentation and delivery, independent of scheduling."""
from __future__ import annotations

import asyncio
import contextlib
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any, TYPE_CHECKING
from uuid import uuid4

from pal.control import interactions as control_interactions
from pal.control.contracts import ControlAction, ControlDelivery, ControlRoute
from pal.control.presentation import markdown_status_block, markdown_status_field
from pal.control.routing import route_from_channel_envelope
from tests.legacy_host import control_presentation as core_interactions
from pal.execution import CapabilityCall
from pal.foundation import AttachmentSpec, EventEnvelope
from pal.foundation.diagnostics import exception_reason
from pal.llm.compaction_engine import CompactionRunResult
from pal.memory.compact import compact_normalization_diagnostics, memory_candidates_from_compact_result
from pal.memory.contracts import MEMORY, MemoryCompactResult
from pal.shared import ChannelEnvelope, EventKind, SourceKind, TurnDeliveryBinding

if TYPE_CHECKING:
    from pal.core.main_context import MainContext


class ResidentControlDelivery:
    """Shared business effects; callers supply the resident's resolved context."""

    context: MainContext

    def _derive_channel_control_scope_key(self, channel_envelope: ChannelEnvelope) -> str:
        opening_binding = channel_envelope.opening_delivery_binding
        if opening_binding is not None:
            return opening_binding.control_scope_key
        return self.context.control_scope_resolver(
            endpoint_id=channel_envelope.endpoint.endpoint_id,
            channel_kind=channel_envelope.endpoint.channel_kind,
            reply_target=channel_envelope.response_handle.reply_target,
            payload=channel_envelope.event.payload if isinstance(channel_envelope.event.payload, dict) else {},
        )

    def _delivery_binding_for_envelope(
        self,
        channel_envelope: ChannelEnvelope,
    ) -> TurnDeliveryBinding:
        binding = channel_envelope.opening_delivery_binding
        if binding is not None:
            return binding
        return TurnDeliveryBinding.from_envelope(
            channel_envelope,
            control_scope_key=self._derive_channel_control_scope_key(channel_envelope),
        )

    async def publish_control_catalog_async(self, *, endpoint_id: str | None = None) -> None:
        control_plane = self.context.port_registry.get("control:control")
        channel_runtime = self.context.port_registry.get("channel:channel")
        if control_plane is None or channel_runtime is None:
            return
        queue_endpoint_status = getattr(channel_runtime, "queue_endpoint_status", None)
        if not callable(queue_endpoint_status):
            return
        if endpoint_id:
            await self._deliver_control_delivery_async(control_interactions.control_catalog_delivery(control_plane, endpoint_id))
            return
        list_endpoints = getattr(channel_runtime, "list_endpoints", None)
        if not callable(list_endpoints):
            return
        for endpoint in list_endpoints():
            await self._deliver_control_delivery_async(
                control_interactions.control_catalog_delivery(control_plane, endpoint.endpoint.endpoint_id)
            )

    async def _deliver_compact_candidates_async(
        self, action: ControlAction, result: MemoryCompactResult,
    ) -> None:
        normalization_diagnostics = compact_normalization_diagnostics(result)
        memory_candidates = memory_candidates_from_compact_result(result)
        if memory_candidates:
            source_ref = f"compact_{uuid4().hex[:12]}"
            delivery = self.context.require_port(MEMORY).stage_memory_proposal(
                {
                    "source_kind": "pal_compact",
                    "source_ref": source_ref,
                    "source_label": "Pal compact",
                    "candidate_batch_id": source_ref,
                    "memory_candidates": memory_candidates,
                    "normalization_diagnostics": normalization_diagnostics,
                },
                action.route,
            )
            if delivery is not None:
                await self._deliver_control_delivery_async(delivery, fallback_route=action.route)

    async def _handle_route_reply_async(self, action: ControlAction) -> None:
        route = action.route
        if route is None:
            return
        text = str(action.args.get("text") or action.args.get("message") or action.notes or "").strip()
        if text:
            await self._deliver_control_delivery_async(control_interactions.delivery_for_reply(route, text))

    async def _handle_invoke_capability_async(self, action: ControlAction) -> None:
        capability_name = str(action.target_id or "").strip()
        if not capability_name:
            await self._reply_to_route_async(action.route, "Missing capability target.")
            return
        result = await self.context.execution_runtime.execute_async(
            CapabilityCall(name=capability_name, args=dict(action.args))
        )
        await self._complete_action_reply_async(action, result.user_text)

    async def _render_reset_prompt_async(self, request) -> None:
        request.expired_delivery = control_interactions.terminal_delivery_for_interaction(
            request.route, interaction_id=request.request_id, interaction_kind="reset_confirm",
            text="This reset request expired.", delivery_kind="interactive_expire")
        already_opened = bool(request.payload.get("opened"))
        request.payload["opened"] = True
        await self._deliver_control_delivery_async(
            core_interactions.reset_confirm_delivery(request, already_opened=already_opened)
        )

    async def _complete_compact_reply_async(self, action: ControlAction, text: str) -> None:
        await self._complete_action_reply_async(action, text)

    async def _complete_action_reply_async(self, action: ControlAction, text: str) -> None:
        await self._deliver_control_delivery_async(control_interactions.terminal_delivery_for_action(action, text))

    async def _flush_control_status_async(
        self,
        route: ControlRoute | None,
    ) -> None:
        if route is None:
            return
        channel_runtime = self.context.port_registry.get("channel:channel")
        flush_status = getattr(channel_runtime, "flush_endpoint_status", None)
        if not callable(flush_status):
            return
        flush_status(route.endpoint_id)
        # Async channel providers schedule transport work from the synchronous
        # outbox flush. Yield once so the consumed UI starts moving before the
        # potentially long compaction request is dispatched.
        await asyncio.sleep(0)

    async def _deliver_control_delivery_async(
        self,
        delivery: ControlDelivery,
        *,
        fallback_route: ControlRoute | None = None,
        require_provider: bool = False,
    ) -> bool:
        route = delivery.route or fallback_route
        if delivery.delivery_kind == "reply":
            text = delivery.text or str(delivery.payload.get("text") or "")
            if text:
                if not require_provider:
                    return await self._reply_to_route_async(route, text)
                return await self._reply_to_route_async(
                    route, text, require_provider=require_provider
                )
            return True
        if delivery.delivery_kind == "endpoint_status":
            channel_runtime = self.context.port_registry.get("channel:channel")
            queue_endpoint_status = getattr(channel_runtime, "queue_endpoint_status", None)
            if not callable(queue_endpoint_status):
                return not require_provider
            endpoint_id = delivery.endpoint_id or (route.endpoint_id if route is not None else "")
            status_kind = str(delivery.payload.get("status_kind") or "").strip()
            status_payload = delivery.payload.get("payload")
            if not isinstance(status_payload, dict):
                status_payload = {
                    key: value
                    for key, value in delivery.payload.items()
                    if key not in {"status_kind", "payload"}
                }
            if endpoint_id and status_kind:
                if require_provider:
                    endpoint = channel_runtime.get_endpoint(endpoint_id)
                    if endpoint is None or not endpoint.attached or not endpoint.enabled:
                        return False
                result = queue_endpoint_status(endpoint_id, status_kind, payload=dict(status_payload))
                return result is not None or not require_provider
            return not require_provider
        if delivery.delivery_kind == "attachment":
            envelope = self._route_to_channel_envelope(
                route,
                require_provider=require_provider,
            )
            if envelope is None:
                return False
            path = Path(str(delivery.payload.get("path") or "")).expanduser()
            if not path.is_file():
                return False
            channel_runtime = self.context.port_registry.get("channel:channel")
            queue_attachment = getattr(channel_runtime, "queue_attachment", None)
            if not callable(queue_attachment):
                return not require_provider
            queue_attachment(
                self._delivery_binding_for_envelope(envelope),
                AttachmentSpec(
                    path=str(path.resolve()),
                    caption=str(delivery.payload.get("caption") or ""),
                    file_name=str(delivery.payload.get("file_name") or path.name),
                    mime_type=str(delivery.payload.get("mime_type") or ""),
                ),
            )
            return True
        if delivery.delivery_kind in control_interactions.INTERACTIVE_DELIVERY_KINDS:
            if delivery.interaction is None:
                if delivery.text:
                    if not require_provider:
                        return await self._reply_to_route_async(route, delivery.text)
                    return await self._reply_to_route_async(
                        route,
                        delivery.text,
                        require_provider=require_provider,
                    )
                return True
            payload = dict(delivery.payload)
            payload["spec"] = delivery.interaction
            if delivery.text:
                payload["text"] = delivery.text
            if not require_provider:
                return await self._status_to_route_async(
                    route,
                    delivery.delivery_kind,
                    payload,
                )
            return await self._status_to_route_async(
                route,
                delivery.delivery_kind,
                payload,
                require_provider=require_provider,
            )
        return True

    async def _reply_to_route_async(
        self,
        route: ControlRoute | None,
        text: str,
        *,
        require_provider: bool = False,
        wait: bool = False,
    ) -> bool:
        envelope = self._route_to_channel_envelope(
            route,
            require_provider=require_provider,
        )
        if envelope is None:
            return False
        channel_runtime = self.context.require_port("channel:channel")
        reply_id = channel_runtime.queue_reply(
            self._delivery_binding_for_envelope(envelope),
            text,
        )
        if wait:
            return bool(await channel_runtime.wait_for_reply(reply_id))
        return True

    async def _status_to_route_async(
        self,
        route: ControlRoute | None,
        kind: str,
        payload: dict[str, Any],
        *,
        require_provider: bool = False,
    ) -> bool:
        envelope = self._route_to_channel_envelope(
            route,
            require_provider=require_provider,
        )
        if envelope is None:
            return False
        channel_runtime = self.context.require_port("channel:channel")
        channel_runtime.queue_status(
            self._delivery_binding_for_envelope(envelope),
            kind,
            payload=payload,
        )
        return True

    def _route_from_channel_envelope(self, channel_envelope: ChannelEnvelope) -> ControlRoute:
        return route_from_channel_envelope(channel_envelope, scope_resolver=self.context.control_scope_resolver)

    def _route_to_channel_envelope(
        self,
        route: ControlRoute | None,
        *,
        require_provider: bool = False,
    ) -> ChannelEnvelope | None:
        if route is None:
            return None
        channel_runtime = self.context.port_registry.get("channel:channel")
        endpoint = channel_runtime.get_endpoint(route.endpoint_id) if channel_runtime is not None else None
        if require_provider:
            if endpoint is None or not endpoint.attached or not endpoint.enabled:
                return None
            inspect_health = getattr(endpoint, "inspect_health", None)
            health = inspect_health() if callable(inspect_health) else {}
            if isinstance(health, dict) and health.get("healthy") is False:
                return None
        endpoint_config = endpoint.endpoint if endpoint is not None else None
        if endpoint_config is None:
            from pal.shared import EndpointConfig, ResponseHandle

            endpoint_config = EndpointConfig(
                endpoint_id=route.endpoint_id,
                channel_kind=route.channel_kind,
                binding_key=route.control_scope_key,
            )
            response_handle = ResponseHandle(endpoint_id=route.endpoint_id, reply_target=dict(route.reply_target))
        else:
            response_handle = endpoint.build_response_handle(reply_target=dict(route.reply_target))
        opening_binding = TurnDeliveryBinding(
            endpoint=endpoint_config,
            response_handle=response_handle,
            control_scope_key=route.control_scope_key,
            correlation_id=route.correlation_id,
        )
        return ChannelEnvelope(
            event=EventEnvelope(
                event_kind=EventKind.CONTROL_ACTION,
                source_kind=SourceKind.CONTROL,
                payload={},
                correlation_id=route.correlation_id,
            ),
            endpoint=endpoint_config,
            response_handle=response_handle,
            opening_delivery_binding=opening_binding,
        )

    async def _handle_admitted_control_action_async(
        self, action: ControlAction, *, require_provider: bool = False,
    ) -> bool | None:
        status_route = action.route or (action.delivery.route if action.delivery is not None else None)
        typing_payload = {"typing_owner": f"control:{uuid4().hex}"}
        with contextlib.suppress(Exception):
            await self._status_to_route_async(status_route, "typing_start", typing_payload)
        try:
            if action.delivery is not None:
                return await self._deliver_control_delivery_async(
                    action.delivery, fallback_route=action.route, require_provider=require_provider)
            if not await self.context.control_action_registry.handle(action):
                await self.control_runtime.reply(action, f"Control action '{action.action_kind}' is not registered.")
        finally:
            with contextlib.suppress(Exception):
                await self._status_to_route_async(status_route, "working_stop", typing_payload)

    async def _handle_show_log_async(self, action: ControlAction) -> None:
        await self._deliver_control_delivery_async(
            core_interactions.log_panel_delivery(action.route, bool(self.state.prompt_log_enabled))
        )

    async def _handle_set_log_async(self, action: ControlAction) -> None:
        enabled = bool(action.args.get("prompt_log_enabled"))
        self.state.prompt_log_enabled = enabled
        errors = await self.control_runtime.notify("core.prompt_log.changed", {"enabled": enabled})
        message = ("Debug logging enabled for new turns and Bunshin role runs." if enabled
                   else "Debug logging disabled for new turns and Bunshin role runs.")
        if errors:
            message = (
                f"Core debug logging {'enabled' if enabled else 'disabled'} for new turns. "
                "Some dependent runtimes did not confirm the update; their state may differ.\n"
                + "\n".join(f"{owner}: {error}" for owner, error in errors.items())
            )
        await self.control_runtime.reply(action, message)

    async def _handle_open_reset_confirm_async(self, action: ControlAction) -> None:
        route = action.route
        if route is None:
            return
        from pal.core.contracts import PendingControlRequest

        requests = self.control_runtime.requests
        existing = requests.get(route.control_scope_key, "reset_confirm")
        if existing is not None:
            existing.expires_at = datetime.now(timezone.utc) + timedelta(seconds=60)
            requests.put(existing)
            await self._render_reset_prompt_async(existing)
            return
        request = PendingControlRequest(
            request_id=f"reset_{uuid4().hex[:12]}",
            request_kind="reset_confirm",
            control_scope_key=route.control_scope_key,
            route=route,
            expires_at=datetime.now(timezone.utc) + timedelta(seconds=60),
            payload={},
        )
        requests.put(request)
        await self._render_reset_prompt_async(request)

    async def _handle_cancel_reset_confirm_async(self, action: ControlAction) -> None:
        route = action.route
        if route is None:
            return
        request_id = str(action.args.get("request_id") or action.args.get("interaction_id") or "").strip()
        requests = self.control_runtime.requests
        request = requests.get(route.control_scope_key, "reset_confirm")
        if request is not None and request.request_id == request_id:
            requests.remove(route.control_scope_key, "reset_confirm")
        await self._complete_action_reply_async(action, "Reset cancelled.")

    async def _handle_reset_memory_async(self, action: ControlAction) -> None:
        route = action.route
        if route is None:
            return
        request_id = str(action.args.get("request_id") or "").strip()
        requests = self.control_runtime.requests
        request = requests.get(route.control_scope_key, "reset_confirm")
        if request is None or request.request_id != request_id:
            await self._complete_action_reply_async(action, "Reset request is missing, expired, or already consumed.")
            return
        if request.expired:
            await requests.expire(request)
            return
        reset_applied = await self._execute_soft_reset_async(request)
        requests.remove(route.control_scope_key, "reset_confirm")
        await self._complete_action_reply_async(
            action,
            (
                "Soft reset complete. L1/L2 and working memory projection were cleared."
                if reset_applied
                else "Soft reset was not applied. Inspect core diagnostics for a drain timeout or recovery storage failure."
            ),
        )


    async def _deliver_resident_status_async(self, action: ControlAction, activity: str, active_turns: int, queued_messages: int) -> None:
        blocks = [markdown_status_block(
            "🤖 Pal status",
            markdown_status_field("State", activity),
            markdown_status_field("Active turns", active_turns),
            markdown_status_field("Queued messages", queued_messages),
        )]
        for owner, status in tuple(self.context.control_action_registry.status_providers.items()):
            try:
                text = status().strip()
            except Exception as exc:
                text = markdown_status_field(f"{owner} status unavailable", exception_reason(exc))
            if text:
                blocks.append(text)
        await self._deliver_control_delivery_async(
            control_interactions.terminal_delivery_for_action(action, "\n\n".join(blocks))
        )

    async def _finish_manual_compact_async(self, action: ControlAction, run_result: CompactionRunResult) -> None:
        if not run_result.success:
            message = f"Compaction did not complete ({run_result.status})."
            if run_result.status == "base_over_budget":
                # B05: the fixed base (system prompt + tools shell) exceeds
                # the context window on its own.  Compacting history cannot
                # fix that, and the base was not trimmed to fake a fit.
                message = (
                    "Compaction cannot help: the fixed base (system prompt "
                    "and tools) already exceeds the context window by "
                    "itself. Reduce the base or switch to a larger endpoint; "
                    "history was left unchanged."
                )
            if run_result.user_notice:
                message += "\n" + run_result.user_notice
            await self._complete_compact_reply_async(action, message)
            return
        result = run_result.memory_result
        reply_text = "Context compacted."
        if result is not None and str(result.summary or "").strip():
            reply_text += " Continuity summary updated."
        normalization_diagnostics = compact_normalization_diagnostics(result)
        if normalization_diagnostics:
            reply_text += f" {len(normalization_diagnostics)} optional format issues normalized or skipped."
        if run_result.user_notice:
            reply_text += "\n" + run_result.user_notice
        await self._complete_compact_reply_async(
            action,
            reply_text,
        )
        if result is not None:
            await self._deliver_compact_candidates_async(action, result)
