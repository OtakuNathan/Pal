"""Verifier-owned doubles for the python_boundary_edge session contract.

Written independently of the developer corpus. The doubles follow the *published*
contracts of the shared dependencies, not this module's expectations:

* ``pal_native_evidence.pyi`` - ``abort(self) -> None`` (no diagnostic argument),
  lane methods with the frozen field order, ``finish``/``seal_restart_cut``.
* ``pal_native_corpus.pyi`` - ``FixtureView.records`` yields an independent cursor per
  call; ``close`` is idempotent.

A double that widened ``abort`` to accept prose would hide the real edge between this
module and the evidence writer, which is why it is pinned to the published signature.
"""

from __future__ import annotations

from collections.abc import Iterator, Mapping, Sequence
from pathlib import Path
from typing import Any
import sys

EDGE_DIR = Path(__file__).resolve().parents[3] / "experiments" / "native_core" / "edge"
if str(EDGE_DIR) not in sys.path:
    sys.path.insert(0, str(EDGE_DIR))

import pal_native_edge as edge  # noqa: E402  (module under test, path set above)

LANES = ("resident", "history", "provider", "tool", "outbox", "delivery", "closure")


class RecordingFixture:
    """FixtureView double: one independent cursor per ``records`` call."""

    def __init__(self, streams: Mapping[str, Sequence[Mapping[str, Any]]]) -> None:
        self._streams = {name: list(rows) for name, rows in streams.items()}
        self.closed = 0

    def records(self, stream: str) -> Iterator[Mapping[str, Any]]:
        return iter([dict(row) for row in self._streams.get(stream, [])])

    def close(self) -> None:
        self.closed += 1


class RecordingWriter:
    """EvidenceWriter double with the published ``abort(self)`` signature."""

    def __init__(self) -> None:
        self.records: list[tuple[str, tuple]] = []
        self.finished = 0
        self.aborted = 0
        self.restart_cuts = 0

    def _record(self, lane: str, payload: tuple) -> tuple[int, str, int]:
        self.records.append((lane, payload))
        return (1, lane, len(self.records))

    def resident(self, fields: Sequence[Any], causes: Sequence[Any]) -> tuple[int, str, int]:
        return self._record("resident", (fields, tuple(causes)))

    def history(self, subject, boundary, ordered_turns, causes) -> tuple[int, str, int]:
        return self._record("history", (subject, boundary, ordered_turns, tuple(causes)))

    def provider(self, subject, body, prefix, ordered_tools, replay, route, causes):
        return self._record(
            "provider", (subject, body, prefix, ordered_tools, replay, route, tuple(causes))
        )

    def tool(self, subject, stage, call_id, name, value, causes):
        return self._record("tool", (subject, stage, call_id, name, value, tuple(causes)))

    def outbox(self, subject, stage, reply_id, binding, text, causes):
        return self._record("outbox", (subject, stage, reply_id, binding, text, tuple(causes)))

    def delivery(self, subject, stage, reply_id, status, causes):
        return self._record("delivery", (subject, stage, reply_id, status, tuple(causes)))

    def closure(self, subject, exit_kind, memory, point, fault, extent, fenced, causes):
        return self._record(
            "closure",
            (subject, exit_kind, memory, point, fault, extent, fenced, tuple(causes)),
        )

    def seal_restart_cut(self) -> None:
        self.restart_cuts += 1

    def finish(self) -> None:
        self.finished += 1

    def abort(self) -> None:
        self.aborted += 1

    def lane_records(self, lane: str) -> list[tuple]:
        return [payload for name, payload in self.records if name == lane]

    def lanes(self) -> list[str]:
        return [name for name, _ in self.records]


class RecordingPorts:
    """Narrow production-port double; every observation is scripted by the test."""

    def __init__(self) -> None:
        self.points: list[str] = ["saved"]
        self.memory = "closed"
        self.advice = "prepared"
        self.contribution: dict[str, Any] = {"kind": "answer", "text": "9"}
        self.capability_name = "note_read"
        self.tool_rows: dict[str, Mapping[str, Any]] = {}
        self.raise_in: dict[str, Exception] = {}
        self.calls: list[str] = []
        self.results: list[tuple[str, str, str, Any, bool]] = []
        self.deliveries: list[tuple[str, Mapping[str, Any]]] = []
        self.drafts: list[str] = []
        self.abandoned: list[str] = []
        self.replies: list[tuple[str, str, str]] = []
        self.presented: list[tuple[str, str]] = []
        self.cancelled: list[int] = []
        self.backends: list[str] = []
        self._reply_seq = 0
        self._draft_seq = 0

    def _maybe_raise(self, name: str) -> None:
        error = self.raise_in.get(name)
        if error is not None:
            raise error

    def restore(self) -> bool:
        self.calls.append("restore")
        self._maybe_raise("restore")
        return False

    def configure_tools(self, rows) -> None:
        pass

    def shutdown(self) -> None:
        pass

    def checkpoint(self, reason: str) -> str:
        self.calls.append(f"checkpoint:{reason}")
        self._maybe_raise("checkpoint")
        return self.points.pop(0) if self.points else "saved"

    def history_snapshot(self) -> Any:
        self.calls.append("history_snapshot")
        return []

    def begin_turn(self, turn, message_id, text, binding) -> None:
        self.calls.append(f"begin_turn:{turn}")
        self.backends.append(message_id)
        self._maybe_raise("begin_turn")

    def begin_background_turn(self, turn, reference) -> bool:
        return False

    def append_interjections(self, turn, prefix) -> int:
        self.calls.append(f"append_interjections:{turn}")
        self._maybe_raise("append_interjections")
        return len(prefix)

    def preflight(self) -> str:
        self.calls.append("preflight")
        self._maybe_raise("preflight")
        return self.advice

    def generate(self, turn, round_number, frames):
        self.calls.append(f"generate:{turn}:{round_number}")
        self._maybe_raise("generate")
        self._draft_seq += 1
        handle = str(self._draft_seq)
        self.drafts.append(handle)
        return {
            "handle": handle,
            "body": ["bytes", "AAAA"],
            "prefix": [],
            "tools": [],
            "replay": [],
            "route": {"cache": "off"},
        }

    def accept(self, draft, turn, round_number):
        self.calls.append(f"accept:{draft}")
        self._maybe_raise("accept")
        return dict(self.contribution)

    def abandon(self, draft) -> None:
        self.abandoned.append(draft)

    def capability(self, turn, call_id) -> str:
        self.calls.append(f"capability:{call_id}")
        return self.capability_name

    def tool_arguments(self, turn, call_id) -> dict:
        return {}

    def record_result(self, turn, call_id, name, value, ok) -> None:
        self.calls.append(f"record_result:{call_id}")
        self.results.append((turn, call_id, name, value, ok))
        self._maybe_raise("record_result")

    def seal_round(self, turn, round_number):
        self.calls.append(f"seal_round:{turn}:{round_number}")
        self._maybe_raise("seal_round")
        return {"point": self.points.pop(0) if self.points else "saved"}

    def reply_payload(self, turn, text):
        return "binding:1", f"answer for {text}"

    def queue_reply(self, turn, text, kind):
        self.calls.append(f"queue_reply:{turn}:{kind}")
        self._maybe_raise("queue_reply")
        self._reply_seq += 1
        receipt = f"local-receipt:{self._reply_seq}"
        self.replies.append((turn, text, kind))
        return receipt

    def dispatch_delivery(self, reply_id, response) -> None:
        self.calls.append(f"dispatch_delivery:{reply_id}")
        self.deliveries.append((reply_id, dict(response)))

    def present_update(self, turn, text) -> None:
        """Continuing text accepted for local presentation; no outbox slot."""
        self.calls.append(f"present_update:{turn}:{text}")
        self._maybe_raise("present_update")
        self.presented.append((turn, str(text)))

    def close_turn(self, turn, exit_kind, reason):
        self.calls.append(f"close_turn:{turn}:{exit_kind}")
        self._maybe_raise("close_turn")
        return self.memory

    def cancel_generation(self, generation) -> None:
        self.cancelled.append(generation)


class ReleasingGates:
    """GatePort double that releases every occurrence and records the boundaries."""

    def __init__(self, release: bool = True) -> None:
        self.release = release
        self.hits: list[str] = []

    def arrive(self, gate: str) -> bool:
        self.hits.append(gate)
        return self.release


def session_config(script: str = "ordinary", wire: str = "openai_completion") -> edge.SessionConfig:
    """A launch description whose mutable roots are never touched by these cases."""
    return edge.SessionConfig(
        script=script,
        wire=wire,
        corpus_file=Path("/nonexistent/verifier.palcorpus"),
        corpus_sha256="a" * 64,
        recovery_root=Path("/nonexistent/verifier-root"),
        evidence_dir=Path("/nonexistent/verifier-evidence"),
        capacity=8,
        resume=False,
    )


def build_session(
    ports: RecordingPorts,
    writer: RecordingWriter,
    *,
    script: str = "ordinary",
    schedule: Sequence[Mapping[str, Any]] = (),
    provider_frames: Sequence[Mapping[str, Any]] = (),
    tool_responses: Sequence[Mapping[str, Any]] = (),
    gates: ReleasingGates | None = None,
) -> tuple[edge.Session, ReleasingGates]:
    """The session under test, wired exactly as ``open_session`` wires it."""
    fixtures = RecordingFixture(
        {
            "schedule": schedule,
            "provider_frames": provider_frames,
            "tool_responses": tool_responses,
        }
    )
    rendezvous = gates if gates is not None else ReleasingGates()
    session = edge.Session(
        config=session_config(script),
        fixtures=fixtures,
        writer=writer,
        ports=ports,
        gates=rendezvous,
    )
    session._frame_cursor = fixtures.records("provider_frames")
    session._tool_cursor = fixtures.records("tool_responses")
    return session, rendezvous


def call(session: edge.Session, operation: str, *fields: Any) -> dict[str, Any]:
    """One coarse typed call, parsed back to the terminal object."""
    import json

    return json.loads(session.call_json(operation, json.dumps(list(fields))))
