"""Developer test for the fixed-schema native edge session (pal_native_edge.py).

The shared corpus and evidence formats belong to their own modules, so this test uses
recording stand-ins for those two dependencies and for the production ports. The
session's own semantics - schema, identity, handle lifetime, fixture correlation, gate
and fault arming, local outbox versus remote delivery, and the two-stage close - are
exercised for real.
"""

from __future__ import annotations

import json
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

EDGE = Path(__file__).resolve().parents[3] / "experiments" / "native_core" / "edge"
sys.path.insert(0, str(EDGE))

import pal_native_edge as edge  # noqa: E402

CONFIG = {
    "script": "ordinary",
    "wire": "openai_completion",
    "corpus_file": "/nonexistent/slice.palcorpus",
    "corpus_sha256": "a" * 64,
    "recovery_root": "/nonexistent/root",
    "evidence_dir": "/nonexistent/evidence",
    "capacity": 8,
    "resume": False,
}


class FakeFixture:
    def __init__(self, streams):
        self.streams = {name: list(rows) for name, rows in streams.items()}
        self.closed = False

    def records(self, stream):
        return iter(self.streams.get(stream, []))

    def close(self):
        self.closed = True


class FakeWriter:
    def __init__(self):
        self.records = []
        self.finished = False
        self.aborted = ""
        self.restart_cut = 0
        self.fail = False

    def _record(self, lane, payload):
        if self.fail:
            raise RuntimeError("writer overflow")
        self.records.append((lane, payload))
        return (1, lane, len(self.records))

    def resident(self, fields, causes):
        return self._record("resident", (fields, causes))

    def history(self, subject, boundary, turns, causes):
        return self._record("history", (subject, boundary, turns, causes))

    def provider(self, subject, body, prefix, tools, replay, route, causes):
        return self._record("provider", (subject, body, prefix, tools, replay, route, causes))

    def tool(self, subject, stage, call_id, name, value, causes):
        return self._record("tool", (subject, stage, call_id, name, value, causes))

    def outbox(self, subject, stage, reply_id, binding, text, causes):
        return self._record("outbox", (subject, stage, reply_id, binding, text, causes))

    def delivery(self, subject, stage, reply_id, status, causes):
        return self._record("delivery", (subject, stage, reply_id, status, causes))

    def closure(self, subject, exit_kind, memory, point, fault, extent, fenced, causes):
        return self._record(
            "closure", (subject, exit_kind, memory, point, fault, extent, fenced, causes)
        )

    def seal_restart_cut(self):
        self.restart_cut += 1

    def finish(self):
        self.finished = True

    def abort(self) -> None:
        # The published writer abort takes no prose; the session keeps diagnostics.
        self.aborted = "aborted"

    def lanes(self):
        return [lane for lane, _ in self.records]


class FakePorts:
    def __init__(self):
        self.points = ["saved"]
        self.memory = "closed"
        self.reply_seq = 0
        self.results = []
        self.deliveries = []
        self.advice = "prepared"
        self.accepted = {"kind": "answer", "text": "9"}
        self.capability_name = "read_file"
        self.handle = 1
        self.close_raises = False
        self.calls: list[str] = []
        self.presented: list[tuple[str, str]] = []

    def restore(self):
        return False

    def configure_tools(self, rows):
        pass

    def shutdown(self):
        pass

    def checkpoint(self, reason):
        self.calls.append(f"checkpoint:{reason}")
        return self.points.pop(0) if self.points else "saved"

    def history_snapshot(self):
        return [{"turn_id": "turn:1"}]

    def begin_turn(self, turn, message_id, text, binding):
        pass

    def begin_background_turn(self, turn, reference):
        return False

    def append_interjections(self, turn, prefix):
        return len(prefix)

    def preflight(self):
        return self.advice

    def generate(self, turn, round_number, frames):
        self.handle += 1
        return {
            "handle": str(self.handle),
            "body": ["bytes", "AAAA"],
            "prefix": [{"kind": "message"}],
            "tools": [{"name": "read_file"}],
            "replay": {"round": round_number},
            "route": {"wire": "openai_completion"},
        }

    def accept(self, draft, turn, round_number):
        return dict(self.accepted)

    def abandon(self, draft):
        pass

    def present_update(self, turn, text):
        self.presented.append((turn, text))

    def capability(self, turn, call_id):
        return self.capability_name

    def tool_arguments(self, turn, call_id):
        return {}

    def record_result(self, turn, call_id, name, value, ok):
        self.results.append((call_id, ok))

    def seal_round(self, turn, round_number):
        return {"point": self.points.pop(0) if self.points else "saved"}

    def reply_payload(self, turn, text):
        return "binding:1", f"answer for {text}"

    def queue_reply(self, turn, text, kind):
        self.reply_seq += 1
        return f"outbox:{self.reply_seq}"

    def dispatch_delivery(self, reply_id, response):
        self.deliveries.append((reply_id, response))

    def close_turn(self, turn, exit_kind, reason):
        self.calls.append("close_turn")
        if self.close_raises:
            raise RuntimeError("settlement failed")
        return self.memory


class FakeGates:
    def __init__(self, allow=True):
        self.allow = allow
        self.arrivals = []

    def arrive(self, gate):
        self.arrivals.append(gate)
        return self.allow


def make_session(streams=None, gates=None, script="ordinary"):
    config = dict(CONFIG)
    config["script"] = script
    parsed = edge.parse_config(config)
    fixture = FakeFixture(streams or {})
    writer = FakeWriter()
    ports = FakePorts()
    session = edge.Session(
        config=parsed,
        fixtures=fixture,
        writer=writer,
        ports=ports,
        gates=gates or FakeGates(),
    )
    session._frame_cursor = fixture.records("provider_frames")
    session._tool_cursor = fixture.records("tool_responses")
    return session, ports, writer, fixture


def call(session, operation, *values):
    return json.loads(session.call_json(operation, json.dumps(list(values))))


class SchemaTest(unittest.TestCase):
    def test_config_is_validated_before_services(self):
        for key, bad in (
            ("script", "unknown"),
            ("wire", "unknown"),
            ("corpus_sha256", "A" * 64),
            ("capacity", 0),
        ):
            config = dict(CONFIG)
            config[key] = bad
            with self.assertRaises(edge.SessionFault):
                edge.parse_config(config)

    def test_operation_schema_is_closed(self):
        edge._validate_schema()
        self.assertEqual(set(edge.SCHEMA), {name for name in edge.SCHEMA})
        session, _, _, _ = make_session()
        result = call(session, "unknown_op", 1)
        self.assertEqual(result["status"], "fault")
        self.assertEqual(result["kind"], "schema")
        truncated = json.loads(session.call_json("open", json.dumps(["turn:1"])))
        self.assertEqual(truncated["kind"], "schema")

    def test_bad_identity_and_cancelled_generation_are_refused(self):
        session, ports, _, _ = make_session()
        bad = call(session, "preflight", "turn:1", 0, 1)
        self.assertEqual(bad["kind"], "stale")
        session.cancel_generation(3)
        cancelled = call(session, "preflight", "turn:1", 3, 1)
        self.assertEqual(cancelled["kind"], "cancelled")
        self.assertEqual(cancelled["extent"], "not_applied")

    def test_expired_handles_never_advance_l1(self):
        session, _, _, _ = make_session()
        result = call(session, "accept", "turn:1", 1, 1, 1, "404")
        self.assertEqual(result["kind"], "stale")
        invoked = call(session, "invoke", "turn:1", 1, 1, 1, "404", "call:1")
        self.assertEqual(invoked["kind"], "stale")
        replied = call(session, "reply", "turn:1", 1, 1, 1, "404", "terminal")
        self.assertEqual(replied["kind"], "stale")


class FlowTest(unittest.TestCase):
    def test_session_open_records_only_an_actual_restore(self):
        for restored in (False, True):
            with self.subTest(restored=restored):
                fixture = FakeFixture({})
                writer = FakeWriter()
                ports = FakePorts()
                ports.restore = lambda: restored
                modules = {
                    "pal_native_corpus": SimpleNamespace(open_fixture=lambda *args: fixture),
                    "pal_native_evidence": SimpleNamespace(open_writer=lambda *args, **kwargs: writer),
                    "pal_native_edge_ports": SimpleNamespace(ProductionPorts=lambda config: ports),
                }
                with patch.dict(sys.modules, modules):
                    edge.open_session(json.dumps(CONFIG), FakeGates())
                self.assertEqual(writer.lanes(), ["history"] if restored else [])
                if restored:
                    self.assertEqual(writer.records[0][1][1], "restore")

    def test_open_interject_and_round(self):
        session, ports, writer, _ = make_session()
        opened = call(session, "open", "turn:1", 1, 1, "msg:1", "hello", "binding:1")
        self.assertEqual(opened, {"status": "ok", "point": "saved"})
        merged = call(
            session,
            "interject",
            "turn:1",
            1,
            2,
            [{"message_id": "msg:2", "text": "and", "binding": "binding:1"}],
        )
        self.assertEqual(merged["acknowledged_prefix"], 1)
        empty = call(session, "interject", "turn:1", 1, 3, [])
        self.assertEqual(empty["kind"], "schema")
        self.assertIn("history", writer.lanes())

    def test_observations_only_link_predecessors_with_the_same_lease(self):
        for owner, epoch in (("turn:1", 1), ("turn:2", 1), ("turn:1", 2), (None, None)):
            with self.subTest(owner=owner, epoch=epoch):
                session, _, writer, _ = make_session({"provider_frames": [
                    {"incarnation": 1, "request": i, "frame": 1, "payload": {}, "last": True}
                    for i in (1, 2)
                ]})
                session.observe_resident(json.dumps(["turn:1", 1, None, "reserved", None, None, "chat"]))
                call(session, "open", "turn:1", 1, 1, "msg:1", "hello", "binding:1")
                call(session, "generate", "turn:1", 1, 2, 1)
                first = (1, "resident", 1)
                self.assertEqual(writer.records[1][1][-1], (first,))
                self.assertEqual(writer.records[2][1][-1], (first,))
                if owner is None:
                    for i in (1, 2):
                        session.observe_resident(json.dumps([None, None, None, "queued_user", None, None, str(i)]))
                        self.assertEqual(writer.records[-1][1][-1], ())
                    continue
                session.observe_resident(json.dumps([owner, epoch, 1, "point_saved", None, None, "saved"]))
                same = (owner, epoch) == ("turn:1", 1)
                self.assertEqual(writer.records[-1][1][-1], (first,) if same else ())
                session._history(owner, epoch, "round")
                call(session, "generate", owner, epoch, 3, 2)
                for n, lane, ordinal in ((4, "history", 2), (5, "provider", 3)):
                    self.assertEqual(writer.records[n][0], lane)
                    expected = [(1, "resident", 4)]
                    if same:
                        expected.append((1, lane, ordinal))
                    self.assertCountEqual(writer.records[n][1][-1], expected)

    def test_generate_requires_fixture_frames_and_records_provider_evidence(self):
        streams = {
            "provider_frames": [
                {"incarnation": 1, "request": 1, "frame": 1, "payload": {"a": 1}, "last": True}
            ]
        }
        session, _, writer, _ = make_session(streams)
        drafted = call(session, "generate", "turn:1", 1, 1, 1)
        self.assertEqual(drafted["status"], "ok")
        self.assertTrue(drafted["draft"].isdigit())
        provider = [r for r in writer.records if r[0] == "provider"]
        self.assertEqual(len(provider), 1)
        payload = provider[0][1]
        self.assertEqual(len(payload), 7)  # subject, body, prefix, tools, replay, route, causes

    def test_cancel_only_discards_the_matching_unaccepted_draft(self):
        session, ports, _, _ = make_session({"provider_frames": [
            {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}
        ]})
        with patch.object(ports, "abandon") as abandon:
            draft = call(session, "generate", "turn:1", 1, 1, 1)["draft"]
            session.cancel_generation(2)
            abandon.assert_not_called()
            session.cancel_generation(1)
            session.cancel_generation(1)
            abandon.assert_called_once_with(draft)
            self.assertEqual(call(session, "accept", "turn:1", 1, 2, 1, draft)["kind"], "cancelled")

    def test_missing_evidence_after_generate_preserves_submission(self):
        session, ports, _, _ = make_session({"provider_frames": [
            {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}
        ]})
        with patch.object(ports, "generate", return_value={"handle": "2"}), patch.object(ports, "abandon") as abandon:
            fault = call(session, "generate", "turn:1", 1, 1, 1)
            abandon.assert_called_once_with("2")
        self.assertEqual((fault["kind"], fault["extent"]), ("schema", "applied"))
        self.assertEqual(call(session, "accept", "turn:1", 1, 2, 1, "2")["kind"], "stale")

    def test_failed_draft_disposal_is_visible_and_fences_accept(self):
        session, ports, _, _ = make_session({"provider_frames": [
            {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}
        ]})
        draft = call(session, "generate", "turn:1", 1, 1, 1)["draft"]
        with patch.object(ports, "abandon", side_effect=RuntimeError("cleanup failed")):
            with self.assertRaisesRegex(RuntimeError, "cleanup failed"):
                session.cancel_generation(1)
        self.assertEqual(call(session, "accept", "turn:1", 1, 2, 1, draft)["kind"], "cancelled")

    def test_accept_requires_draft_and_preserves_crossed_boundary(self):
        session, ports, _, _ = make_session()
        session._register("3", 1, "terminal")
        with patch.object(ports, "accept") as accept:
            self.assertEqual(call(session, "accept", "turn:1", 1, 2, 1, "3")["kind"], "stale")
            accept.assert_not_called()
        session._register("4", 1, "draft")
        ports.accepted = {"kind": "batch", "calls": []}
        fault = call(session, "accept", "turn:1", 1, 2, 1, "4")
        self.assertEqual((fault["kind"], fault["extent"]), ("schema", "applied"))

    def test_provider_frame_ordinal_must_match_the_actual_send(self):
        streams = {
            "provider_frames": [
                {"incarnation": 1, "request": 2, "frame": 1, "payload": {}, "last": True}
            ]
        }
        session, _, _, _ = make_session(streams)
        missing = call(session, "generate", "turn:1", 1, 1, 1)
        self.assertEqual(missing["kind"], "schema")

    def test_tool_response_correlation_is_exact(self):
        streams = {
            "provider_frames": [
                {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}
            ],
            "tool_responses": [
                {"incarnation": 1, "call_id": "call:9", "outcome": "return", "value": {"ok": 1}}
            ],
        }
        session, ports, writer, _ = make_session(streams)
        ports.accepted = {"kind": "batch", "handle": "100", "calls": ["call:1"], "mid_text": None}
        drafted = call(session, "generate", "turn:1", 1, 1, 1)
        accepted = call(session, "accept", "turn:1", 1, 1, 1, drafted["draft"])
        self.assertEqual(accepted["kind"], "batch")
        self.assertEqual(accepted["calls"], ["call:1"])
        invoked = call(session, "invoke", "turn:1", 1, 1, 1, "100", "call:1")
        self.assertEqual(invoked["kind"], "schema")
        self.assertEqual(ports.results, [])

    def test_definite_tool_error_is_a_real_paired_result(self):
        streams = {
            "provider_frames": [
                {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}
            ],
            "tool_responses": [
                {
                    "incarnation": 1,
                    "call_id": "call:1",
                    "outcome": "error",
                    "error_code": "denied",
                    "message": "not allowed",
                }
            ],
        }
        session, ports, writer, _ = make_session(streams)
        ports.accepted = {"kind": "batch", "handle": "100", "calls": ["call:1"], "mid_text": None}
        drafted = call(session, "generate", "turn:1", 1, 1, 1)
        call(session, "accept", "turn:1", 1, 1, 1, drafted["draft"])
        result = call(session, "invoke", "turn:1", 1, 1, 1, "100", "call:1")
        self.assertEqual(result["status"], "ok")
        self.assertFalse(result["tool_ok"])
        self.assertEqual(ports.results, [("call:1", False)])
        self.assertIn("tool", writer.lanes())

    def test_reply_and_close_causes_span_rounds_only_within_the_same_turn_and_generation(self):
        for turn, generation in (("turn:1", 1), ("turn:2", 1), ("turn:1", 2), ("turn:2", 2)):
            with self.subTest(turn=turn, generation=generation):
                session, ports, writer, _ = make_session({
                    "provider_frames": [
                        {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}
                    ],
                    "tool_responses": [
                        {"incarnation": 1, "call_id": "call:1", "outcome": "return", "value": {}}
                    ],
                })
                ports.accepted = {"kind": "batch", "handle": "100", "calls": ["call:1"], "mid_text": None}
                drafted = call(session, "generate", "turn:1", 1, 1, 1)
                call(session, "accept", "turn:1", 1, 2, 1, drafted["draft"])
                issued = call(session, "invoke", "turn:1", 1, 3, 1, "100", "call:1")
                self.assertTrue(issued["tool_ok"])
                session.observe_resident(json.dumps(["turn:1", 1, 1, "result_recorded", "invoke", 3, ["call:1", True]]))
                session._register("300", generation)
                self.assertEqual(call(session, "reply", turn, generation, 4, 2, "300", "terminal")["status"], "ok")
                call(session, "close_turn", turn, generation, 5, "completed", "done")
                causes = {lane: payload[-1] for lane, payload in writer.records}
                same = (turn, generation) == ("turn:1", 1)
                self.assertEqual(causes["outbox"], ((1, "provider", 1), (1, "tool", 3)) if same else ())
                self.assertEqual(causes["delivery"], ((1, "outbox", 5),))
                expected = {(1, "outbox", 5), (1, "delivery", 6)}
                if same:
                    expected.update({(1, "resident", 4), (1, "tool", 3)})
                self.assertCountEqual(causes["closure"], expected)

    def test_revoked_capability_never_runs_the_body(self):
        streams = {
            "provider_frames": [
                {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}
            ],
            "tool_responses": [
                {"incarnation": 1, "call_id": "call:1", "outcome": "return", "value": {}}
            ],
        }
        session, ports, writer, _ = make_session(streams)
        ports.accepted = {"kind": "batch", "handle": "100", "calls": ["call:1"], "mid_text": None}
        ports.capability_name = ""
        drafted = call(session, "generate", "turn:1", 1, 1, 1)
        call(session, "accept", "turn:1", 1, 1, 1, drafted["draft"])
        revoked = call(session, "invoke", "turn:1", 1, 1, 1, "100", "call:1")
        self.assertEqual(revoked["kind"], "revoked")
        self.assertEqual(revoked["extent"], "not_applied")
        self.assertEqual(ports.results, [])

    def test_continuing_text_is_presented_once_and_is_not_an_answer(self):
        streams = {
            "provider_frames": [
                {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}
            ]
        }
        session, ports, writer, _ = make_session(streams)
        ports.accepted = {
            "kind": "batch",
            "handle": "100",
            "calls": ["call:1"],
            "mid_text": "200",
        }
        drafted = call(session, "generate", "turn:1", 1, 1, 1)
        accepted = call(session, "accept", "turn:1", 1, 2, 1, drafted["draft"])
        self.assertEqual(accepted["mid_text"], "200")

        presented = call(session, "present_update", "turn:1", 1, 3, 1, accepted["mid_text"])
        self.assertEqual(presented, {"status": "ok", "presented": True})
        self.assertEqual(ports.presented, [("turn:1", "200")])

        # Presented once: the reference is consumed and never re-presented.
        again = call(session, "present_update", "turn:1", 1, 4, 1, accepted["mid_text"])
        self.assertEqual(again["kind"], "stale")
        # Continuing text is not a terminal answer reference.
        wrong_kind = call(session, "reply", "turn:1", 1, 5, 1, accepted["mid_text"], "terminal")
        self.assertEqual(wrong_kind["kind"], "stale")

        # A non-terminal reply attempt writes no outbox/delivery record and takes no
        # fixture reply slot, so a later terminal reply still binds reply:1.
        refused = call(session, "reply", "turn:1", 1, 6, 1, accepted["batch"], "mid_text")
        self.assertEqual(refused["kind"], "stale")
        self.assertEqual([lane for lane in writer.lanes() if lane in ("outbox", "delivery")], [])
        self.assertEqual(session._reply_seq, 0)
        session._register("300", 1, "terminal")
        terminal = call(session, "reply", "turn:1", 1, 7, 1, "300", "terminal")
        self.assertEqual(terminal["status"], "ok")
        self.assertIn("outbox", writer.lanes())

    def test_local_acceptance_is_not_remote_delivery(self):
        streams = {
            "transport_responses": [
                {
                    "incarnation": 1,
                    "reply_id": "reply:1",
                    "outcome": "failed",
                    "diagnostic": "socket closed",
                }
            ]
        }
        session, ports, writer, _ = make_session(streams)
        accepted_text = "1"
        session._register(accepted_text, 1)
        result = call(session, "reply", "turn:1", 1, 1, 1, accepted_text, "terminal")
        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["reply_id"], "outbox:1")
        stages = [r[1][1] for r in writer.records if r[0] == "outbox"]
        self.assertEqual(stages, ["accepted"])
        self.assertEqual(ports.deliveries[0][1]["stage"], "failed")


class GateAndFaultTest(unittest.TestCase):
    def test_scheduled_gate_stimulus_must_match_the_selected_replay(self):
        streams = {
            "schedule": [
                {
                    "incarnation": 1,
                    "boundary": "model_stream_open",
                    "occurrence": 1,
                    "stimulus": "restart",
                    "fault": None,
                }
            ]
        }
        session, _, _, _ = make_session(streams, script="ordinary")
        refused = call(session, "generate", "turn:1", 1, 1, 1)
        self.assertEqual(refused["kind"], "schema")

    def test_gate_release_and_stop_are_observed(self):
        streams = {
            "schedule": [
                {
                    "incarnation": 1,
                    "boundary": "model_stream_open",
                    "occurrence": 1,
                    "stimulus": "ordinary",
                    "fault": None,
                }
            ],
            "provider_frames": [
                {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}
            ],
        }
        gates = FakeGates()
        session, _, _, _ = make_session(streams, gates=gates)
        opened = call(session, "generate", "turn:1", 1, 1, 1)
        self.assertEqual(opened["status"], "ok")
        self.assertEqual(gates.arrivals, ["model_stream_open"])

    def test_stopped_gate_aborts_the_operation(self):
        streams = {
            "schedule": [
                {
                    "incarnation": 1,
                    "boundary": "model_stream_open",
                    "occurrence": 1,
                    "stimulus": "ordinary",
                    "fault": None,
                }
            ]
        }
        session, _, _, _ = make_session(streams, gates=FakeGates(allow=False))
        with self.assertRaises(edge.SessionStop):
            session.call_json(
                "generate", json.dumps(["turn:1", 1, 1, 1])
            )

    def test_armed_fault_fires_once_at_its_site(self):
        streams = {
            "schedule": [
                {
                    "incarnation": 1,
                    "boundary": "first_tool_in_flight",
                    "occurrence": 1,
                    "stimulus": "revoked_tool",
                    "fault": "revoked",
                    "site": "authority_check",
                    "visit": 1,
                }
            ],
            "provider_frames": [
                {"incarnation": 1, "request": 1, "frame": 1, "payload": {}, "last": True}
            ],
            "tool_responses": [
                {"incarnation": 1, "call_id": "call:1", "outcome": "return", "value": {}},
                {"incarnation": 1, "call_id": "call:2", "outcome": "return", "value": {}},
            ],
        }
        session, ports, _, _ = make_session(streams, script="revoked_tool")
        ports.accepted = {
            "kind": "batch",
            "handle": "100",
            "calls": ["call:1", "call:2"],
            "mid_text": None,
        }
        drafted = call(session, "generate", "turn:1", 1, 1, 1)
        call(session, "accept", "turn:1", 1, 1, 1, drafted["draft"])
        first = call(session, "invoke", "turn:1", 1, 1, 1, "100", "call:1")
        # The accepted call has a paired domain refusal, not a lost Invoke receipt.
        self.assertEqual(first, {"status": "ok", "call_id": "call:1", "tool_ok": False})
        retried = call(session, "invoke", "turn:1", 1, 1, 2, "100", "call:1")
        self.assertEqual(retried["kind"], "stale")
        second = call(session, "invoke", "turn:1", 1, 1, 3, "100", "call:2")
        self.assertEqual(second, {"status": "ok", "call_id": "call:2", "tool_ok": True})
        self.assertEqual(ports.results, [("call:1", False), ("call:2", True)])
        self.assertEqual(set(session._tool_index), {"call:1"})


class CloseTest(unittest.TestCase):
    def test_close_history_requires_observed_memory_settlement(self):
        for memory, point in (("closed", "saved"), ("closed", "degraded"),
                              ("closed", "unconfirmed"), ("pending", "saved"),
                              ("unconfirmed", "saved")):
            with self.subTest(memory=memory, point=point):
                session, ports, writer, _ = make_session()
                ports.memory = memory
                ports.points = [point]
                receipt = call(session, "close_turn", "turn:1", 1, 2, "completed", "done")
                self.assertEqual(receipt["memory"], memory)
                history = [record for lane, record in writer.records if lane == "history"]
                if memory == "closed":
                    self.assertEqual(len(history), 1)
                    self.assertEqual(history[0][:3], (("turn:1", 1, None), "close", [{"turn_id": "turn:1"}]))
                    self.assertEqual(writer.lanes(), ["history", "closure"])
                else:
                    self.assertEqual(history, [])
                    self.assertEqual(writer.lanes(), ["closure"])

    def test_close_reports_both_stages_independently(self):
        session, ports, writer, _ = make_session()
        ports.memory = "pending"
        receipt = call(session, "close_turn", "turn:1", 1, 2, "interrupted", "stop")
        self.assertEqual(receipt["memory"], "pending")
        # A skipped save on a failed close is not_attempted, never degraded.
        self.assertEqual(receipt["checkpoint"], "not_attempted")
        closure = [r[1] for r in writer.records if r[0] == "closure"][0]
        self.assertEqual(closure[1], "interrupted")
        self.assertEqual(closure[2], "pending")
        self.assertEqual(closure[3], "not_attempted")

    def test_clean_close_saves_a_point(self):
        session, ports, _, _ = make_session()
        ports.points = ["saved"]
        receipt = call(session, "close_turn", "turn:1", 1, 2, "completed", "done")
        self.assertEqual(receipt["memory"], "closed")
        self.assertEqual(receipt["checkpoint"], "saved")

    def test_unobserved_close_checkpoint_is_unconfirmed_with_diagnostic(self):
        session, ports, _, _ = make_session()
        ports.points = ["unconfirmed"]
        receipt = call(session, "close_turn", "turn:1", 1, 2, "completed", "done")
        self.assertEqual(receipt["memory"], "closed")
        self.assertEqual(receipt["checkpoint"], "unconfirmed")
        self.assertEqual(receipt["diagnostic"]["kind"], "transport")

    def test_failed_settlement_reports_a_skipped_save(self):
        session, ports, writer, _ = make_session()
        ports.close_raises = True
        receipt = call(session, "close_turn", "turn:1", 1, 2, "completed", "done")
        # The settlement is unobserved, but no save was attempted at all.
        self.assertEqual((receipt["memory"], receipt["checkpoint"]), ("unconfirmed", "not_attempted"))
        self.assertNotIn("checkpoint:close_turn", ports.calls)
        closure = [r[1] for r in writer.records if r[0] == "closure"][0]
        self.assertEqual((closure[2], closure[3], closure[5]),
                         ("unconfirmed", "not_attempted", "uncertain"))

    def test_armed_memory_close_fault_is_never_a_false_success(self):
        streams = {
            "schedule": [
                {
                    "incarnation": 1,
                    "boundary": "accepted_round_saved",
                    "occurrence": 1,
                    "stimulus": "transport_loss",
                    "fault": "closure_pending",
                    "site": "memory_close",
                    "visit": 1,
                }
            ]
        }
        session, _ports, writer, _ = make_session(streams, script="transport_loss")
        call(session, "seal_round", "turn:1", 1, 1, 1)
        receipt = call(session, "close_turn", "turn:1", 1, 2, "completed", "done")
        # A known-unclosed close, not a confirmed close.
        self.assertEqual(receipt["memory"], "pending")
        self.assertEqual(receipt["checkpoint"], "not_attempted")
        self.assertEqual(receipt["diagnostic"]["kind"], "closure_pending")
        closure = [r[1] for r in writer.records if r[0] == "closure"][0]
        self.assertEqual((closure[4], closure[5]), ("closure_pending", "not_applied"))

    def test_writer_failure_cannot_finalize_evidence(self):
        session, _, writer, _ = make_session()
        writer.fail = True
        call(session, "open", "turn:1", 1, 1, "msg:1", "hello", "binding:1")
        with self.assertRaises(edge.SessionFault):
            session.finish()
        self.assertTrue(writer.aborted)
        self.assertFalse(writer.finished)


if __name__ == "__main__":
    unittest.main()
