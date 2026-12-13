"""Historical Python effect handlers for mixed-host regression tests.

No MainLoop, TurnManager, Python TurnProgram or admission queue lives here.
The owner retains domain objects and immutable channel binding references;
FF chooses the next effect and the lifetime of the generation lease.
"""
from __future__ import annotations

import asyncio
import sys
from dataclasses import dataclass
from typing import Any, Awaitable, Callable, Mapping, TYPE_CHECKING

from pal.control.runtime_contracts import BackgroundObservation
from tests.legacy_host.agent_turn_runtime import AgentTurnRuntime
from pal.core.core_events import TURN_END, TURN_START, TURN_INPUT_ADMITTED
from tests.legacy_host.interjection import interjection_input, prepare_interjection_batch, _acknowledge_cross_scope_interjection_async
from pal.core.native_backend import load_native_extension
from tests.legacy_host.native_bridge import NativeInputFull, NativeLease
from tests.legacy_host.turn_executor import PreparedLLMRound, RoundResourcePort
from pal.core.turns import ExternalTurnContext, LLMPreflightEffect, LLMRequestEffect, MailboxReplyEffect, MailboxReplyStreamUpdateEffect, MemoryCompactEffect, NativeToolPosition, ToolCallEffect
from pal.foundation import EventEnvelope
from pal.foundation.diagnostics import exception_reason, exception_report
from tests.legacy_host.native_effect_values import read_accepted_output
from pal.llm.ir import LLMMessageIR, NativeIndexedTerminalReceipt, NativeTerminalParts, NativeToolCallSequence
from pal.memory.persistence.contracts import RESIDENT_HISTORY
from pal.memory.prompt_context import completed_tool_contexts, completed_tool_context_candidates
from pal.memory.native_ingress import InterjectionMemberWire, restore_registered_message
from pal.memory.contracts import InterjectionPublishedError, InterjectionRejectedError, L1CloseKind, RegisteredInterjectionPrefix, RegisteredInterjectionPublisher, RegisteredOpeningBody
from pal.shared import ChannelStreamUpdateKind, EventKind, LLMFinishReason, LLMPreflightStatus, PromptAssemblyContext, RuntimeStatus
from pal.shared.agent_io import ChannelEnvelope, ChannelStreamUpdate, TurnDeliveryBinding

if TYPE_CHECKING:
    from tests.legacy_host.native_bridge import NativeResidentBridge


def _ok(**fields: Any) -> dict[str, Any]:
    return {"status": "ok", **fields}


def _fault(kind: str, extent: str, diagnostic: str) -> dict[str, str]:
    return {"status": "fault", "kind": kind, "extent": extent, "diagnostic": diagnostic}


def _point(saved: bool | None) -> str:
    return "saved" if saved else "degraded"


@dataclass
class _Active:
    lease: NativeLease
    context: ExternalTurnContext
    assembly: PromptAssemblyContext
    started: bool = False
    accepted_output: tuple[str, int, str] | None = None


@dataclass(frozen=True, slots=True)
class _RegisteredUserRoute:
    event_id: str
    source_kind: str
    correlation_id: str | None
    semantic_kind: str
    created_at: str
    opening_delivery_binding: TurnDeliveryBinding
    body: object

    def read_message(self, read: Callable[[object], InterjectionMemberWire] | None) -> LLMMessageIR:
        if read is None:
            raise RuntimeError("registered channel body reader is unavailable")
        return restore_registered_message(read(self.body), self.semantic_kind)

    def restore(self, read: Callable[[object], InterjectionMemberWire] | None) -> ChannelEnvelope:
        event = EventEnvelope(EventKind.USER_MESSAGE, self.source_kind, self.read_message(read),
                              self.correlation_id, self.created_at, self.event_id)
        binding = self.opening_delivery_binding
        return ChannelEnvelope(event, binding.endpoint, binding.response_handle, binding)


class NativeRoundEffects:
    """One live Python business composition, accessed only on its owning loop."""

    def __init__(self, agent: AgentTurnRuntime, *, capacity: int = 192, core_mode: str = "normal",
                 prompt_log_enabled: bool = False,
                 settings: Callable[[], tuple[str, bool]] | None = None,
                 on_settled: Callable[[ExternalTurnContext], Awaitable[None]] | None = None,
                 transient: bool = False,
                 context_factory: Callable[[NativeLease, EventEnvelope, TurnDeliveryBinding, str], ExternalTurnContext] | None = None) -> None:
        if capacity <= 0:
            raise ValueError("native input reference capacity must be positive")
        self.agent = agent
        self.executor = agent.executor
        self.capacity = capacity
        self.core_mode = core_mode
        self.prompt_log_enabled = prompt_log_enabled
        self.settings = settings
        self.on_settled = on_settled
        self.transient = transient
        self.context_factory = context_factory
        self._serial = 0
        self._users: dict[str, ChannelEnvelope | _RegisteredUserRoute] = {}
        self._background: dict[int, BackgroundObservation] = {}
        self._active: _Active | None = None
        self._draft: tuple[str, PreparedLLMRound] | None = None
        self._batch: str | None = None
        module = load_native_extension()
        self._registered_opening = module.__dict__.get("HISTORY_REGISTERED_OPENING_ENABLED", 0) == 1
        self._read_registered_body = module.__dict__.get("read_interjection_body")
        self._native_output = module.__dict__.get("NATIVE_ACCEPTED_OUTPUT_ENABLED", 0) == 1
        self._native_batch_pins = module.__dict__.get("NATIVE_BATCH_PIN_ENABLED", 0) == 1
        self._native_finalization = module.__dict__.get("TURN_FINALIZATION_OWNER_ENABLED", 0) == 1
        self._native_position = module.__dict__.get("TURN_POSITION_OWNER_ENABLED", 0) == 1
        if self._native_position and not self._native_finalization:
            raise RuntimeError("native turn position contract requires its round mode")
        self._preview_factory = module.ChannelPreview if module.__dict__.get("CHANNEL_PREVIEW_ENABLED", 0) == 1 else None
        self._round_resource_factory: Callable[[], RoundResourcePort] | None = None
        try:
            has_round_resource = module.ROUND_RESOURCE_OWNER_ENABLED == 1
        except AttributeError:
            has_round_resource = False
        if has_round_resource:
            self._round_resource_factory = lambda: module.RoundResource(True)
        self._texts: dict[str, tuple[str, int, str | NativeIndexedTerminalReceipt, str]] = {}

    def _next(self) -> str:
        self._serial += 1
        if self._serial >= 1 << 64:
            raise OverflowError("native owner identity space exhausted")
        return str(self._serial)

    def _register_user_post(self, bridge: NativeResidentBridge, envelope: ChannelEnvelope) -> tuple[str, object | None] | None:
        """Claim the reply route before FF admission and release it on refusal."""
        if (envelope.opening_delivery_binding is None or not envelope.event.event_id
                or envelope.event.event_kind != EventKind.USER_MESSAGE):
            raise ValueError("native ingress requires a normalized user envelope and opening binding")
        if len(self._users) + len(self._background) >= self.capacity:
            return None
        ref = self._next()
        register_body = self._registered_opening or (self._active is not None and self._active.lease.kind == "chat")
        pin = bridge.pin_user_body(envelope) if register_body else None
        event = envelope.event
        if pin is not None and pin[1]:
            self._users[ref] = _RegisteredUserRoute(event.event_id, event.source_kind, event.correlation_id,
                event.payload.semantic_kind, event.created_at, envelope.opening_delivery_binding, pin[0])
        else:
            self._users[ref] = envelope
        return ref, pin[0] if pin is not None else None

    def post_user(self, bridge: NativeResidentBridge, envelope: ChannelEnvelope) -> str:
        registered = self._register_user_post(bridge, envelope)
        if registered is None:
            return "full"
        ref, body = registered
        try:
            result = bridge.post_registered_user(envelope, ref, body)
        except BaseException:
            del self._users[ref]
            raise
        if result != "queued":
            del self._users[ref]
        return result

    async def post_user_async(self, bridge: NativeResidentBridge, envelope: ChannelEnvelope) -> str:
        registered = self._register_user_post(bridge, envelope)
        if registered is None:
            return "full"
        ref, body = registered
        try:
            result = await bridge.post_registered_user_async(envelope, ref, body)
        except BaseException:
            del self._users[ref]
            raise
        if result != "queued":
            del self._users[ref]
        return result

    def register_background(self, observation: BackgroundObservation) -> int:
        event = observation.event
        if (not event.event_id or event.event_kind == EventKind.USER_MESSAGE
                or not isinstance(event.payload, LLMMessageIR) or not observation.correlation_id
                or not isinstance(observation.delivery_binding, TurnDeliveryBinding)):
            raise ValueError("background input requires an internal typed observation and opening binding")
        if len(self._users) + len(self._background) >= self.capacity:
            raise NativeInputFull("native input registry is full")
        reference = int(self._next())
        self._background[reference] = observation
        return reference

    def discard_background(self, reference: int) -> bool:
        return self._background.pop(reference, None) is not None

    def delivery_binding_for_turn(self, turn_id: str | None) -> TurnDeliveryBinding | None:
        if self._active is not None and self._active.lease.turn == turn_id:
            return self._active.context.delivery_binding
        return None

    def context_for_turn(self, turn_id: str | None) -> ExternalTurnContext | None:
        return self._active.context if self._active is not None and self._active.lease.turn == turn_id else None

    def _active_for(self, turn: str, generation: int) -> _Active | None:
        value = self._active
        return value if value is not None and value.lease.turn == turn and value.lease.generation == str(generation) else None

    def abandon_generation(self, lease: NativeLease) -> None:
        if self._active is not None and self._active.lease == lease:
            self._abandon_draft()

    def latch_stop(self, lease: NativeLease) -> None:
        if self._active is None or self._active.lease != lease:
            return
        ctx = self._active.context
        ctx.stop_after_tool_batch = True
        recovery = ctx.recovery_generation_task
        if recovery is not None and not recovery.done():
            recovery.cancel()

    def _abandon_draft(self) -> None:
        if self._draft is not None:
            _, draft = self._draft
            self._draft = None
            self.executor.abandon_prepared_llm_round(draft)

    def release_unadmitted_inputs(self) -> None:
        """Call only after the native resident has joined."""
        if self._active is not None:
            self._abandon_draft()
        self._users.clear()
        self._background.clear()

    async def execute_effect(self, operation: str, args: list[Any]) -> Mapping[str, Any]:
        turn, generation, _sequence, *fields = args
        if operation == "open":
            message_id, _text, reference = fields
            entry = self._users.get(reference)
            if entry is None or message_id != turn:
                return _fault("stale", "not_applied", "unbound user envelope")
            event_id = entry.event_id if isinstance(entry, _RegisteredUserRoute) else entry.event.event_id
            if event_id != message_id:
                return _fault("stale", "not_applied", "unbound user envelope")
            body = None
            binding: TurnDeliveryBinding | None
            # L1 normalizes legacy padded keys. Only bind a native body to its exact event ID.
            if isinstance(entry, _RegisteredUserRoute) and self._registered_opening and entry.event_id == entry.event_id.strip():
                read = self._read_registered_body
                event = EventEnvelope.from_payload_reader(EventKind.USER_MESSAGE, entry.source_kind,
                    lambda: entry.read_message(read), entry.correlation_id, entry.created_at, entry.event_id)
                body = RegisteredOpeningBody(entry.body, entry.semantic_kind, lambda: event.payload)
                binding = entry.opening_delivery_binding
            else:
                envelope = entry.restore(self._read_registered_body) if isinstance(entry, _RegisteredUserRoute) else entry
                event, binding = envelope.event, envelope.opening_delivery_binding
            assert binding is not None
            return await self._open(NativeLease(turn, "chat", str(generation)), event, binding, event.correlation_id or turn,
                lambda: self._users.pop(reference), body)
        if operation == "open_background":
            reference, = fields
            observation = self._background.get(reference)
            if observation is None or observation.event.event_id != turn:
                return _fault("stale", "not_applied", "unbound background observation")
            return await self._open(NativeLease(turn, "background", str(generation)), observation.event,
                observation.delivery_binding, observation.correlation_id, lambda: self._background.pop(reference))
        active = self._active_for(turn, generation)
        if operation == "close_turn":
            return await self._close(turn, active, *fields)
        if active is None:
            return _fault("stale", "not_applied", "effect belongs to an unbound generation")
        ctx = active.context
        if self._native_finalization and operation in {"preflight", "generate", "accept"}:
            expected = {"preflight": 2 if self._native_position else 1, "generate": 2, "accept": 3}[operation]
            if len(fields) != expected or type(fields[-1]) is not bool:
                return _fault("schema", "not_applied", "invalid native round mode")
            # This is a read-only business view of the mode owned by TurnProgram.
            ctx.finalization_only = fields.pop()
        if self._native_position and operation in {"preflight", "generate", "compact", "accept", "invoke", "seal_round"}:
            if not fields or type(fields[0]) is not int or not 0 < fields[0] < (1 << 64):
                return _fault("schema", "not_applied", "invalid native round number")
        if operation == "preflight":
            if self._native_position:
                # The prompt consumes the number of already consumed attempts.
                ctx.llm_round_index = fields[0] - 1
            try:
                effect = LLMPreflightEffect(assembly_context=active.assembly,
                    max_output_tokens=self.executor.llm.current.resolve_output_budget(preferred_endpoint_id=ctx.preferred_llm_endpoint_id))
                advice = await self.executor.execute_turn_effect_async(ctx, effect)
            except Exception as error:
                # Preflight did not submit generation. Return the existing
                # terminal failure receipt so FF can deliver it before closing.
                # Cancellation is not an Exception and retains its own path.
                reason = exception_reason(error)
                text = f"The LLM request could not be prepared; generation was not submitted.\n\n{reason}"
                return _ok(advice="terminal_failure", text=self._store_text("reply", ctx.llm_round_index + 1, text))
            if ctx.budget_failure_feedback_text:
                if self.transient:
                    return _ok(advice="needs_compaction", target_input_budget=0, reserved_output_tokens=0)
                text = ctx.budget_failure_feedback_text
                ctx.budget_failure_feedback_text = ""
                return _ok(advice="terminal_failure", text=self._store_text("reply", ctx.llm_round_index + 1, text))
            if advice.payload.status == LLMPreflightStatus.COMPACT_REQUIRED:
                return _ok(advice="needs_compaction", target_input_budget=advice.payload.target_input_budget,
                           reserved_output_tokens=advice.payload.reserved_output_tokens)
            return _ok(advice="prepared")
        if operation == "interject":
            return await self._interject(active, *fields)
        if operation == "generate":
            return await self._generate(active, fields[0])
        if operation == "compact":
            return await self._compact(active, *fields)
        if operation == "accept":
            return await self._accept(active, *fields)
        if operation == "invoke":
            if self._native_position:
                if len(fields) != 6:
                    return _fault("schema", "not_applied", "invalid native invocation position")
                number, reference, index, count, sequence, call_id = fields
                try:
                    position = NativeToolPosition(index, count, sequence)
                except ValueError as error:
                    return _fault("schema", "not_applied", str(error))
                return await self._invoke(active, number, reference, call_id, position=position)
            return await self._invoke(active, *fields)
        if operation == "seal_round":
            if self._native_position:
                if len(fields) != 2 or (fields[1] is not None and type(fields[1]) is not str):
                    return _fault("schema", "not_applied", "invalid native round seal")
                number, batch = fields
                tool_batch = batch is not None
                if self._batch != batch or ctx.accepted_tool_batch_open != tool_batch:
                    return _fault("stale", "not_applied", "round seal does not match outstanding publication")
            else:
                number, = fields
                tool_batch = ctx.accepted_tool_batch_open
            if self._native_position:
                ctx.llm_round_index = number
            elif ctx.llm_round_index != number:
                return _fault("stale", "not_applied", "round seal belongs to another native round")
            saved = (await self.executor.seal_completed_tool_batch(ctx) if tool_batch
                     else await self.executor._checkpoint_resident_async(turn, "round", ctx))
            if active.accepted_output == ("present_update", number, self._batch):
                active.accepted_output = None
            self._batch = None
            return _ok(point="not_required" if self.transient else _point(saved))
        if operation in {"reply", "present_update"}:
            number, reference, *_ = fields
            if active.accepted_output == (operation, number, reference):
                output_index = 3 if operation == "reply" else 2
                if len(fields) != output_index + 1:
                    return _fault("schema", "not_applied", "missing accepted output")
                try:
                    text, finish_reason = read_accepted_output(fields[output_index], terminal=operation == "reply")
                except MemoryError as error:
                    return _fault("unavailable", "not_applied", str(error) or "accepted output allocation failed")
                except (ValueError, OverflowError) as error:
                    return _fault("schema", "not_applied", str(error))
            else:
                authored = self._texts.get(reference)
                if authored is None or authored[:2] != (operation, number):
                    return _fault("stale", "not_applied", "text belongs to a different effect")
                source, finish_reason = authored[2:]
                text = source if isinstance(source, str) else source.text
            if operation == "reply":
                stream_update_id = None
                if ctx.channel_stream_active:
                    # Only the native terminal Reply may publish the accepted
                    # final text. Its local stream receipt is not a reply ID.
                    stream_update_id = await self._publish_accepted_stream(ctx, text, finish_reason)
                    if not stream_update_id:
                        return _fault("outbox_rejected", "not_applied", "terminal stream update was not accepted")
                try:
                    result = await self.executor.execute_turn_effect_async(ctx, MailboxReplyEffect(text=text))
                except Exception as error:
                    if stream_update_id is None:
                        raise
                    # The channel already accepted the canonical terminal.
                    # A bookkeeping failure cannot revoke that receipt or
                    # authorize publishing the same answer a second time.
                    self.agent.state.diagnostics.append({"kind": "native.reply.after_commit", "error": exception_report(error)})
                    self._consume_output(active, reference)
                    return _ok(stream_update_id=stream_update_id)
                reply_id = (result.payload or {}).get("reply_id")
                if result.status != RuntimeStatus.QUEUED and not reply_id and not stream_update_id:
                    self._consume_output(active, reference)
                    return _ok(delivery_rejected="output did not accept the reply")
                if result.status != RuntimeStatus.QUEUED or (not reply_id and not stream_update_id):
                    return _fault("transport", "uncertain", "output acceptance receipt is inconsistent")
                self._consume_output(active, reference)
                return _ok(stream_update_id=stream_update_id) if stream_update_id else _ok(reply_id=reply_id)
            if ctx.channel_stream_active:
                for call in ctx.pending_tool_call_batch:
                    result = await self.executor.execute_turn_effect_async(ctx, MailboxReplyStreamUpdateEffect(
                        update=ChannelStreamUpdate(kind=ChannelStreamUpdateKind.TOOL_CALL, tool_call=call)))
                    if result.status != RuntimeStatus.QUEUED:
                        return _fault("unavailable", "not_applied", "output did not accept tool presentation")
                if not await self._publish_accepted_stream(ctx, text, finish_reason):
                    return _fault("unavailable", "not_applied", "output did not accept presentation")
            else:
                result = await self.executor.execute_turn_effect_async(ctx, MailboxReplyStreamUpdateEffect(
                    update=ChannelStreamUpdate(kind=ChannelStreamUpdateKind.TEXT_DELTA, text=text)))
                if result.status != RuntimeStatus.QUEUED:
                    return _fault("unavailable", "not_applied", "output did not accept presentation")
            self._consume_output(active, reference)
            return _ok(presented=True)
        return _fault("unsupported", "not_applied", f"unsupported native business effect {operation}")

    async def _open(self, lease: NativeLease, event: EventEnvelope, binding: TurnDeliveryBinding,
                    correlation_id: str, consume: Callable[[], object], registered_body: RegisteredOpeningBody | None = None) -> Mapping[str, Any]:
        if self._active is not None:
            return _fault("stale", "not_applied", "a resident effect context is still open")
        mode, prompt_log = self.settings() if self.settings is not None else (self.core_mode, self.prompt_log_enabled)
        if self.context_factory is not None:
            ctx = self.context_factory(lease, event, binding, correlation_id)
        else:
            settings = self.executor.llm.current.snapshot_turn_settings().to_payload()
            ctx = ExternalTurnContext(turn_id=lease.turn, correlation_id=correlation_id, opening_event=event,
                delivery_binding=binding, control_scope_key=binding.control_scope_key,
                turn_settings_snapshot={**settings, "prompt_log_enabled": prompt_log})
        if self._preview_factory is not None:
            prefix = self._preview_factory(sys.maxsize)
            if ctx.channel_preview.has_text():
                seed = ctx.channel_preview.text()
                prefix.reserve(seed)
                prefix.append_reserved(seed)
            ctx.channel_preview = prefix
        assembly = PromptAssemblyContext(event=event, core_mode=mode)
        self._active = _Active(lease, ctx, assembly)
        # The native Open request has consumed this ingress. The context keeps
        # the original event even if its L1 opening subsequently fails.
        consume()
        self.executor._begin_l1_turn(ctx, assembly, registered_body=registered_body)
        execution = self.agent.context.execution_runtime
        execution.begin_tool_result_turn(turn_id=lease.turn,
            scope_key=self.agent.state.resident_execution_lifetime_id, input_id=lease.turn)
        self.agent.context.core_event_bus.emit(TURN_START, self._event_fields(ctx))
        self._active.started = True
        if self.transient:
            return _ok(point="not_required")
        history = self.agent.context.require_port(RESIDENT_HISTORY)
        return _ok(point=_point(await history.checkpoint_async("admission")))

    def _event_fields(self, ctx: ExternalTurnContext) -> dict[str, Any]:
        binding = ctx.delivery_binding
        assert binding is not None
        return {"turn_id": ctx.turn_id, "scope_key": binding.control_scope_key, "endpoint_id": binding.endpoint.endpoint_id,
            "channel_kind": binding.endpoint.channel_kind, "reply_target": dict(binding.response_handle.reply_target)}

    async def _generate(self, active: _Active, number: int) -> Mapping[str, Any]:
        ctx = active.context
        if (self._draft is not None or ctx.accepted_tool_batch_open
                or (not self._native_position and ctx.llm_round_index + 1 != number)):
            return _fault("stale", "not_applied", "generation does not own the next unsealed round")
        effect = LLMRequestEffect(assembly_context=active.assembly,
            max_output_tokens=self.executor.llm.current.resolve_output_budget(preferred_endpoint_id=ctx.preferred_llm_endpoint_id))
        prepared = self.executor.prepare_llm_round(effect, ctx, deferred=True, preview_stream=True,
                                                   native_round=number if self._native_position else None,
                                                   lifecycle=self._round_resource_factory() if self._round_resource_factory is not None else None)
        try:
            try:
                outcome = await self.executor.generate_prepared_llm_round(prepared)
            except asyncio.CancelledError:
                # Generate was submitted, its private draft was never published.
                # No admission receipt leaves the generic uncertain terminal intact.
                if prepared.lifecycle.applied_cancel():
                    return _fault("cancelled", "applied", "submitted model generation cancelled before draft publication")
                raise
            if outcome.finish_reason == LLMFinishReason.COMPACT_REQUIRED:
                # Production budget advice precedes provider invocation. An
                # empty preview needs no terminal channel event (which older
                # socket clients would mistake for the end of the turn).
                if ctx.channel_preview.has_text():
                    await self._finish_preview(ctx, str(LLMFinishReason.COMPACT_REQUIRED))
                return _ok(advice="needs_compaction", target_input_budget=outcome.target_input_budget,
                           reserved_output_tokens=outcome.reserved_output_tokens)
            if outcome.finish_reason == LLMFinishReason.ERROR:
                if self.executor._handle_llm_provider_errors:
                    outcome = await self.executor._recover_llm_provider_failure(ctx, outcome)
                text = outcome.text or "The LLM request failed."
                return _ok(failure_text=self._store_text("reply", number, text))
            handle = self._next()
            self._draft = (handle, prepared)
            return _ok(draft=handle)
        finally:
            if self._draft is None:
                self.executor.abandon_prepared_llm_round(prepared)

    async def _compact(self, active: _Active, number: int, target_input_budget: int,
                       reserved_output_tokens: int, limit_reached: bool) -> Mapping[str, Any]:
        ctx = active.context
        if (self._draft is not None or ctx.accepted_tool_batch_open or self._batch is not None
                or (not self._native_position and ctx.llm_round_index + 1 != number)):
            return _fault("stale", "not_applied", "compaction requires the next unpublished round")
        if self._native_position:
            ctx.llm_round_index = number - 1
        if self.transient:
            detail = (ctx.budget_failure_feedback_text or "The side question exceeds the available context budget; "
                      "the main conversation was not compacted. Please shorten the question.")
            return _ok(kind="refused", text=self._store_text("reply", number, detail))
        if limit_reached:
            detail = ("Context remains over budget after three atomic L1 compactions; "
                      "stopping instead of compacting the same logical turn again.")
        else:
            result = await self.executor.execute_turn_effect_async(ctx, MemoryCompactEffect(
                assembly_context=active.assembly, target_input_budget=target_input_budget,
                reserved_output_tokens=reserved_output_tokens))
            if result.status == RuntimeStatus.OK:
                return _ok(kind="installed")
            detail = str(result.text or "Memory compaction failed; the current turn cannot safely continue.").strip()
        recovery = "Please run `/compact` manually, then resend your request."
        if recovery not in detail:
            detail = f"{detail}\n\n{recovery}"
        return _ok(kind="refused", text=self._store_text("reply", number, detail))

    def _consume_output(self, active: _Active, reference: str) -> None:
        if active.accepted_output is not None and active.accepted_output[2] == reference:
            active.accepted_output = None
        else:
            del self._texts[reference]

    def _store_text(self, operation: str, number: int, text: str | NativeIndexedTerminalReceipt,
                    finish_reason: str = LLMFinishReason.FALLBACK.value) -> str:
        handle = self._next()
        self._texts[handle] = operation, number, text, finish_reason
        return handle

    async def _finish_preview(self, ctx: ExternalTurnContext, reason: str) -> None:
        if not ctx.channel_stream_active or ctx.channel_stream_terminal_finish_reason:
            return
        output = self.executor._agent_output_port()
        if output is not None and ctx.delivery_binding is not None:
            await self.executor._call_output_port_async(output.queue_stream_update, ctx.delivery_binding,
                ChannelStreamUpdate(kind=ChannelStreamUpdateKind.DONE, finish_reason=reason))
        ctx.channel_stream_terminal_finish_reason = reason
        ctx.channel_preview.clear()

    async def _publish_accepted_stream(self, ctx: ExternalTurnContext, text: str, finish_reason: str) -> str | None:
        # Some providers return only a state frame. Others preview every byte.
        # Fill an unshown accepted suffix before its canonical terminal, but
        # do not repeat a preview that already equals the accepted text.
        missing = text[ctx.channel_preview.matched(text):]
        if missing:
            delta = await self.executor.execute_turn_effect_async(ctx, MailboxReplyStreamUpdateEffect(
                update=ChannelStreamUpdate(kind=ChannelStreamUpdateKind.TEXT_DELTA, text=missing)))
            if delta.status != RuntimeStatus.QUEUED:
                return None
        terminal = await self.executor.execute_turn_effect_async(ctx, MailboxReplyStreamUpdateEffect(
            update=ChannelStreamUpdate(kind=ChannelStreamUpdateKind.DONE, text=text, finish_reason=finish_reason)))
        update_id = (terminal.payload or {}).get("update_id")
        if terminal.status != RuntimeStatus.QUEUED or not update_id:
            return None
        ctx.channel_stream_terminal_text = text.strip()
        ctx.channel_stream_terminal_finish_reason = finish_reason
        ctx.channel_preview.clear()
        return str(update_id)

    async def _accept(self, active: _Active, number: int, reference: str) -> Mapping[str, Any]:
        if self._draft is None or self._draft[0] != reference or self._draft[1].index != number:
            return _fault("stale", "not_applied", "draft is not the staged contribution")
        _, prepared = self._draft
        self._draft = None
        if self._native_position:
            active.context.llm_round_index = number
        try:
            outcome = await self.executor.accept_prepared_llm_round(prepared)
            message = outcome.response.message
        finally:
            self.executor.abandon_prepared_llm_round(prepared)
        if (self._native_output and type(message.parts) is NativeTerminalParts
                and type(message.parts.receipt) is NativeIndexedTerminalReceipt and message.native_response_pin is not None):
            receipt = message.parts.receipt
            if receipt.pin is not message.native_response_pin:
                return _fault("schema", "applied", "accepted terminal parts pin changed")
            if active.context.accepted_tool_batch_open:
                self._batch = reference
            operation = "present_update" if active.context.accepted_tool_batch_open else "reply"
            active.accepted_output = (operation, number, reference)
            return _ok(kind="native_accepted", reference=reference, response_pin=receipt.pin,
                       stream_active=active.context.channel_stream_active)
        text = message.answer_source
        if message.has_tool_calls:
            self._batch = self._next()
            mid_text = (self._store_text("present_update", number, text, str(LLMFinishReason.TOOL_CALLS))
                        if text or active.context.channel_stream_active else None)
            if self._native_batch_pins and type(message.parts) is NativeTerminalParts and message.native_response_pin is not None:
                pin = message.native_response_pin
                if message.parts.receipt.pin is not pin:
                    return _fault("schema", "applied", "accepted terminal parts pin changed")
                return _ok(kind="native_batch", batch=self._batch, response_pin=pin, mid_text=mid_text)
            return _ok(kind="batch", batch=self._batch, calls=list(message.tool_call_ids), mid_text=mid_text)
        return _ok(kind="answer", text=self._store_text("reply", number,
            text or "The LLM completed this turn without producing a final answer.",
            str(outcome.finish_reason) if text else str(LLMFinishReason.FALLBACK)))

    async def _invoke(self, active: _Active, number: int, reference: str, call_id: str,
                      *, position: NativeToolPosition | None = None) -> Mapping[str, Any]:
        ctx = active.context
        index = len(ctx.pending_tool_results) if position is None else position.index
        if position is not None and (len(ctx.pending_tool_results) != index or len(ctx.pending_tool_call_batch) != position.count):
            return _fault("stale", "not_applied", "native invocation position does not match local publication resources")
        if (self._batch != reference or (position is None and ctx.llm_round_index != number)
                or not ctx.accepted_tool_batch_open or index >= len(ctx.pending_tool_call_batch)):
            return _fault("stale", "not_applied", "call is not the next accepted batch member")
        batch = ctx.pending_tool_call_batch
        if type(batch) is NativeToolCallSequence and batch.call_id_at(index) != call_id:
            return _fault("stale", "not_applied", "call is not the next accepted batch member")
        call = batch[index]
        if call.call_id != call_id:
            return _fault("stale", "not_applied", "call is not the next accepted batch member")
        if position is not None:
            ctx.llm_round_index = number
        # A withdrawn/unknown tool is a domain rejection, not an effect
        # transport failure. Execution resolves its captured generation and
        # appends the paired rejection exactly as on the Python resident.
        if self._native_finalization:
            result = await self.executor.invoke_tool_effect(ToolCallEffect(tool_call=call), ctx,
                                                            deferred_seal=True, native_finalization=True,
                                                            native_position=position)
            return _ok(call_id=call_id, tool_ok=bool(result.payload.ok), stop_after_batch=bool(ctx.stop_after_tool_batch),
                       finalization_required=result.finalization_required)
        result = await self.executor.invoke_tool_effect(ToolCallEffect(tool_call=call), ctx, deferred_seal=True)
        return _ok(call_id=call_id, tool_ok=bool(result.payload.ok), stop_after_batch=bool(ctx.stop_after_tool_batch))

    async def _interject(self, active: _Active, prefix: list[dict[str, Any]] | tuple[tuple[str, str, bool], ...],
                         snapshot: object | None = None) -> Mapping[str, Any]:
        if active.lease.kind != "chat":
            return _fault("schema", "not_applied", "background turn cannot consume user input")
        memory = self.executor.memory.current
        publisher = memory if snapshot is not None and isinstance(memory, RegisteredInterjectionPublisher) else None
        batch = []
        members = []
        bindings = []
        routes = (((item["message_id"], item["binding"], False) for item in prefix)
                  if isinstance(prefix, list) else iter(prefix))
        for message_id, binding, registered in routes:
            envelope = self._users.get(binding)
            if envelope is None:
                break
            event_id = envelope.event_id if isinstance(envelope, _RegisteredUserRoute) else envelope.event.event_id
            if event_id != message_id:
                break
            if not registered or publisher is None:
                if isinstance(envelope, _RegisteredUserRoute):
                    envelope = envelope.restore(self._read_registered_body)
                message = interjection_input(envelope)
                if message is None:
                    break
                members.append((message, envelope.event.created_at))
            batch.append(envelope)
            bindings.append(binding)
        if not batch:
            return _ok(acknowledged_prefix=0)
        ctx = active.context
        tracking = self.agent.context.port_registry.get(RESIDENT_HISTORY.name) is not None
        # Keep publication and prefix acknowledgement together across caller cancellation.
        async def commit() -> None:
            try:
                if publisher is not None and snapshot is not None:
                    prefix_receipt = RegisteredInterjectionPrefix(snapshot, len(batch))
                    published = publisher.publish_registered_interjection(ctx.turn_id, prefix_receipt, tuple(members), track_sources=tracking)
                else:
                    published = memory.publish_native_interjection(ctx.turn_id, tuple(members), track_sources=tracking)
            except InterjectionPublishedError as error:
                self.agent.state.diagnostics.append({"kind": "native.interjection.after_commit", "error": exception_report(error)})
                published = True
            if not published:
                portable = tuple(item.restore(self._read_registered_body) if isinstance(item, _RegisteredUserRoute) else item for item in batch)
                _, merged = prepare_interjection_batch(self.agent.context, portable)
                if merged is None:
                    raise RuntimeError("accepted interjection prefix became empty")
                existed = memory.contains_l1_message(ctx.turn_id, merged.message_id)
                try:
                    if not memory.publish_native_l1_user(ctx.turn_id, merged):
                        await memory.append_interjection(ctx.turn_id, merged)
                except Exception as error:
                    self.agent.state.diagnostics.append({"kind": "native.interjection.compatibility", "error": exception_report(error)})
                    if existed or not memory.contains_l1_message(ctx.turn_id, merged.message_id):
                        raise
            for reference, envelope in zip(bindings, batch, strict=True):
                self._users.pop(reference)
                source = envelope.opening_delivery_binding
                binding = ctx.delivery_binding
                if source is not None and binding is not None:
                    try:
                        self.agent.context.core_event_bus.emit(TURN_INPUT_ADMITTED, {"turn_id": ctx.turn_id,
                            "endpoint_id": source.endpoint.endpoint_id, "request_id": source.response_handle.reply_target.get("request_id", ""),
                            "reply_endpoint_id": binding.endpoint.endpoint_id,
                            "reply_request_id": binding.response_handle.reply_target.get("request_id", ""), "scope_key": binding.control_scope_key})
                    except (Exception, asyncio.CancelledError) as error:
                        self.agent.state.diagnostics.append({"kind": "native.interjection.notification_failed", "error": exception_report(error)})
            for envelope in batch:
                try:
                    delivery_error = await _acknowledge_cross_scope_interjection_async(context=self.agent.context, envelope=envelope, continuation=ctx)
                except asyncio.CancelledError as cancelled:
                    delivery_error = cancelled
                if delivery_error is not None:
                    self.agent.state.diagnostics.append({"kind": "native.interjection.delivery_failed", "error": exception_report(delivery_error)})

        task = asyncio.create_task(commit())
        try:
            while not task.done():
                try:
                    await asyncio.shield(task)
                except asyncio.CancelledError:
                    continue
            task.result()
        except InterjectionRejectedError as error:
            return _fault(error.kind, "not_applied", exception_report(error))
        return _ok(acknowledged_prefix=len(batch))

    async def _close(self, turn: str, active: _Active | None, exit_kind: str, reason: str) -> Mapping[str, Any]:
        memory = self.executor.memory.current
        if active is None:
            if memory.has_active_l1_turn(turn):
                return {"status": "close", "memory": "unconfirmed", "checkpoint": "not_attempted",
                        "diagnostic": {"kind": "stale", "diagnostic": "close has no matching business context"}}
            return {"status": "close", "memory": "closed", "checkpoint": "not_attempted", "diagnostic": None}
        ctx = active.context
        self._abandon_draft()
        if exit_kind != "completed":
            try:
                await self._finish_preview(ctx, "interrupted" if exit_kind == "interrupted" else str(LLMFinishReason.ERROR))
            except Exception as error:
                self.agent.state.diagnostics.append({"kind": "native.preview.close_failed", "error": exception_report(error)})
        try:
            if memory.has_active_l1_turn(turn):
                if exit_kind == "completed":
                    if not memory.publish_native_l1_close(turn, L1CloseKind.SETTLE):
                        memory.settle_l1_turn(turn)
                else:
                    kind = L1CloseKind.ABORT if exit_kind == "aborted" else L1CloseKind.INTERRUPT
                    if not memory.publish_native_l1_close(turn, kind, reason=reason,
                            context_messages=completed_tool_context_candidates(ctx), filter_committed=True):
                        portable = memory.active_l1_turn(turn)
                        if portable is None:
                            raise RuntimeError("active turn disappeared before portable closure")
                        contexts = completed_tool_contexts(ctx, portable)
                        if kind is L1CloseKind.ABORT:
                            memory.abort_l1_turn(turn, reason=reason, context_messages=contexts)
                        else:
                            memory.interrupt_l1_turn(turn, reason=reason, context_messages=contexts)
        except Exception as error:
            if memory.has_active_l1_turn(turn):
                return {"status": "close", "memory": "pending", "checkpoint": "not_attempted",
                        "diagnostic": {"kind": "closure_pending", "diagnostic": exception_report(error)}}
            self.agent.state.diagnostics.append({"kind": "native.close.after_commit", "error": exception_report(error)})
        diagnostic = None
        point = "not_attempted"
        try:
            self.executor.llm.current.end_prompt_cache_turn(turn)
        except Exception as error:
            self.agent.state.diagnostics.append({"kind": "native.llm.close_failed", "error": exception_report(error)})
        if exit_kind == "completed" and not self.transient:
            try:
                self.executor._reap_expired_artifacts()
                if self.on_settled is not None:
                    await self.on_settled(ctx)
            except Exception as error:
                self.agent.state.diagnostics.append({"kind": "native.turn.settled_effect_failed", "error": exception_report(error)})
        try:
            if not self.transient:
                history = self.agent.context.require_port(RESIDENT_HISTORY)
                history.finish_partial_stream(turn)
                point = _point(await history.checkpoint_async("close_turn", rebase=True))
        except Exception as error:
            point = "unconfirmed"
            diagnostic = {"kind": "transport", "diagnostic": exception_report(error)}
        finally:
            # The digest window is independent of snapshot/visibility
            # cleanup. Its ownership ends even if those effects refuse.
            try:
                self.agent.guard_host.guard.clear(turn)
            except Exception as error:
                self.agent.state.diagnostics.append({"kind": "native.turn.guard_cleanup_failed", "error": exception_report(error)})
                if diagnostic is None:
                    diagnostic = {"kind": "transport", "diagnostic": exception_report(error)}
            try:
                execution = self.agent.context.execution_runtime
                if execution.result_snapshots is not None:
                    execution.result_snapshots.finish_turn(turn)
                execution.execution_sessions.clear_visible_results(turn)
            except Exception as error:
                self.agent.state.diagnostics.append({"kind": "native.turn.cleanup_failed", "error": exception_report(error)})
                if diagnostic is None:
                    diagnostic = {"kind": "transport", "diagnostic": exception_report(error)}
            finally:
                if active.started:
                    self.agent.context.core_event_bus.emit(TURN_END, {**self._event_fields(ctx),
                        "status": "success" if exit_kind == "completed" else "interrupted" if exit_kind == "interrupted" else "failed"})
                if active.lease.kind == "chat" and ctx.delivery_binding is not None:
                    output = self.executor._agent_output_port()
                    if output is not None:
                        try:
                            await self.executor._call_output_port_async(output.queue_status, ctx.delivery_binding,
                                "working_stop", payload={"typing_owner": f"turn:{turn}"})
                        except Exception as error:
                            self.agent.state.diagnostics.append({"kind": "native.typing.close_failed", "error": exception_report(error)})
                self._active = None
                self._batch = None
                self._texts.clear()
        return {"status": "close", "memory": "closed", "checkpoint": point, "diagnostic": diagnostic}
