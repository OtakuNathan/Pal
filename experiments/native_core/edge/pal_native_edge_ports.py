"""Narrow production composition for the native edge session (pal_native_edge.py).

Only production owners are composed here: MemoryService owns RAM L1, the encrypted
ResidentJournalStore/ResidentCheckpointStore own persistence, MemoryRuntimeStatePort
owns the memory snapshot pair, and ChannelRuntime owns the local outbox. Fixture bodies
replace only external effects (model frames, tool bodies, remote transport).

Surfaces that need the resolved production host (prompt compilation with a resolved
endpoint binding, projection prepare/accept, wire codec dispatch) raise PortUnavailable
so the session reports one diagnosed fault instead of inventing a request. They are the
composition points listed in edge/README.md; nothing here fabricates an API.
"""

from __future__ import annotations

import hashlib
import json
from typing import Any

from pal.channel.runtime import ChannelRuntime
from pal.memory.persistence.checkpoint import ResidentCheckpointStore
from pal.memory.persistence.checkpoint import RESIDENT_LOGICAL_COROUTINE_ID
from pal.memory.persistence.contracts import RUNTIME_SNAPSHOT_SCHEMA_VERSION
from pal.memory.persistence.journal import ResidentJournalStore
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import MemoryService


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
    """Canonical user L1 message in the production Prompt IR shape."""
    from pal.llm.ir import LLMMessageIR, TextPartIR

    return LLMMessageIR(
        role="user", parts=(TextPartIR(text=text),), message_id=message_id
    )


class ProductionPorts:
    """One session's production owners; exactly one writer for this private root."""

    def __init__(self, config: Any) -> None:
        self.config = config
        self.memory = MemoryService()
        self.state = MemoryRuntimeStatePort(service=self.memory)
        self.journal = ResidentJournalStore(config.recovery_root)
        self.checkpoint_store = ResidentCheckpointStore(config.recovery_root)
        self.outbox = ChannelRuntime()
        self.diagnostics: list[dict[str, Any]] = []
        # Settled remote outcomes, kept apart from local outbox acceptance.
        self.deliveries: list[tuple[str, dict[str, Any]]] = []
        self._sequence = 0
        # Stable identity of this isolated run's runtime spec, never a live host spec.
        self._spec_hash = hashlib.sha256(
            f"{config.script}:{config.wire}:{config.corpus_sha256}".encode()
        ).hexdigest()
        # Published at Accept, checked at use; a registration is never authority.
        self._published: dict[str, str] = {}
        self._bindings: dict[str, str] = {}
        self._draft: dict[str, Any] | None = None
        self._active_turn: str | None = None
        self._tools: tuple[Any, ...] = ()
        self._texts: dict[str, str] = {}
        # One id space for every session-scoped reference (draft, batch, text), so a
        # handle can never alias another kind, or one generation alias another.
        self._handle_seq = 0
        # Offline endpoint identity: no live host endpoint is selected in a run.
        self._endpoint_id = "offline:fixture"
        self._model_id = "offline-model"

    # --------------------------------------------------------------- lifecycle

    def restore(self) -> None:
        """Restore encrypted state into memory before any work is accepted."""
        snapshot = self.checkpoint_store.read()
        from_checkpoint = snapshot is not None
        if snapshot is None:
            snapshot = self.journal.read()
        if snapshot is None:
            return
        modules = snapshot.get("modules")
        module = modules.get("memory") if isinstance(modules, dict) else None
        memory_state = module.get("payload") if isinstance(module, dict) else None
        if not isinstance(memory_state, dict):
            raise PortUnavailable("restored snapshot has no memory module payload")
        prepared = self.state.prepare_restore_state(memory_state)
        self.state.install_prepared_state(prepared)
        self._sequence = int(snapshot.get("sequence") or 0)
        if from_checkpoint:
            self.checkpoint_store.consume()

    def checkpoint(self, reason: str) -> str:
        """Observed save: a confirmed journal write, or a clean-shutdown point."""
        self._sequence += 1
        snapshot = {
            "schema_version": RUNTIME_SNAPSHOT_SCHEMA_VERSION,
            # The isolated session is the sole resident writer of this private root,
            # so it uses the production resident snapshot identity unchanged.
            "logical_coroutine_id": RESIDENT_LOGICAL_COROUTINE_ID,
            "workflow_id": RESIDENT_LOGICAL_COROUTINE_ID,
            "stage_key": f"resident_{reason}",
            "sequence": self._sequence,
            "producer_fencing_token": 1,
            "runtime_spec_hash": self._spec_hash,
            "modules": {
                "memory": {
                    "payload": dict(self.state.snapshot_state()),
                    "schema_version": self.state.schema_version,
                    "state_order": self.state.state_order,
                }
            },
        }
        saved = bool(self.journal.save(snapshot))
        if reason in ("close_turn", "clean_shutdown"):
            try:
                self.checkpoint_store.publish(snapshot)
            except Exception as error:  # noqa: BLE001 - degraded save is reported
                self.diagnostics.append({"reason": reason, "error": str(error)})
                return "saved" if saved else "degraded"
        return "saved" if saved else "degraded"

    def history_snapshot(self) -> Any:
        """Canonical accepted production L1 turns, in order."""
        return list(self.state.snapshot_state().get("l1_turns", ()))

    # ------------------------------------------------------------------ memory

    def begin_turn(self, turn: str, message_id: str, text: str, binding: str) -> None:
        self._memory_turn(turn, message_id, text)
        self._bindings[turn] = binding
        self._active_turn = turn

    def _memory_turn(self, turn: str, message_id: str, text: str) -> None:
        message = _user_message(message_id, text)
        self.memory.begin_l1_turn(turn, user_message=message)

    def append_interjections(self, turn: str, prefix: Any) -> int:
        committed = 0
        for item in prefix:
            message = _user_message(
                str(item.get("message_id", "")), str(item.get("text", ""))
            )
            # Committed to L1 before it is acknowledged to the resident.
            self.memory.append_l1_user(turn, message)
            committed += 1
        return committed

    def close_turn(self, turn: str, exit_kind: str, reason: str) -> str:
        from pal.memory.turn_ir import L1TurnState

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

    def queue_reply(self, turn: str, text: str, kind: str) -> str:
        """Local outbox acceptance only: this receipt is not remote delivery."""
        from pal.shared.agent_io import ChannelMessage

        body = self._texts.get(str(text))
        if body is None:
            raise PortUnavailable("reply text handle is not live")
        binding = self._bindings.get(turn)
        if not binding:
            raise PortUnavailable("turn has no opening delivery binding")
        return str(self.outbox.queue_reply(self._envelope(turn, binding), ChannelMessage(text=body)))

    def _envelope(self, turn: str, binding: str) -> Any:
        """The opening delivery binding of this turn, as the channel runtime expects it."""
        from pal.shared.agent_io import EndpointConfig, ResponseHandle, TurnDeliveryBinding

        endpoint_id = f"fixture:{binding}"
        return TurnDeliveryBinding(
            endpoint=EndpointConfig(
                endpoint_id=endpoint_id,
                channel_kind="fixture",
                binding_key=binding,
            ),
            response_handle=ResponseHandle(endpoint_id=endpoint_id),
            control_scope_key=f"fixture:{turn}",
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
            self._envelope(turn, binding),
            ChannelStreamUpdate(kind=ChannelStreamUpdateKind.TEXT_DELTA, text=body),
        )
        # A presentation update has no reply slot; only its local acceptance is kept.
        self.diagnostics.append({"turn": turn, "presented": str(update_id)})

    def dispatch_delivery(self, reply_id: str, response: Any) -> None:
        """Fixture transport outcome for one accepted reply; no local effect."""
        self.deliveries.append((reply_id, dict(response)))
        self.diagnostics.append({"reply_id": reply_id, "delivery": response})

    # ------------------------------------------------- prompt IR, codec, publish

    def _compile_round(self, turn: str, tools: Any, model_id: str | None = None):
        """Canonical request from the production L1 store and the production codec."""
        from pal.llm.ir import GenerationPolicyIR, LLMRequestIR, WireShape
        from pal.llm.shapes import codec_for_shape
        from pal.llm.shapes.base import ShapeContext

        wire = WireShape(self.config.wire)
        messages: list[Any] = []
        for l1_turn in self.memory.l1_store.turns.turns:
            messages.extend(l1_turn.messages)
        # Existing Prompt IR projection over the published immutable history.
        messages = list(self.memory.project_continuity(messages))
        request = LLMRequestIR(
            messages=tuple(messages),
            tools=tuple(tools),
            policy=GenerationPolicyIR(max_output_tokens=512),
        )
        context = ShapeContext(
            wire_shape=wire,
            endpoint_id=self._endpoint_id,
            model_id=model_id or self._model_id,
            provider_id="offline",
        )
        encoded = codec_for_shape(wire).encode(request, context)
        return request, encoded, context

    def preflight(self) -> str:
        """Production compile/preflight advice for the active round, no model request."""
        turn = self._active_turn
        if turn is None:
            raise PortUnavailable("no active turn to advise on")
        self._compile_round(turn, self._tools)
        # A live compaction run is the one case where this slice must compact first.
        active_run = getattr(self.memory.history_root, "active_run", None)
        return "needs_compaction" if active_run is not None else "prepared"

    def generate(self, turn: str, round_number: int, frames: Any) -> dict[str, Any]:
        """Encode the real request, then decode the offline model frames into a draft."""
        from pal.llm.shapes import codec_for_shape
        from pal.llm.serde import message_to_payload
        from pal.llm.shapes.base import _JSONFrame
        from pal.shared.tool_protocol import ToolDefinitionIR

        frame_rows = list(getattr(frames, "frames", frames) or ())
        tool_rows = list(getattr(frames, "tools", ()) or ())
        model_id = str(getattr(frames, "model_id", "") or "")
        tools = tuple(
            ToolDefinitionIR(
                name=str(row["name"]),
                description=str(row.get("description", "")),
                input_schema=dict(row.get("input_schema") or {}),
            )
            for row in tool_rows
        )
        self._tools = tools
        request, encoded, context = self._compile_round(turn, tools, model_id)
        # The edge is this run's offline transport: it feeds the codec the same
        # transport-to-codec frame type the HTTP/SDK transports produce.
        offline_frames = [
            _JSONFrame(int(row.get("frame", index)) if row.get("frame") is not None else index,
                       row.get("payload"))
            for index, row in enumerate(frame_rows, start=1)
        ]
        updates = list(codec_for_shape(context.wire_shape).decode(offline_frames, context))
        if not updates:
            raise PortUnavailable("the offline model stream produced no response")
        response = updates[-1].response
        handle = self._next_handle()
        self._draft = {"handle": handle, "message": response.message, "turn": turn}
        return {
            "handle": handle,
            "body": ["json", dict(encoded.payload)],
            "prefix": [
                {
                    "message_id": message.message_id,
                    "role": str(getattr(message.role, "value", message.role)),
                    "cache_breakpoint": message.message_id
                    in encoded.applied_cache_breakpoint_message_ids,
                }
                for message in request.messages
            ],
            "tools": [dict(row) for row in tool_rows],
            # Comparable JSON in production field order: the shared serializer owns the
            # replay envelope shape, so the writer never receives a live IR object.
            "replay": [
                message_to_payload(message)["replay"]
                for message in request.messages
                if message.replay is not None
            ],
            "route": {
                "wire": str(context.wire_shape),
                "endpoint": context.endpoint_id,
                "model": context.model_id,
                "cache_breakpoints": list(encoded.applied_cache_breakpoint_message_ids),
            },
        }

    def accept(self, draft: str, turn: str, round_number: int) -> dict[str, Any]:
        """Publish the canonical assistant contribution as one adopted draft."""
        staged = self._draft
        if staged is None or staged["handle"] != str(draft):
            raise PortUnavailable("no staged draft to publish")
        message = staged["message"]
        # Canonical L1 publication happens once; the draft is never re-adopted.
        self.memory.upsert_l1_assistant(turn, message)
        self._draft = None
        calls = [call.call_id for call in message.tool_calls]
        for call in message.tool_calls:
            # Publication is the only thing that grants execution authority.
            self._published[call.call_id] = call.name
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

    def abandon(self, draft: str) -> None:
        if self._draft is not None and self._draft["handle"] == str(draft):
            self._draft = None

    def capability(self, turn: str, call_id: str) -> str:
        """Current application capability at use; empty means not published."""
        return self._published.get(call_id, "")

    def record_result(self, turn: str, call_id: str, name: str, value: Any, ok: bool) -> None:
        from pal.shared.tool_protocol import ToolResultIR

        content = value if isinstance(value, str) else json.dumps(
            value, ensure_ascii=False, allow_nan=False, separators=(",", ":")
        )
        self.memory.append_l1_tool_result(
            turn, ToolResultIR(call_id=call_id, name=name, content=content, ok=ok)
        )

    def seal_round(self, turn: str, round_number: int) -> dict[str, Any]:
        return {"point": self.checkpoint("round")}

    def cancel_generation(self, generation: int) -> None:
        self._draft = None
