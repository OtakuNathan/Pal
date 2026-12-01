"""Verifier checks for the close and fault semantics of the native edge session.

Every expectation is quoted from the frozen contract, never from the implementation:

* ``effects.hpp`` CloseTurn: "Even a transport loss for an admitted CloseTurn returns
  both stage observations (unconfirmed only where unknown). Its extent is carried by
  memory itself: closed=applied, pending=not_applied, unconfirmed=uncertain."
* ``python_edge.hpp`` closure lane: ``[exit_kind, memory_state, close_point,
  fault_kind_or_null, extent, admission_fenced]``; "Record only observed stages."
* ``python_edge.hpp`` CloseTurn: "If a failed close skipped the save, report
  not_attempted, not degraded. Preserve known stages on transport loss."
* ``effects.hpp`` extent: "not_applied rules out crossing it, applied confirms it,
  uncertain proves neither" and Open's boundary is "opening L1 turn begun".

The session's own logic is driven for real; the production ports, the shared corpus
view and the shared evidence writer are verifier-owned doubles that follow their
published signatures (see verifier_doubles.py).
"""

from __future__ import annotations

import pytest

from verifier_doubles import (
    RecordingPorts,
    RecordingWriter,
    build_session,
    call,
)

# effects.hpp: the CloseTurn extent is carried by the memory stage.
EXTENT_BY_MEMORY = {"closed": "applied", "pending": "not_applied", "unconfirmed": "uncertain"}


def _close(session, *, turn: str = "turn:1", generation: int = 1) -> dict:
    return call(session, "close_turn", turn, generation, 7, "completed", "done")


def _closure(writer: RecordingWriter) -> tuple:
    records = writer.lane_records("closure")
    assert len(records) == 1, f"one close produced {len(records)} closure observations"
    return records[0]


def test_closed_close_records_an_applied_settlement() -> None:
    ports = RecordingPorts()
    writer = RecordingWriter()
    session, _ = build_session(ports, writer)

    receipt = _close(session)
    assert receipt["status"] == "close"
    assert (receipt["memory"], receipt["checkpoint"]) == ("closed", "saved")
    assert receipt["diagnostic"] is None

    _subject, _exit, memory, point, fault, extent, fenced, _causes = _closure(writer)
    assert (memory, point) == ("closed", "saved")
    assert fault is None
    assert extent == EXTENT_BY_MEMORY["closed"]
    assert fenced is False


def test_pending_close_records_a_provably_unapplied_settlement() -> None:
    ports = RecordingPorts()
    ports.memory = "pending"
    writer = RecordingWriter()
    session, _ = build_session(ports, writer)

    receipt = _close(session)
    # A known unclosed turn also proves the save was skipped, never "degraded".
    assert (receipt["memory"], receipt["checkpoint"]) == ("pending", "not_attempted")
    assert receipt["diagnostic"] is None

    _subject, _exit, memory, point, fault, extent, fenced, _causes = _closure(writer)
    assert (memory, point) == ("pending", "not_attempted")
    assert extent == EXTENT_BY_MEMORY["pending"], (
        "a known unclosed turn proves the RAM settlement boundary was not crossed"
    )
    assert fault is None
    assert fenced is False


def test_unconfirmed_close_records_an_uncertain_settlement() -> None:
    ports = RecordingPorts()
    ports.memory = "unconfirmed"
    writer = RecordingWriter()
    session, _ = build_session(ports, writer)

    receipt = _close(session)
    assert receipt["memory"] == "unconfirmed"
    # An unknown settlement proved nothing about the save either.
    assert receipt["checkpoint"] == "not_attempted"

    _subject, _exit, memory, point, fault, extent, fenced, _causes = _closure(writer)
    assert memory == "unconfirmed"
    assert extent == EXTENT_BY_MEMORY["unconfirmed"], (
        "an unobserved settlement proves neither crossing nor its absence"
    )
    if receipt["diagnostic"] is not None:
        assert fault == receipt["diagnostic"]["kind"], (
            "the closure lane must carry the fault kind the returned receipt reports"
        )
    assert fenced is True


def test_close_checkpoint_transport_loss_is_recorded_in_the_closure_lane() -> None:
    """A scheduled transport loss at the checkpoint is an observed stage, not silence."""
    script = "transport_loss"
    schedule = [
        {
            "incarnation": 1,
            "boundary": "accepted_round_saved",
            "occurrence": 1,
            "stimulus": script,
            "fault": "transport",
            "site": "close_checkpoint",
            "visit": 1,
        }
    ]
    ports = RecordingPorts()
    writer = RecordingWriter()
    session, gates = build_session(ports, writer, script=script, schedule=schedule)

    sealed = call(session, "seal_round", "turn:1", 1, 1, 1)
    assert sealed["status"] == "ok"
    # A fault row arms the endpoint injection without acquiring a driver hold.
    assert gates.hits == []

    receipt = _close(session)
    assert (receipt["memory"], receipt["checkpoint"]) == ("closed", "unconfirmed")
    assert receipt["diagnostic"]["kind"] == "transport"

    _subject, _exit, memory, point, fault, extent, fenced, _causes = _closure(writer)
    assert (memory, point) == ("closed", "unconfirmed")
    assert fault == "transport", (
        "the lost checkpoint must stay diagnosable in the closure observation"
    )
    # RAM settlement is still known: it is the checkpoint stage that was lost.
    assert extent == EXTENT_BY_MEMORY["closed"]
    assert fenced is False


def test_fault_after_the_l1_turn_started_is_not_reported_as_not_crossed() -> None:
    """Open's boundary is 'opening L1 turn begun', not the durable point."""
    ports = RecordingPorts()
    ports.raise_in["checkpoint"] = RuntimeError("journal write failed")
    writer = RecordingWriter()
    session, _ = build_session(ports, writer)

    terminal = call(session, "open", "turn:1", 1, 1, "msg:1", "hello", "binding:1")
    assert "begin_turn:turn:1" in ports.calls, "the L1 turn really was opened first"
    assert terminal["status"] == "fault"
    assert terminal["extent"] != "not_applied", (
        "not_applied rules out crossing the boundary, but the opening L1 turn was begun"
    )


def test_armed_memory_close_fault_reports_a_known_unclosed_turn() -> None:
    """A closed settlement cannot be reported when the fixture arms a close failure.

    pal_native_corpus.pyi: a FaultStep "arms the named failure at the specified stage";
    an armed fault on the selected terminal path is a fixture/run error, never a
    passing trace. effects.hpp: ClosePending is a *known unclosed* turn.
    """
    script = "stale_teardown"
    schedule = [
        {
            "incarnation": 1,
            "boundary": "accepted_round_saved",
            "occurrence": 1,
            "stimulus": script,
            "fault": "closure_pending",
            "site": "memory_close",
            "visit": 1,
        }
    ]
    ports = RecordingPorts()
    writer = RecordingWriter()
    session, gates = build_session(ports, writer, script=script, schedule=schedule)

    assert call(session, "seal_round", "turn:1", 1, 1, 1)["status"] == "ok"
    # A fault row arms the endpoint injection without acquiring a driver hold.
    assert gates.hits == []

    receipt = _close(session)
    assert receipt["memory"] == "pending", (
        "the armed closure_pending must be observable as a known unclosed turn, "
        f"not reported as {receipt['memory']!r}"
    )
    assert receipt["checkpoint"] == "not_attempted"

    _subject, _exit, memory, point, fault, extent, fenced, _causes = _closure(writer)
    assert (memory, point) == ("pending", "not_attempted")
    assert extent == EXTENT_BY_MEMORY["pending"]
    assert fenced is False


def test_armed_memory_close_transport_leaves_the_save_skipped() -> None:
    """A lost settlement is unconfirmed, and the skipped save is still proven skipped."""
    script = "transport_loss"
    schedule = [
        {
            "incarnation": 1,
            "boundary": "accepted_round_saved",
            "occurrence": 1,
            "stimulus": script,
            "fault": "transport",
            "site": "memory_close",
            "visit": 1,
        }
    ]
    ports = RecordingPorts()
    writer = RecordingWriter()
    session, _gates = build_session(ports, writer, script=script, schedule=schedule)

    assert call(session, "seal_round", "turn:1", 1, 1, 1)["status"] == "ok"
    receipt = _close(session)
    assert (receipt["memory"], receipt["checkpoint"]) == ("unconfirmed", "not_attempted")
    assert receipt["diagnostic"] is not None and receipt["diagnostic"]["kind"] == "transport"
    # No durable save may be claimed or synthesized for a settlement that was lost.
    assert "checkpoint:close_turn" not in ports.calls

    _subject, _exit, memory, point, fault, extent, fenced, _causes = _closure(writer)
    assert (memory, point) == ("unconfirmed", "not_attempted")
    assert fault == receipt["diagnostic"]["kind"]
    assert extent == EXTENT_BY_MEMORY["unconfirmed"]
    assert fenced is True


def test_degraded_save_reports_the_observed_point() -> None:
    """degraded means the save was attempted without a confirmed new point."""
    ports = RecordingPorts()
    ports.points = ["degraded"]
    writer = RecordingWriter()
    session, _ = build_session(ports, writer)

    receipt = _close(session)
    assert (receipt["memory"], receipt["checkpoint"]) == ("closed", "degraded")
    assert receipt["diagnostic"] is None

    _subject, _exit, memory, point, fault, extent, fenced, _causes = _closure(writer)
    assert (memory, point) == ("closed", "degraded")
    assert fault is None
    # RAM settlement is confirmed; only the durable point is not.
    assert extent == EXTENT_BY_MEMORY["closed"]
    assert fenced is False


def test_failed_settlement_skips_the_save() -> None:
    """effects.hpp ClosePoint: not_attempted is "known skipped (e.g. early return on
    failed memory settlement)"; unconfirmed means the observation was lost."""
    ports = RecordingPorts()
    ports.raise_in["close_turn"] = RuntimeError("memory settlement unavailable")
    writer = RecordingWriter()
    session, _ = build_session(ports, writer)

    receipt = _close(session)
    assert receipt["memory"] == "unconfirmed"
    assert receipt["checkpoint"] == "not_attempted", (
        "this path never calls the save, so the skipped point is known, not lost"
    )
    assert "checkpoint:close_turn" not in ports.calls

    _subject, _exit, memory, point, fault, extent, fenced, _causes = _closure(writer)
    assert (memory, point) == ("unconfirmed", "not_attempted")
    assert extent == EXTENT_BY_MEMORY["unconfirmed"]
    assert fault == "transport"
    assert fenced is True


def test_continuing_text_never_becomes_an_outbox_reply() -> None:
    """python_edge.hpp:113-117: the outbox lane is "terminal Reply only".

    Continuing text is a local presentation: neither success nor failure of that path
    may create an outbox/delivery record or consume a fixture reply:N slot
    (pal_native_reference.pyi:43-47).
    """
    frames = [{"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}]
    ports = RecordingPorts()
    ports.contribution = {"kind": "batch", "handle": "11", "calls": ["call:1"], "mid_text": "12"}
    writer = RecordingWriter()
    session, _ = build_session(ports, writer, provider_frames=frames)

    assert call(session, "generate", "turn:1", 1, 1, 1)["status"] == "ok"
    accepted = call(session, "accept", "turn:1", 1, 2, 1, "1")
    assert accepted["kind"] == "batch" and accepted["mid_text"] == "12"

    # Whatever terminal the session returns for a non-terminal reply attempt, the
    # continuing text must not be recorded as a local outbox acceptance or delivery.
    call(session, "reply", "turn:1", 1, 3, 1, accepted["mid_text"], "mid_text")
    assert writer.lane_records("outbox") == [], (
        "continuing text produced an outbox record: "
        f"{writer.lane_records('outbox')}"
    )
    assert writer.lane_records("delivery") == [], (
        "continuing text produced a delivery record: "
        f"{writer.lane_records('delivery')}"
    )
    assert ports.deliveries == [], "continuing text consumed a fixture transport row"


def test_presented_continuing_text_is_local_only() -> None:
    """The presentation path returns UpdatePresented and writes no outbox/delivery."""
    frames = [{"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}]
    ports = RecordingPorts()
    ports.contribution = {"kind": "batch", "handle": "21", "calls": ["call:1"], "mid_text": "22"}
    writer = RecordingWriter()
    session, _ = build_session(ports, writer, provider_frames=frames)

    assert call(session, "generate", "turn:1", 1, 1, 1)["status"] == "ok"
    accepted = call(session, "accept", "turn:1", 1, 2, 1, "1")

    presented = call(session, "present_update", "turn:1", 1, 3, 1, accepted["mid_text"])
    assert presented == {"status": "ok", "presented": True}
    assert ports.presented == [("turn:1", "22")]
    assert writer.lane_records("outbox") == [] and writer.lane_records("delivery") == []
    assert session._reply_seq == 0, "a presentation must not bind a fixture reply slot"

    # Presented once: the continuing-text reference is consumed.
    again = call(session, "present_update", "turn:1", 1, 4, 1, accepted["mid_text"])
    assert again["status"] == "fault" and again["kind"] == "stale"


def test_outbox_fault_arms_before_acceptance_and_never_creates_delivery() -> None:
    script = "outbox_rejection"
    schedule = [{
        "incarnation": 1, "boundary": "delivery_pending", "occurrence": 1,
        "stimulus": script, "fault": "outbox_rejected", "site": "outbox_before_accept",
        "visit": 1,
    }]
    frames = [{"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}]
    ports, writer = RecordingPorts(), RecordingWriter()
    ports.contribution = {"kind": "answer", "text": "41"}
    session, gates = build_session(
        ports, writer, script=script, schedule=schedule, provider_frames=frames,
    )
    draft = call(session, "generate", "turn:1", 1, 1, 1)["draft"]
    text = call(session, "accept", "turn:1", 1, 2, 1, draft)["text"]
    result = call(session, "reply", "turn:1", 1, 3, 1, text, "terminal")
    assert result == {"status": "ok", "delivery_rejected": "local outbox rejected the reply"}
    assert session._reply_seq == 0
    assert not ports.replies and not ports.deliveries and not gates.hits
    assert writer.lane_records("delivery") == []
    outbox, = writer.lane_records("outbox")
    assert outbox[1:5] == (
        "rejected", None, {"binding": "binding:1", "reason": "outbox_rejected"}, "answer for 41",
    )


def test_abandoned_generation_never_publishes_a_late_handle() -> None:
    """A cancelled generation keeps its terminal but publishes no session handle."""
    ports = RecordingPorts()
    writer = RecordingWriter()
    session, _ = build_session(ports, writer)

    session.cancel_generation(2)
    terminal = call(session, "generate", "turn:1", 2, 1, 1)
    assert terminal["status"] == "fault"
    assert terminal["kind"] == "cancelled"
    assert terminal["extent"] == "not_applied"
    assert "handle" not in terminal
    assert ports.drafts == []

    # Abandoning the generation must still permit its mandatory close and checkpoint.
    receipt = _close(session, generation=2)
    assert (receipt["status"], receipt["memory"], receipt["checkpoint"]) == (
        "close", "closed", "saved"
    )


def test_evidence_lanes_are_written_once_per_observed_stage() -> None:
    """A provider observation needs the ordered request fields, and history needs admission."""
    ports = RecordingPorts()
    writer = RecordingWriter()
    frames = [
        {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": False},
        {"incarnation": 1, "request": 1, "frame": 2, "payload": {}, "last": True},
    ]
    session, _ = build_session(ports, writer, provider_frames=frames)

    opened = call(session, "open", "turn:1", 1, 1, "msg:1", "hello", "binding:1")
    assert opened["status"] == "ok"
    assert writer.lanes() == ["history"]

    generated = call(session, "generate", "turn:1", 1, 2, 1)
    assert generated["status"] == "ok", generated
    assert writer.lanes() == ["history", "provider"]
    body, prefix, tools, replay, route = writer.lane_records("provider")[0][1:6]
    assert body == ["bytes", "AAAA"]
    assert prefix == [] and tools == [] and replay == []
    assert route == {"cache": "off"}
