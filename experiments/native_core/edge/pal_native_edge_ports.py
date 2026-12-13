"""Narrow production composition for the native edge session (pal_native_edge.py).

MemoryService owns RAM L1, NativeRoundHost composes the production prompt,
LLM, Execution and history effects, and ChannelRuntime owns the local outbox.
Fixture bodies replace external model frames, tool responses and remote
transport; C++ still owns the round and turn scheduling decisions.
"""

from __future__ import annotations

import hashlib
from typing import Any

from pal.channel.runtime import ChannelRuntime
from pal.control.routing import derive_control_scope_key
from pal.control.runtime_contracts import BackgroundObservation
from pal.core.runtime_state import interrupt_active_resident_turns
from pal.llm.ir import LLMMessageIR
from pal.shared import EventKind, TurnDeliveryBinding
from pal.memory.persistence.journal import ResidentJournalStore
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import MemoryService

from pal_native_round_host import NativeRoundHost


class PortUnavailable(RuntimeError):
    """A production surface needs the resolved host and cannot be synthesized."""

    # Lets the session report this as an unsupported surface, not a handler fault.
    port_unavailable = True


def _message_text(message: Any) -> str:
    """Assistant text content of one canonical production message."""
    parts = []
    for part in getattr(message, "parts", ()):
        text = getattr(part, "text", None)
        if isinstance(text, str):
            parts.append(text)
    return "".join(parts)


def _user_message(message_id: str, text: str) -> Any:
    """Canonical interjection in the production Prompt IR shape."""
    from pal.llm.ir import LLMMessageIR, TextPartIR

    return LLMMessageIR(
        role="user", parts=(TextPartIR(text=text),), message_id=message_id,
        semantic_kind="user_interjection",
    )


class ProductionPorts:
    """One session's production owners; exactly one writer for this private root."""

    def __init__(self, config: Any) -> None:
        self.config = config
        self.memory = MemoryService()
        self.state = MemoryRuntimeStatePort(service=self.memory)
        self.journal = ResidentJournalStore(config.recovery_root)
        self.outbox = ChannelRuntime()
        self.diagnostics: list[dict[str, Any]] = []
        # Settled remote outcomes, kept apart from local outbox acceptance.
        self.deliveries: list[tuple[str, dict[str, Any]]] = []
        # Stable identity of this isolated run's runtime spec, never a live host spec.
        self._spec_hash = hashlib.sha256(
            f"{config.script}:{config.wire}:{config.corpus_sha256}".encode()
        ).hexdigest()
        self._bindings: dict[str, TurnDeliveryBinding] = {}
        self._background_inputs: dict[int, BackgroundObservation] = {}
        self._draft: dict[str, Any] | None = None
        self._active_turn: str | None = None
        self._tool_rows: tuple[Any, ...] = ()
        self._host: NativeRoundHost | None = None
        self._texts: dict[str, str] = {}
        # One id space for every session-scoped reference (draft, batch, text), so a
        # handle can never alias another kind, or one generation alias another.
        self._handle_seq = 0

    def configure_tools(self, rows: Any) -> None:
        if self._host is not None:
            raise PortUnavailable("fixture schemas are already bound")
        self._tool_rows = tuple(rows)
        self._round_host()

    def _round_host(self) -> NativeRoundHost:
        if self._host is None:
            self._host = NativeRoundHost(self.config, self.memory, self.journal,
                self._spec_hash, self.diagnostics, self._tool_rows)
        return self._host

    def shutdown(self) -> None:
        self._background_inputs.clear()
        if self._host is not None:
            try:
                self._abandon_draft()
            finally:
                self._host.shutdown()

    # --------------------------------------------------------------- lifecycle

    def restore(self) -> bool:
        """Restore encrypted state before admitting work; report an actual restore."""
        # The checkpoint is the journal's base, not an alternative to its tail.
        # Reading it directly would lose every accepted round saved as a delta.
        snapshot = self.journal.read()
        if snapshot is None:
            if self.config.resume:
                raise PortUnavailable("restart cut has no recoverable resident snapshot")
            return False
        if self.config.resume:
            if snapshot.get("runtime_spec_hash") != self._spec_hash:
                raise PortUnavailable("restart snapshot does not belong to this fixture")
            snapshot = interrupt_active_resident_turns(snapshot)
        host = self._round_host()
        host.restore(snapshot)
        if self.config.resume and host.checkpoint("restore") != "saved":
            raise RuntimeError("restored resident point could not be saved")
        return True

    def checkpoint(self, reason: str) -> str:
        """Use the production resident history writer; no second snapshot owner."""
        return self._round_host().checkpoint(reason)

    def history_snapshot(self) -> Any:
        """Canonical accepted production L1 turns, in order."""
        return list(self.state.snapshot_state().get("l1_turns", ()))

    # ------------------------------------------------------------------ memory

    def begin_turn(self, turn: str, message_id: str, text: str, binding: str) -> None:
        opening = self._envelope(message_id, binding)
        self._round_host().open(turn, message_id, text, opening)
        self._bindings[turn] = opening
        self._active_turn = turn

    def register_background(self, observation: BackgroundObservation) -> int:
        """Prepare a local business observation without opening L1 or reserving a turn."""
        event = observation.event
        if (not event.event_id or event.event_kind == EventKind.USER_MESSAGE
                or not isinstance(event.payload, LLMMessageIR) or not observation.correlation_id
                or not isinstance(observation.delivery_binding, TurnDeliveryBinding)):
            raise ValueError("background input requires an internal typed observation and opening binding")
        if len(self._background_inputs) >= self.config.capacity:
            raise PortUnavailable("background input registry is full")
        reference = int(self._next_handle())
        if reference >= 1 << 64:
            raise PortUnavailable("background input reference exhausted")
        self._background_inputs[reference] = observation
        return reference

    def discard_background(self, reference: int) -> bool:
        """Release on refusal or terminal receipt; an opened reference is already consumed."""
        return self._background_inputs.pop(reference, None) is not None

    def begin_background_turn(self, turn: str, reference: int) -> bool:
        opening = self._background_inputs.get(reference)
        if opening is None or opening.event.event_id != turn:
            return False
        self._round_host().open_event(turn, opening.event, opening.delivery_binding, opening.correlation_id)
        del self._background_inputs[reference]
        self._bindings[turn] = opening.delivery_binding
        self._active_turn = turn
        return True

    def append_interjections(self, turn: str, prefix: Any) -> int:
        opening = self._bindings[turn]
        committed = 0
        for item in prefix:
            message = _user_message(item["message_id"], item["text"])
            binding = item.get("binding")
            source = self._envelope(message.message_id, binding) if binding else None
            self.memory.append_l1_user(turn, message)
            committed += 1
            if source is None or source.control_scope_key == opening.control_scope_key:
                continue
            # The secondary presentation is independent of the opening
            # reply and must never consume a fixture transport response.
            receipt = {"turn": turn, "interjection": message.message_id}
            try:
                reply_id = self.outbox.queue_reply(
                    source, "Message added to the active conversation. Its response will be delivered there."
                )
                if not reply_id:
                    raise PortUnavailable("missing interjection presentation receipt")
            except Exception as error:
                # A secondary failure cannot undo the committed L1 input.
                self.diagnostics.append({**receipt, "error": str(error)})
            else:
                self.diagnostics.append({**receipt, "presented": reply_id})
        return committed

    def close_turn(self, turn: str, exit_kind: str, reason: str) -> str:
        from pal.memory.turn_ir import L1TurnState

        self._abandon_draft()
        active = self.memory.active_l1_turn(turn)
        if active is None:
            return "closed"
        try:
            if exit_kind == "completed":
                self.memory.settle_l1_turn(turn)
            else:
                self.memory.interrupt_l1_turn(turn, reason=reason)
        except Exception as error:  # noqa: BLE001 - a known unclosed turn is pending
            self.diagnostics.append({"close": turn, "error": str(error)})
            return "pending"
        settled = self.memory.active_l1_turn(turn)
        if settled is not None and getattr(settled, "state", None) is L1TurnState.SETTLED:
            return "closed"
        return "closed" if settled is None else "pending"

    # ---------------------------------------------------------------- outbox

    def reply_payload(self, turn: str, text: str) -> tuple[str, str]:
        """Resolve the opening binding and terminal text, not the text handle."""
        body = self._texts.get(str(text))
        if body is None:
            raise PortUnavailable("reply text handle is not live")
        binding = self._bindings.get(turn)
        if not binding:
            raise PortUnavailable("turn has no opening delivery binding")
        return str(binding.endpoint.binding_key), body

    def queue_reply(self, turn: str, text: str, kind: str) -> str:
        """Local outbox acceptance only: this receipt is not remote delivery."""
        from pal.shared.agent_io import ChannelMessage

        _binding, body = self.reply_payload(turn, text)
        return self.outbox.queue_reply(self._bindings[turn], ChannelMessage(text=body))

    def _envelope(self, message_id: str, binding: str) -> Any:
        """Preserve the physical request ID without making it a control scope."""
        from pal.shared.agent_io import EndpointConfig, ResponseHandle, TurnDeliveryBinding

        endpoint_id = f"fixture:{binding}"
        target = {"message_id": message_id}
        return TurnDeliveryBinding(
            endpoint=EndpointConfig(
                endpoint_id=endpoint_id,
                channel_kind="fixture",
                binding_key=binding,
            ),
            response_handle=ResponseHandle(endpoint_id=endpoint_id, reply_target=target),
            control_scope_key=derive_control_scope_key(
                endpoint_id=endpoint_id, channel_kind="fixture", reply_target=target
            ),
        )

    def present_update(self, turn: str, text: str) -> None:
        """Continuing text accepted for local presentation, not an outbox reply."""
        from pal.shared.agent_io import ChannelStreamUpdate, ChannelStreamUpdateKind

        body = self._texts.get(str(text))
        if body is None:
            raise PortUnavailable("continuing text handle is not live")
        binding = self._bindings.get(turn)
        if not binding:
            raise PortUnavailable("turn has no opening delivery binding")
        update_id = self.outbox.queue_stream_update(
            binding,
            ChannelStreamUpdate(kind=ChannelStreamUpdateKind.TEXT_DELTA, text=body),
        )
        # A presentation update has no reply slot; only its local acceptance is kept.
        self.diagnostics.append({"turn": turn, "presented": str(update_id)})

    def dispatch_delivery(self, reply_id: str, response: Any) -> None:
        """Fixture transport outcome for one accepted reply; no local effect."""
        self.deliveries.append((reply_id, dict(response)))
        self.diagnostics.append({"reply_id": reply_id, "delivery": response})

    # ------------------------------------------------- prompt IR, codec, publish

    def preflight(self) -> str:
        """Production prompt compiler and endpoint preflight, without scheduling."""
        return self._round_host().preflight()

    def generate(self, turn: str, round_number: int, frames: Any) -> dict[str, Any]:
        """Stage a real production generation; only Accept grants L1 authority."""
        if self._draft is not None:
            raise PortUnavailable("a generation draft is already staged")
        frame_rows = tuple(frames or ())
        prepared, evidence = self._round_host().generate(turn, round_number, frame_rows)
        handle = self._next_handle()
        self._draft = {"handle": handle, "prepared": prepared, "turn": turn}
        return {"handle": handle, **evidence}

    def accept(self, draft: str, turn: str, round_number: int) -> dict[str, Any]:
        """Publish the canonical assistant contribution as one adopted draft."""
        staged = self._draft
        if staged is None or staged["handle"] != str(draft) or staged["turn"] != turn:
            raise PortUnavailable("no staged draft to publish")
        # The production owner closes the projection with the same canonical contribution.
        try:
            message = self._round_host().accept(staged["prepared"])
        finally:
            self._draft = None
        calls = [call.call_id for call in message.tool_calls]
        text = _message_text(message)
        if calls:
            handle = self._next_handle()
            return {
                "kind": "batch",
                "handle": handle,
                "calls": list(calls),
                "mid_text": self._store_text(text),
            }
        return {"kind": "answer", "text": self._store_text(text)}

    def _next_handle(self) -> str:
        self._handle_seq += 1
        return str(self._handle_seq)

    def _store_text(self, text: str) -> str:
        handle = self._next_handle()
        self._texts[handle] = text
        return handle

    def _abandon_draft(self) -> None:
        if self._draft is not None:
            self._round_host().abandon(self._draft["prepared"])
            self._draft = None

    def abandon(self, draft: str) -> None:
        if self._draft is not None and self._draft["handle"] == str(draft):
            self._abandon_draft()

    def capability(self, turn: str, call_id: str) -> str:
        """Current application capability at use; empty means not published."""
        call = self._round_host().next_tool_call(turn, call_id)
        return call.name if call is not None else ""

    def tool_arguments(self, turn: str, call_id: str) -> dict[str, Any]:
        call = self._round_host().next_tool_call(turn, call_id)
        if call is None:
            raise ValueError("tool call is no longer published")
        return dict(call.args)

    def record_result(self, turn: str, call_id: str, name: str, value: Any, ok: bool) -> None:
        response = {"outcome": "return", "value": value} if ok else value
        observed = self._round_host().invoke(turn, call_id, name, response)
        if observed != ok:
            raise RuntimeError("production Execution result disagreed with the bound fixture outcome")

    def seal_round(self, turn: str, round_number: int) -> dict[str, Any]:
        return {"point": self._round_host().seal_round(turn, round_number)}
