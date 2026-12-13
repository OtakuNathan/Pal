"""Fixed-schema Python owner for the native effect port (pal_native/python_edge.hpp).

This module is the Python side of python_boundary_edge's single in-process session.
The pinned Portal binding drives it through the entry points recorded in
``ENTRY_POINTS`` below; every effect is one coarse call, never a per-field crossing and
never a probed Python method. ``SCHEMA`` is pinned and validated once in ``open_session``
before any service, fixture cursor or evidence writer is attached.

Ownership: this object owns the run's fixture cursors, evidence writer, session-scoped
handles, settlement generations and scheduled fault arming. Composed production
components keep their authority: Memory owns L1, ResidentHistory owns persistence,
projection owns request/draft/cache state, execution policy owns permission and
ChannelRuntime owns the local outbox and delivery outcomes. Fixture bodies replace only
external effects (model frames, tool bodies, remote transport).
"""

from __future__ import annotations

import json
from collections.abc import Callable, Iterator, Mapping, Sequence
from dataclasses import dataclass, field
from pathlib import Path
from types import SimpleNamespace
from typing import Any, Protocol

SCRIPTS = (
    "ordinary",
    "priority_and_barriers",
    "stale_teardown",
    "stop_before_accept",
    "stop_after_accept",
    "restart",
    "revoked_tool",
    "outbox_rejection",
    "remote_failure",
    "transport_loss",
    "long_history",
)
WIRES = ("openai_completion", "anthropic_messages")
GATES = ("model_stream_open", "first_tool_in_flight", "accepted_round_saved", "delivery_pending")
FAULTS = (
    "schema",
    "stale",
    "unavailable",
    "revoked",
    "cancelled",
    "outbox_rejected",
    "closure_pending",
    "transport",
    "unsupported",
)
EXTENTS = ("not_applied", "applied", "uncertain")
SITES = (
    "authority_check",
    "tool_after_issue",
    "outbox_before_accept",
    "remote_delivery",
    "memory_close",
    "close_checkpoint",
    "close_receipt",
)

# Fixed operation schema: input keys that must be present, in the payload array order
# the native contract uses, and the terminal kind the operation returns.
SCHEMA: dict[str, tuple[tuple[str, ...], str]] = {
    "open": (("turn", "generation", "sequence", "message_id", "text", "binding"), "point"),
    "open_background": (("turn", "generation", "sequence", "reference"), "point"),
    "preflight": (("turn", "generation", "sequence"), "advice"),
    "interject": (("turn", "generation", "sequence", "prefix"), "merged"),
    "generate": (("turn", "generation", "sequence", "round"), "draft"),
    "accept": (("turn", "generation", "sequence", "round", "draft"), "batch_or_answer"),
    "invoke": (("turn", "generation", "sequence", "round", "batch", "call_id"), "recorded"),
    "seal_round": (("turn", "generation", "sequence", "round"), "point"),
    "present_update": (("turn", "generation", "sequence", "round", "text"), "presented"),
    "reply": (("turn", "generation", "sequence", "round", "text", "kind"), "outbox"),
    "close_turn": (("turn", "generation", "sequence", "exit_kind", "reason"), "close_receipt"),
}

ENTRY_POINTS = (
    "open_session(config_json, gates) -> Session",
    "Session.call_json(operation, payload_json) -> terminal_json",
    "Session.observe_resident(fields_json) -> None",
    "Session.checkpoint_json(reason) -> close_point_name",
    "Session.seal_restart_cut() -> None",
    "Session.finish() -> None",
    "Session.abort(diagnostic) -> None",
    "Session.shutdown() -> None",
)


class SessionFault(Exception):
    """One operation's fault in the shared vocabulary; never a fabricated result."""

    def __init__(self, kind: str, extent: str, diagnostic: str) -> None:
        if kind not in FAULTS:
            raise ValueError(f"unknown fault kind {kind!r}")
        if extent not in EXTENTS:
            raise ValueError(f"unknown fault extent {extent!r}")
        super().__init__(diagnostic)
        self.kind = kind
        self.extent = extent
        self.diagnostic = diagnostic


# effects.hpp: the CloseTurn extent is carried by the memory stage.
EXTENT_BY_MEMORY = {"closed": "applied", "pending": "not_applied", "unconfirmed": "uncertain"}

# Extent when an operation fails BEFORE its operation-specific boundary is confirmed
# (effects.hpp:57-63). Operations whose boundary may already have been crossed inside
# the failing call can never be reported as not_applied.
EXTENT_BEFORE_BOUNDARY = {
    "open": "not_applied",       # opening L1 turn not begun
    "open_background": "uncertain", # an internal observation may have opened L1
    "preflight": "not_applied",  # no advice computed
    "interject": "not_applied",  # nothing committed to L1 yet
    "generate": "uncertain",     # a provider request may have been submitted
    "accept": "uncertain",       # publication may have happened
    "invoke": "uncertain",       # a call body may have been issued
    "seal_round": "uncertain",   # memory may be sealed
    "reply": "not_applied",      # no outbox receipt
    "close_turn": "uncertain",
}


class SessionStop(Exception):
    """The session stopped before the reached fixture gate could be released."""


def _encode(value: Any) -> str:
    """Comparable JSON: production field order, no NaN, Unicode preserved."""
    return json.dumps(value, ensure_ascii=False, allow_nan=False, separators=(",", ":"))


def _fault_terminal(fault: SessionFault) -> dict[str, Any]:
    return {
        "status": "fault",
        "kind": fault.kind,
        "extent": fault.extent,
        "diagnostic": fault.diagnostic,
    }


class GatePort(Protocol):
    """Blocks the owner thread at one scheduled occurrence until the driver releases."""

    def arrive(self, gate: str) -> bool: ...


class Ports(Protocol):
    """Narrow production composition used by one session. All calls are synchronous.

    The binding runs these on the session's asyncio owner thread; no port probes a
    Python type, retries an alternate signature or opens a second writer.
    """

    def restore(self) -> bool: ...  # True only after installing a recovered point.
    def configure_tools(self, rows: Sequence[Mapping[str, Any]]) -> None: ...
    def shutdown(self) -> None: ...
    def checkpoint(self, reason: str) -> str: ...
    def history_snapshot(self) -> Any: ...
    def begin_turn(self, turn: str, message_id: str, text: str, binding: str) -> None: ...
    def begin_background_turn(self, turn: str, reference: int) -> bool: ...
    def append_interjections(self, turn: str, prefix: Sequence[Mapping[str, Any]]) -> int: ...
    def preflight(self) -> str: ...
    def generate(self, turn: str, round_number: int, frames: Sequence[Mapping[str, Any]]) -> dict[str, Any]: ...
    def accept(self, draft: str, turn: str, round_number: int) -> dict[str, Any]: ...
    def abandon(self, draft: str) -> None: ...
    def capability(self, turn: str, call_id: str) -> str: ...
    def tool_arguments(self, turn: str, call_id: str) -> dict[str, Any]: ...
    def record_result(self, turn: str, call_id: str, name: str, value: Any, ok: bool) -> None: ...
    def seal_round(self, turn: str, round_number: int) -> Dict[str, Any]: ...
    def reply_payload(self, turn: str, text: str) -> tuple[str, str]: ...
    def queue_reply(self, turn: str, text: str, kind: str) -> str: ...
    def dispatch_delivery(self, reply_id: str, response: Mapping[str, Any]) -> None: ...
    def close_turn(self, turn: str, exit_kind: str, reason: str) -> str: ...


@dataclass(frozen=True)
class SessionConfig:
    script: str
    wire: str
    corpus_file: Path
    corpus_sha256: str
    recovery_root: Path
    evidence_dir: Path
    capacity: int
    resume: bool


def parse_config(value: Mapping[str, Any]) -> SessionConfig:
    """Strictly validate the launch description before any service is attached."""
    required = (
        "script",
        "wire",
        "corpus_file",
        "corpus_sha256",
        "recovery_root",
        "evidence_dir",
        "capacity",
        "resume",
    )
    missing = [key for key in required if key not in value]
    if missing:
        raise SessionFault("schema", "not_applied", f"missing configuration fields: {missing}")
    script = str(value["script"])
    wire = str(value["wire"])
    if script not in SCRIPTS:
        raise SessionFault("schema", "not_applied", f"unknown replay script {script!r}")
    if wire not in WIRES:
        raise SessionFault("schema", "not_applied", f"unknown wire shape {wire!r}")
    digest = str(value["corpus_sha256"])
    if len(digest) != 64 or digest.lower() != digest or any(
        character not in "0123456789abcdef" for character in digest
    ):
        raise SessionFault("schema", "not_applied", "corpus digest is not lowercase SHA-256 hex")
    capacity = value["capacity"]
    if not isinstance(capacity, int) or isinstance(capacity, bool) or capacity <= 0:
        raise SessionFault("schema", "not_applied", "capacity must be a positive integer")
    return SessionConfig(
        script=script,
        wire=wire,
        corpus_file=Path(value["corpus_file"]),
        corpus_sha256=digest,
        recovery_root=Path(value["recovery_root"]),
        evidence_dir=Path(value["evidence_dir"]),
        capacity=capacity,
        resume=bool(value["resume"]),
    )


def _validate_schema() -> None:
    """Pin the operation schema once: exact names, ordered keys and terminal kinds."""
    for operation, (keys, kind) in SCHEMA.items():
        if not keys or len(set(keys)) != len(keys):
            raise SessionFault("schema", "not_applied", f"operation {operation!r} has no schema")
        if not kind:
            raise SessionFault("schema", "not_applied", f"operation {operation!r} has no terminal")


@dataclass
class _Handle:
    value: str
    generation: int
    kind: str = "other"  # draft | batch | mid_text | terminal


@dataclass
class _ArmedFault:
    site: str
    fault: str
    visit: int
    seen: int = 0


@dataclass
class Session:
    """One isolated native-origin session with its own cursors and evidence writer."""

    config: SessionConfig
    fixtures: Any
    writer: Any
    ports: Ports
    gates: GatePort
    incarnation: int = 1
    _handles: dict[str, _Handle] = field(default_factory=dict)
    _cancelled: set[int] = field(default_factory=set)
    _gate_seen: dict[str, int] = field(default_factory=dict)
    _armed: list[_ArmedFault] = field(default_factory=list)
    _tool_transport_lost: bool = False
    _causes: dict[str, tuple[str | None, int | None, Any]] = field(default_factory=dict)
    _evidence_ok: bool = True
    _evidence_error: str = ""
    _frame_cursor: Iterator[Mapping[str, Any]] | None = None
    _tool_cursor: Iterator[Mapping[str, Any]] | None = None
    _tool_index: dict[str, Mapping[str, Any]] | None = None
    _batches: dict[str, list[str]] = field(default_factory=dict)
    _transport_index: dict[str, Mapping[str, Any]] | None = None
    _reply_seq: int = 0
    _request_ordinal: int = 0
    _operation: str = ""
    _progress: str = ""
    _tool_schema_rows: tuple = ()
    _closed: bool = False

    # ------------------------------------------------------------------ evidence

    def _emit(self, lane: str, turn: str | None, generation: int | None, write) -> Any:
        """Write one observation; a writer error never changes an effect outcome."""
        if not self._evidence_ok:
            return None
        try:
            record = write()
        except Exception as error:  # noqa: BLE001 - writer errors are diagnostics only
            self._evidence_ok = False
            self._evidence_error = f"{lane}: {error}"
            return None
        # One bounded slot per lane. A later turn may skip a lane entirely.
        self._causes[lane] = (turn, generation, record)
        return record

    def _causes_for(self, turn: str | None, generation: int | None, *lanes: str) -> tuple:
        # A queued envelope or a restore has no lease. Two absent identities
        # cannot establish a predecessor, even within the same lane.
        if not turn or type(generation) is not int:
            return ()
        return tuple(sorted(
            record for lane, (owner, epoch, record) in self._causes.items()
            if lane in lanes and owner == turn and type(epoch) is int and epoch == generation
        ))

    def _subject(self, turn: str, generation: int, round_number: int | None) -> tuple:
        return (turn, generation, round_number)

    def _history(self, turn: str | None, generation: int | None, boundary: str) -> None:
        self._emit(
            "history", turn, generation,
            lambda: self.writer.history(
                (turn, generation, None),
                boundary,
                self.ports.history_snapshot(),
                self._causes_for(turn, generation, "resident", "history"),
            ),
        )

    def _closure(
        self,
        turn: str,
        generation: int,
        exit_kind: str,
        memory: str,
        point: str,
        fault: str | None,
        extent: str,
        fenced: bool,
    ) -> None:
        self._emit(
            "closure", turn, generation,
            lambda: self.writer.closure(
                self._subject(turn, generation, None),
                exit_kind,
                memory,
                point,
                fault,
                extent,
                fenced,
                self._causes_for(turn, generation, "resident", "tool", "outbox", "delivery"),
            ),
        )

    # -------------------------------------------------------------------- gates

    def _schedule_rows(self) -> Iterator[Mapping[str, Any]]:
        return self.fixtures.records("schedule")

    def _reach(self, gate: str) -> None:
        """Arm every matching failure; only a rendezvous row blocks the owner."""
        occurrence = self._gate_seen.get(gate, 0) + 1
        self._gate_seen[gate] = occurrence
        hold = False
        for row in self._schedule_rows():
            if row.get("incarnation") != self.incarnation or row.get("boundary") != gate:
                continue
            if row.get("occurrence") != occurrence:
                continue
            if row.get("stimulus") != self.config.script:
                raise SessionFault(
                    "schema",
                    "not_applied",
                    f"scheduled stimulus {row.get('stimulus')!r} does not match the selected replay",
                )
            fault = row.get("fault")
            if fault:
                self._armed.append(
                    _ArmedFault(site=str(row["site"]), fault=str(fault), visit=int(row["visit"]))
                )
            else:
                hold = True
        if not hold:
            return
        restart_cut = self.config.script == "restart"
        if restart_cut:
            if not self._evidence_ok:
                raise SessionFault("transport", "applied", self._evidence_error)
            # Seal the observed prefix and give up its writer before advertising the
            # cut. Abort closes only capture; it does not save/close the resident.
            self.writer.seal_restart_cut()
            self.writer.abort()
            self._closed = True
        if not self.gates.arrive(gate) or restart_cut:
            raise SessionStop(f"session stopped at gate {gate!r}")

    def _inject(self, site: str) -> str | None:
        """One fault may be armed at the named actual stage of this operation."""
        for index, armed in enumerate(self._armed):
            if armed.site != site:
                continue
            armed.seen += 1
            if armed.seen == armed.visit:
                del self._armed[index]
                return armed.fault
            return None
        return None

    # --------------------------------------------------------------- fixtures

    def _next_request_frames(self, expected: Sequence[Mapping[str, Any]] | None = None) -> list:
        """Consume one contiguous provider request group at the actual offline send."""
        self._request_ordinal += 1
        if self._frame_cursor is None:
            raise SessionFault("schema", "not_applied", "no provider frame cursor")
        group: list[Mapping[str, Any]] = []
        while True:
            try:
                frame = next(self._frame_cursor)
            except StopIteration as stop:
                raise SessionFault(
                    "schema", "not_applied", "provider frames ended before last=True"
                ) from stop
            if frame.get("incarnation") != self.incarnation:
                raise SessionFault(
                    "schema",
                    "not_applied",
                    "provider frame incarnation does not match this session",
                )
            if frame.get("request") != self._request_ordinal:
                raise SessionFault(
                    "schema",
                    "not_applied",
                    "provider frame request ordinal does not match the actual send",
                )
            group.append(frame)
            if frame.get("last"):
                break
        if expected is not None and group != list(expected):
            raise SessionFault("schema", "not_applied", "provider frame group changed shape")
        return group

    def _tool_response(self, call_id: str) -> Mapping[str, Any]:
        """Consume the one row keyed by this incarnation and accepted call ID."""
        if self._tool_index is None:
            index: dict[str, Mapping[str, Any]] = {}
            if self._tool_cursor is None:
                raise SessionFault("schema", "not_applied", "no tool response cursor")
            for response in self._tool_cursor:
                if response.get("incarnation") != self.incarnation:
                    continue
                key = str(response.get("call_id", ""))
                if not key or key in index:
                    raise SessionFault("schema", "not_applied", "duplicate or empty tool response key")
                index[key] = response
            self._tool_index = index
        response = self._tool_index.pop(call_id, None)
        if response is None:
            raise SessionFault("schema", "not_applied", f"no fixture tool response for {call_id!r}")
        return response

    def _bind_delivery(self, reply_id: str, fixture_reply_id: str) -> None:
        """Bind one fixture slot to the actual nonempty acceptance receipt ID."""
        if not reply_id:
            raise SessionFault("outbox_rejected", "not_applied", "outbox receipt is empty")
        self._reply_seq += 1
        if f"reply:{self._reply_seq}" != fixture_reply_id:
            raise SessionFault("schema", "not_applied", "transport slot binding is out of order")

    def _transport_response(self, fixture_reply_id: str) -> Mapping[str, Any] | None:
        """Fixture transport row already bound to the actual accepted reply ID."""
        if self._transport_index is None:
            index: dict[str, Mapping[str, Any]] = {}
            for response in self.fixtures.records("transport_responses"):
                if response.get("incarnation") != self.incarnation:
                    continue
                key = str(response.get("reply_id"))
                if key in index:
                    raise SessionFault("schema", "not_applied", "duplicate transport response")
                index[key] = response
            self._transport_index = index
        return self._transport_index.get(fixture_reply_id)

    # ------------------------------------------------------------- entry points

    def call_json(self, operation: str, payload_json: str) -> str:
        """One coarse typed call: identity and schema first, then the real body."""
        try:
            return _encode(self._dispatch(operation, payload_json))
        except SessionStop:
            raise
        except SessionFault as fault:
            return _encode(_fault_terminal(fault))
        except Exception as error:  # noqa: BLE001 - one diagnosed fault per operation
            return _encode(_fault_terminal(self._unexpected(error)))

    def _unexpected(self, error: Exception) -> SessionFault:
        """Classify an unexpected port failure without falsifying the crossed extent."""
        operation = self._operation
        unavailable = bool(getattr(error, "port_unavailable", False))
        if self._progress == "crossed":
            # The operation-specific boundary was crossed before the failure.
            extent = "applied"
        else:
            extent = EXTENT_BEFORE_BOUNDARY.get(operation, "uncertain")
        # An internal production fault is a handler fault (effects.hpp transport),
        # never the "unsupported operation" kind.
        kind = "unsupported" if unavailable else "transport"
        label = "production port unavailable" if unavailable else "production fault"
        return SessionFault(kind, extent, f"{label} in {operation or 'dispatch'}: {error}")

    def _dispatch(self, operation: str, payload_json: str) -> dict[str, Any]:
        self._operation = operation
        self._progress = ""
        if self._closed:
            raise SessionFault("unavailable", "not_applied", "session is closed")
        entry = SCHEMA.get(operation)
        if entry is None:
            raise SessionFault("schema", "not_applied", f"unknown operation {operation!r}")
        keys, _kind = entry
        try:
            payload = json.loads(payload_json)
        except json.JSONDecodeError as error:
            raise SessionFault("schema", "not_applied", f"malformed payload: {error}") from error
        if not isinstance(payload, list) or len(payload) != len(keys):
            raise SessionFault(
                "schema", "not_applied", f"operation {operation!r} expects {len(keys)} fields"
            )
        values = dict(zip(keys, payload, strict=True))
        generation = values.get("generation")
        turn = values.get("turn")
        if not isinstance(generation, int) or isinstance(generation, bool) or generation <= 0:
            raise SessionFault("stale", "not_applied", "generation must be positive")
        if not isinstance(turn, str) or not turn:
            raise SessionFault("stale", "not_applied", "turn identity is required")
        # Abandonment fences generation work, not its mandatory memory close.
        if generation in self._cancelled and operation != "close_turn":
            raise SessionFault("cancelled", "not_applied", "generation was abandoned")
        handler = getattr(self, f"_op_{operation}")
        return handler(values)

    def observe_resident(self, fields_json: str) -> None:
        """Feed one resident-lane projection exactly as project_resident produced it."""
        if not self._evidence_ok:
            return
        fields = json.loads(fields_json)
        if not isinstance(fields, list) or len(fields) != 7:
            self._evidence_ok = False
            self._evidence_error = "resident projection requires a seven-field JSON array"
            return
        turn, generation = fields[:2]
        self._emit("resident", turn, generation, lambda: self.writer.resident(
            fields, self._causes_for(turn, generation, "resident"),
        ))

    def checkpoint_json(self, reason: str) -> str:
        """Observed clean-shutdown point; never a fabricated saved event."""
        if self._closed:
            return "not_attempted"
        try:
            return self.ports.checkpoint(reason)
        except Exception:  # noqa: BLE001 - an unobserved save is unconfirmed
            return "unconfirmed"

    def seal_restart_cut(self) -> None:
        self.writer.seal_restart_cut()

    def finish(self) -> None:
        if not self._evidence_ok:
            self._abort_writer()
            raise SessionFault(
                "transport", "uncertain", self._evidence_error or "evidence incomplete"
            )
        try:
            self.writer.finish()
        except Exception as error:  # noqa: BLE001 - incomplete evidence cannot finalize
            self._abort_writer()
            raise SessionFault(
                "transport", "uncertain", f"evidence finalization failed: {error}"
            ) from error

    def abort(self, diagnostic: str) -> None:
        """Close without completing. The published writer abort takes no prose."""
        if not self._evidence_error:
            self._evidence_error = diagnostic
        self._abort_writer()

    def _abort_writer(self) -> None:
        try:
            self.writer.abort()
        except Exception:  # noqa: BLE001 - a closed writer keeps its diagnostics
            pass

    def shutdown(self) -> None:
        self._closed = True
        try:
            self.ports.shutdown()
        finally:
            close = getattr(self.fixtures, "close", None)
            if close is not None:
                close()

    # ----------------------------------------------------------------- handles

    def _register(self, value: Any, generation: int, kind: str = "other") -> str:
        handle = str(value)
        if not handle.isdigit() or int(handle) <= 0:
            raise SessionFault("schema", "applied" if self._progress == "crossed" else "not_applied", "session handle is not a positive id")
        self._handles[handle] = _Handle(value=handle, generation=generation, kind=kind)
        return handle

    def _require(self, value: Any, generation: int, kind: str) -> _Handle:
        if not isinstance(value, str) or not value:
            raise SessionFault("stale", "not_applied", f"{kind} handle is missing")
        handle = self._handles.get(value)
        if handle is None or handle.generation != generation:
            raise SessionFault("stale", "not_applied", f"{kind} handle is expired")
        return handle

    def cancel_generation(self, generation: int) -> None:
        """Abandon exactly this generation's unaccepted work; idempotent."""
        if generation in self._cancelled:
            return
        self._cancelled.add(generation)
        for value, handle in list(self._handles.items()):
            if handle.generation == generation:
                del self._handles[value]
                if handle.kind == "batch":
                    self._batches.pop(value, None)
                elif handle.kind == "draft":
                    self.ports.abandon(value)

    # -------------------------------------------------------------- operations

    def _op_open(self, values: Mapping[str, Any]) -> dict[str, Any]:
        turn = str(values["turn"])
        generation = int(values["generation"])
        self.ports.begin_turn(
            turn, str(values["message_id"]), str(values["text"]), str(values["binding"])
        )
        # Open's boundary is "opening L1 turn begun", not the durable point: a later
        # failure must not claim the turn was never started.
        self._progress = "crossed"
        self._history(turn, generation, "admission")
        point = self.ports.checkpoint("admission")
        return {"status": "ok", "point": point}

    def _op_open_background(self, values: Mapping[str, Any]) -> dict[str, Any]:
        turn = str(values["turn"])
        generation = int(values["generation"])
        reference = values["reference"]
        if type(reference) is not int or not 0 < reference < (1 << 64):
            raise SessionFault("schema", "not_applied", "invalid background input reference")
        if not self.ports.begin_background_turn(turn, reference):
            raise SessionFault("stale", "not_applied", "background input is unbound or consumed")
        self._progress = "crossed"
        self._history(turn, generation, "admission")
        point = self.ports.checkpoint("admission")
        return {"status": "ok", "point": point}

    def _op_preflight(self, values: Mapping[str, Any]) -> dict[str, Any]:
        advice = self.ports.preflight()
        if advice not in ("prepared", "needs_compaction"):
            raise SessionFault("schema", "applied", f"unexpected preflight advice {advice!r}")
        self._progress = "crossed"
        return {"status": "ok", "advice": advice, **(
            {"target_input_budget": 0, "reserved_output_tokens": 0} if advice == "needs_compaction" else {})}

    def _op_interject(self, values: Mapping[str, Any]) -> dict[str, Any]:
        turn = str(values["turn"])
        prefix = values["prefix"]
        if not isinstance(prefix, list) or not prefix:
            raise SessionFault("schema", "not_applied", "interjection prefix is empty")
        committed = self.ports.append_interjections(turn, prefix)
        if not isinstance(committed, int) or committed < 0 or committed > len(prefix):
            raise SessionFault("schema", "not_applied", "acknowledged prefix is out of range")
        if committed:
            # At least one input of the named prefix is committed to L1.
            self._progress = "crossed"
        # The acknowledged fold is a resident safe-point observation. The next
        # established history boundary captures the updated L1; v1 has no
        # separate interjection history boundary.
        return {"status": "ok", "acknowledged_prefix": committed}

    def _op_generate(self, values: Mapping[str, Any]) -> dict[str, Any]:
        turn = str(values["turn"])
        generation = int(values["generation"])
        round_number = int(values["round"])
        self._reach("model_stream_open")
        frames = self._next_request_frames()
        draft = self.ports.generate(
            turn,
            round_number,
            tuple(frames),
        )
        # Generate's boundary is "provider request submitted".
        self._progress = "crossed"
        expected = ("body", "prefix", "tools", "replay", "route")
        missing = [key for key in expected if key not in draft]
        if missing:
            self.ports.abandon(str(draft["handle"]))
            raise SessionFault("schema", "applied", f"generation evidence is missing {missing}")
        handle = self._register(str(draft["handle"]), generation, "draft")
        self._emit(
            "provider", turn, generation,
            lambda: self.writer.provider(
                self._subject(turn, generation, round_number),
                draft["body"],
                draft["prefix"],
                draft["tools"],
                draft["replay"],
                draft["route"],
                self._causes_for(turn, generation, "resident", "provider"),
            ),
        )
        return {"status": "ok", "draft": handle}

    def _op_accept(self, values: Mapping[str, Any]) -> dict[str, Any]:
        turn = str(values["turn"])
        generation = int(values["generation"])
        round_number = int(values["round"])
        draft = self._require(values["draft"], generation, "draft")
        if draft.kind != "draft":
            raise SessionFault("stale", "not_applied", "handle is not a generation draft")
        staged = self.ports.accept(draft.value, turn, round_number)
        # Accept's boundary is "staged assistant contribution published as canonical L1".
        self._progress = "crossed"
        del self._handles[draft.value]
        kind = staged.get("kind")
        if kind == "batch":
            calls = staged.get("calls")
            if not isinstance(calls, list) or not calls or not all(isinstance(c, str) and c for c in calls):
                raise SessionFault("schema", "applied", "accepted batch has no ordered calls")
            handle = self._register(str(staged["handle"]), generation, "batch")
            self._batches[handle] = [str(call) for call in calls]
            mid_text = staged.get("mid_text")
            # Continuing text of a confirmed batch is a mid-text reference, never a
            # terminal answer reference.
            text_handle = self._register(str(mid_text), generation, "mid_text") if mid_text else None
            return {"status": "ok", "kind": "batch", "batch": handle, "calls": list(calls),
                    "mid_text": text_handle}
        if kind == "answer":
            text_handle = self._register(str(staged["text"]), generation, "terminal")
            return {"status": "ok", "kind": "answer", "text": text_handle}
        raise SessionFault("schema", "applied", f"unknown accepted contribution {kind!r}")

    def _op_invoke(self, values: Mapping[str, Any]) -> dict[str, Any]:
        turn = str(values["turn"])
        generation = int(values["generation"])
        round_number = int(values["round"])
        batch = self._require(values["batch"], generation, "batch")
        call_id = values["call_id"]
        if not isinstance(call_id, str) or not call_id:
            raise SessionFault("stale", "not_applied", "call identity is required")
        ordered = self._batches.get(batch.value)
        if not ordered:
            raise SessionFault("stale", "not_applied", "batch has no ordered calls")
        if not ordered or ordered[0] != call_id:
            # Only the named next call of the published batch may be issued.
            raise SessionFault("stale", "not_applied", f"call {call_id!r} is not the next call")
        self._reach("first_tool_in_flight")
        name = self.ports.capability(turn, call_id)
        revoked = self._inject("authority_check")
        if not name:
            raise SessionFault("revoked", "not_applied", "call is not published for execution")
        arguments = self.ports.tool_arguments(turn, call_id)
        # Invoke's boundary is "named call issued for execution".
        self._progress = "crossed"
        issued = self._emit(
            "tool", turn, generation,
            lambda: self.writer.tool(
                self._subject(turn, generation, round_number), "issue", call_id, str(name), arguments,
                self._causes_for(turn, generation, "provider"),
            ),
        )
        if revoked == "revoked":
            # Same fault boundary as reference: Execution receives the
            # accepted call, refuses its body, and records a paired domain
            # rejection. No scripted tool body response is consumed.
            self.ports.record_result(turn, call_id, str(name), {
                "outcome": "rejected", "error_code": revoked,
                "message": f"tool {name} was refused at the authority check",
            }, False)
            ordered.pop(0)
            self._emit("tool", turn, generation, lambda: self.writer.tool(
                self._subject(turn, generation, round_number), "fault", call_id,
                str(name), {"stage": "authority_check", "fault": revoked},
                (issued,) if issued else ()))
            return {"status": "ok", "call_id": call_id, "tool_ok": False}
        loss = self._inject("tool_after_issue")
        if loss == "transport" or self._tool_transport_lost:
            # The tool RPC's confirmation is lost, not the resident's Invoke
            # receipt. Record the true uncertain domain outcome, keep the
            # accepted batch paired, and request a stop after its seal.
            self._tool_transport_lost = True
            self.ports.record_result(turn, call_id, str(name), {"outcome": "uncertain"}, False)
            ordered.pop(0)
            self._emit("tool", turn, generation, lambda: self.writer.tool(
                self._subject(turn, generation, round_number), "fault", call_id,
                str(name), {"stage": "tool_after_issue", "fault": "transport"},
                (issued,) if issued else ()))
            return {"status": "ok", "call_id": call_id, "tool_ok": False, "stop_after_batch": True}
        response = self._tool_response(call_id)
        outcome = response.get("outcome")
        ok = outcome == "return"
        value = response.get("value") if ok else response
        self.ports.record_result(turn, call_id, str(name), value, ok)
        ordered.pop(0)
        self._emit(
            "tool", turn, generation,
            lambda: self.writer.tool(
                self._subject(turn, generation, round_number), "result" if ok else "fault",
                call_id, str(name), value, (issued,) if issued else (),
            ),
        )
        return {"status": "ok", "call_id": call_id, "tool_ok": ok}

    def _op_seal_round(self, values: Mapping[str, Any]) -> dict[str, Any]:
        turn = str(values["turn"])
        generation = int(values["generation"])
        round_number = int(values["round"])
        sealed = self.ports.seal_round(turn, round_number)
        # SealRound's boundary is "completed round sealed in memory".
        self._progress = "crossed"
        point = str(sealed.get("point", "degraded")) if isinstance(sealed, Mapping) else "degraded"
        if point not in ("saved", "degraded"):
            raise SessionFault("schema", "not_applied", f"unexpected round point {point!r}")
        self._history(turn, generation, "round")
        if self.config.script == "restart" and point != "saved":
            raise SessionFault("transport", "applied", "restart round checkpoint was not saved")
        self._reach("accepted_round_saved")
        # The round seal retires the batch and draft references of this generation;
        # a text reference is consumed by the reply that follows this seal.
        for value in list(self._batches):
            handle = self._handles.get(value)
            if handle is not None and handle.generation == generation:
                del self._handles[value]
                del self._batches[value]
        return {"status": "ok", "point": point}

    def _op_present_update(self, values: Mapping[str, Any]) -> dict[str, Any]:
        turn = str(values["turn"])
        generation = int(values["generation"])
        handle = self._require(values["text"], generation, "mid-text")
        if handle.kind != "mid_text":
            raise SessionFault("stale", "not_applied", "text is not a continuing batch text")
        present = getattr(self.ports, "present_update", None)
        if present is None:
            raise SessionFault(
                "unsupported", "not_applied", "production port cannot present continuing text"
            )
        present(turn, handle.value)
        # The continuing text is presented once; no reply ID, outbox slot or transport
        # response is produced here.
        self._progress = "crossed"
        del self._handles[handle.value]
        return {"status": "ok", "presented": True}

    def _op_reply(self, values: Mapping[str, Any]) -> dict[str, Any]:
        turn = str(values["turn"])
        generation = int(values["generation"])
        round_number = int(values["round"])
        text = self._require(values["text"], generation, "text")
        kind = str(values["kind"])
        if kind != "terminal":
            # effects.hpp: "Reply is terminal only". Continuing text presents through
            # present_update and never consumes an outbox slot, a delivery record or a
            # fixture reply:N slot.
            raise SessionFault(
                "stale", "not_applied",
                f"{kind} text is not a terminal answer; present it with present_update",
            )
        if text.kind not in ("terminal", "other"):
            raise SessionFault(
                "stale", "not_applied", f"{text.kind} text cannot be sent as a terminal reply"
            )
        opening_binding, body = self.ports.reply_payload(turn, text.value)
        self._reach("delivery_pending")
        rejection = self._inject("outbox_before_accept")
        if rejection in ("outbox_rejected", "revoked"):
            # This is the local decision, before creating a receipt or a delivery slot.
            self._emit(
                "outbox", turn, generation,
                lambda: self.writer.outbox(
                    self._subject(turn, generation, round_number),
                    "rejected", None, {"binding": opening_binding, "reason": rejection}, body,
                    self._causes_for(turn, generation, "provider", "tool"),
                ),
            )
            return {"status": "ok", "delivery_rejected": "local outbox rejected the reply"}
        reply_id = self.ports.queue_reply(turn, text.value, kind)
        # Reply's boundary is "local outbox accepted this message".
        self._progress = "crossed"
        if not isinstance(reply_id, str) or not reply_id:
            raise SessionFault("outbox_rejected", "not_applied", "local outbox returned no receipt")
        fixture_reply_id = f"reply:{self._reply_seq + 1}"
        self._bind_delivery(reply_id, fixture_reply_id)
        accepted = self._emit(
            "outbox", turn, generation,
            lambda: self.writer.outbox(
                self._subject(turn, generation, round_number),
                "accepted",
                reply_id,
                {"binding": opening_binding},
                body,
                self._causes_for(turn, generation, "provider", "tool"),
            ),
        )
        response = self._transport_response(fixture_reply_id)
        if self._inject("remote_delivery") == "remote_delivery":
            stage = "failed"
            detail: Any = {"kind": "transport", "diagnostic": "remote delivery failed"}
        elif response is None:
            stage = "uncertain"
            detail = {"kind": "transport", "diagnostic": "transport outcome was not observed"}
        elif str(response.get("outcome")) == "delivered":
            stage = "delivered"
            detail = {"delivered": True}
        elif str(response.get("outcome")) == "failed":
            stage = "failed"
            detail = {"kind": "transport", "diagnostic": str(response.get("diagnostic", ""))}
        else:
            stage = "uncertain"
            detail = {"kind": "transport", "diagnostic": str(response.get("diagnostic", ""))}
        # A remote failure after local acceptance is a delivery diagnostic, never a
        # failed local settlement: the outbox receipt above stays as observed.
        self.ports.dispatch_delivery(reply_id, {"stage": stage, "detail": detail})
        self._emit(
            "delivery", turn, generation,
            lambda: self.writer.delivery(
                self._subject(turn, generation, round_number), stage, reply_id, detail,
                (accepted,) if accepted else (),
            ),
        )
        return {"status": "ok", "reply_id": reply_id}

    def _op_close_turn(self, values: Mapping[str, Any]) -> dict[str, Any]:
        turn = str(values["turn"])
        generation = int(values["generation"])
        exit_kind = str(values["exit_kind"])
        reason = str(values["reason"])
        try:
            memory = self.ports.close_turn(turn, exit_kind, reason)
        except Exception as error:  # noqa: BLE001 - both stages stay reportable
            # The settlement was not observed AND the save is provably skipped: this
            # path never reaches ports.checkpoint, so the point is not_attempted.
            diagnostic: dict[str, Any] | None = {
                "kind": "transport",
                "diagnostic": f"close settlement was not observed: {error}",
            }
            self._record_closure(turn, generation, exit_kind, "unconfirmed",
                                 "not_attempted", diagnostic)
            return {
                "status": "close",
                "memory": "unconfirmed",
                "checkpoint": "not_attempted",
                "diagnostic": diagnostic,
            }
        self._progress = "crossed"
        if memory not in EXTENT_BY_MEMORY:
            raise SessionFault("schema", "applied", f"unexpected memory settlement {memory!r}")
        diagnostic = None
        memory_fault = self._inject("memory_close")
        if memory_fault:
            # The armed value is a FaultName, never the site name. A close failure may
            # never be consumed and reported as a confirmed settlement.
            if memory_fault == "closure_pending":
                memory = "pending"  # known unclosed
            else:
                memory = "unconfirmed"  # the settlement outcome is not observed
            diagnostic = {
                "kind": memory_fault,
                "diagnostic": f"close settlement fault at memory_close: {memory_fault}",
            }
        point = "not_attempted"
        if memory == "closed":
            checkpoint_fault = self._inject("close_checkpoint")
            if checkpoint_fault is None:
                try:
                    point = self.ports.checkpoint("close_turn")
                except Exception:  # noqa: BLE001 - an unobserved save is unconfirmed
                    point = "unconfirmed"
            elif checkpoint_fault == "transport":
                point = "unconfirmed"
            else:
                point = "degraded"
            if point not in ("saved", "degraded", "unconfirmed"):
                point = "unconfirmed"
            if point == "unconfirmed":
                # The lost checkpoint stays diagnosable even though RAM settlement was known.
                diagnostic = {"kind": "transport",
                              "diagnostic": "close checkpoint was not observed"}
            elif point == "degraded" and checkpoint_fault:
                diagnostic = {"kind": checkpoint_fault,
                              "diagnostic": f"close checkpoint fault: {checkpoint_fault}"}
        if self._inject("close_receipt") == "transport":
            diagnostic = {"kind": "transport", "diagnostic": "close receipt transport failed"}
        self._record_closure(turn, generation, exit_kind, memory, point, diagnostic)
        return {
            "status": "close",
            "memory": memory,
            "checkpoint": point,
            "diagnostic": diagnostic,
        }

    def _record_closure(
        self,
        turn: str,
        generation: int,
        exit_kind: str,
        memory: str,
        point: str,
        diagnostic: Mapping[str, Any] | None,
    ) -> None:
        """Closure lane: extent is carried by memory, fault by the returned receipt."""
        if memory == "closed":
            # Capture the observed settled L1 even if the independent save failed.
            self._history(turn, generation, "close")
        self._closure(
            turn,
            generation,
            exit_kind,
            memory,
            point,
            str(diagnostic["kind"]) if diagnostic else None,
            EXTENT_BY_MEMORY[memory],
            memory == "unconfirmed",
        )


def open_session(config_json: str, gates: GatePort | Callable[[str], bool]) -> Session:
    """Open this run's verified fixture view, evidence writer and restored services.

    The pinned Portal binding supplies ``gates``: the native edge's fixture rendezvous.
    """
    _validate_schema()
    try:
        raw = json.loads(config_json)
    except json.JSONDecodeError as error:
        raise SessionFault("schema", "not_applied", f"malformed configuration: {error}") from error
    if not isinstance(raw, Mapping):
        raise SessionFault("schema", "not_applied", "configuration must be an object")
    config = parse_config(raw)

    # Both shared formats are imported, never reimplemented: the corpus package and
    # the evidence writer are owned by their own modules.
    from pal_native_corpus import open_fixture
    from pal_native_evidence import open_writer

    import pal_native_edge_ports as production_ports

    fixtures = open_fixture(
        config.corpus_file, config.script, config.wire, config.corpus_sha256
    )
    writer = open_writer(
        config.evidence_dir,
        "native",
        config.script,
        config.wire,
        config.corpus_sha256,
        resume=config.resume,
    )
    ports = production_ports.ProductionPorts(config)
    # Portal exports the one-method gate as a typed callable. Keep the existing
    # GatePort shape for the session and for direct Python consumers.
    gate_port = SimpleNamespace(arrive=gates) if callable(gates) else gates
    session = Session(config=config, fixtures=fixtures, writer=writer, ports=ports,
                      gates=gate_port, incarnation=2 if config.resume else 1)
    session._frame_cursor = fixtures.records("provider_frames")
    session._tool_cursor = fixtures.records("tool_responses")
    session._tool_schema_rows = tuple(fixtures.records("tool_schemas"))
    try:
        ports.configure_tools(session._tool_schema_rows)
        restored = ports.restore()
    except Exception:
        # A failed restore keeps the original recovery point and the writer aborted.
        writer.abort()
        fixtures.close()
        ports.shutdown()
        raise
    if restored:
        session._history(None, None, "restore")
    return session
