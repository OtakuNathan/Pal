"""End-to-end reference session over the real production resident.

The fixture view and evidence writer are focused test adapters: the corpus and
evidence modules own those formats in production. Everything between them —
``PalCore``, the turn executor, execution runtime, memory, prompt/codec pipeline
and checkpoint store — is the real production code.
"""
from __future__ import annotations

import hashlib
import sys
from pathlib import Path

REFERENCE_DIR = Path(__file__).resolve().parents[3] / "experiments" / "native_core" / "reference"
if str(REFERENCE_DIR) not in sys.path:
    sys.path.insert(0, str(REFERENCE_DIR))

from reference_arguments import parse_arguments  # noqa: E402
from reference_evidence import EvidenceSession  # noqa: E402
from reference_fixture import FixtureStreams  # noqa: E402
from reference_resident import ReferenceSession  # noqa: E402

TOOL_DESCRIPTION = (
    "Purpose: read one offline fixture value\n"
    "Use when: the verified offline fixture schedules this call\n"
    "Do not use when: outside the isolated reference replay\n"
    "Execution semantics: effect_kind=external_read; idempotency=non_idempotent; "
    "retry_policy=never_automatic; "
)
TOOL_SCHEMA = {"properties": {"path": {"type": "string"}}, "required": ["path"], "type": "object"}


class _View:
    def __init__(self, streams: dict[str, list[dict]]) -> None:
        self._streams = streams

    def records(self, stream: str):
        return iter(self._streams[stream])

    def close(self) -> None:
        pass


class _Recorder:
    def __init__(self) -> None:
        self.calls: list[tuple[str, tuple]] = []
        self.providers: list[tuple] = []

    def _add(self, lane: str, *payload) -> tuple:
        self.calls.append((lane, payload))
        return (1, lane, len(self.calls))

    def resident(self, fields, causes):
        return self._add("resident", fields)

    def history(self, subject, boundary, turns, causes):
        return self._add("history", subject, boundary, turns)

    def provider(self, subject, body, prefix, tools, replay, route, causes):
        self.providers.append((body, prefix, tools, replay, route))
        return self._add("provider", subject, body, prefix, tools, replay, route)

    def tool(self, subject, stage, call_id, name, value, causes):
        return self._add("tool", subject, stage, call_id, name, value)

    def outbox(self, subject, stage, reply_id, binding, text, causes):
        return self._add("outbox", subject, stage, reply_id, binding, text)

    def delivery(self, subject, stage, reply_id, status, causes):
        return self._add("delivery", subject, stage, reply_id, status)

    def closure(self, subject, exit_kind, memory, point, fault, extent, fenced, causes):
        return self._add("closure", subject, exit_kind, memory, point, fault, extent, fenced)

    def seal_restart_cut(self):
        self.calls.append(("seal", ()))

    def finish(self):
        self.calls.append(("finish", ()))

    def abort(self):
        self.calls.append(("abort", ()))


def _frame(request: int, payload: dict) -> dict:
    return {"incarnation": 1, "request": request, "frame": 1, "last": True, "payload": payload}


def _tool_call_frame() -> dict:
    return _frame(
        1,
        {
            "id": "gen-1",
            "model": "reference-offline-model",
            "choices": [
                {
                    "message": {
                        "role": "assistant",
                        "content": None,
                        "tool_calls": [
                            {
                                "id": "call-1",
                                "type": "function",
                                "function": {"name": "read_fixture", "arguments": "{\"path\": \"a.txt\"}"},
                            }
                        ],
                    },
                    "finish_reason": "tool_calls",
                }
            ],
            "usage": {"prompt_tokens": 5, "completion_tokens": 2},
        },
    )


def _reply_frame() -> dict:
    return _frame(
        2,
        {
            "id": "gen-2",
            "model": "reference-offline-model",
            "choices": [{"message": {"role": "assistant", "content": "fixture read"}, "finish_reason": "stop"}],
            "usage": {"prompt_tokens": 8, "completion_tokens": 3},
        },
    )


def _arguments(tmp_path: Path, script: str = "ordinary") -> tuple:
    package = tmp_path / "corpus.bin"
    package.write_bytes(b"fixture package")
    digest = hashlib.sha256(package.read_bytes()).hexdigest()
    return parse_arguments(
        [
            script,
            "openai_completion",
            str(package),
            digest,
            str(tmp_path / "recovery"),
            str(tmp_path / "evidence"),
            "4",
        ]
    )


def _records(*, schedule=None) -> dict[str, list[dict]]:
    return {
        "ingress": [{"message_id": "turn-1", "text": "inspect the fixture", "binding": "offline://primary"}],
        "tool_schemas": [
            {"name": "read_fixture", "description": TOOL_DESCRIPTION, "input_schema": TOOL_SCHEMA}
        ],
        "provider_frames": [_tool_call_frame(), _reply_frame()],
        "tool_responses": [
            {"incarnation": 1, "call_id": "call-1", "outcome": "return", "value": {"content": "file bytes"}}
        ],
        "transport_responses": [{"incarnation": 1, "reply_id": "reply:1", "outcome": "delivered"}],
        "schedule": schedule or [],
    }


def _session(tmp_path: Path, streams: dict[str, list[dict]], *, script: str = "ordinary") -> tuple:
    arguments = _arguments(tmp_path, script)
    recorder = _Recorder()
    session = ReferenceSession(
        arguments,
        FixtureStreams(_View(streams), script=script, wire="openai_completion"),
        EvidenceSession(recorder),
        incarnation=1,
        resume=False,
    )
    return session, recorder


def _lanes(recorder: _Recorder) -> list[str]:
    return [lane for lane, _payload in recorder.calls]


def test_import_does_not_select_a_reference_from_the_environment(tmp_path):
    import os
    import subprocess

    code = """
from reference_resident import LEGACY_REVISION, PalCore
assert LEGACY_REVISION is None
assert PalCore.__module__ == "tests.legacy_host.runtime"
"""
    env = dict(os.environ, PAL_NATIVE_SINK_REFERENCE_ROOT=str(tmp_path / "not-a-checkout"),
               PYTHONPATH=os.pathsep.join((str(REFERENCE_DIR), str(REFERENCE_DIR.parents[2] / "src"))))
    subprocess.run([sys.executable, "-c", code], cwd=tmp_path, env=env, check=True, timeout=30)


def test_ordinary_replay_records_real_boundaries_in_order(tmp_path: Path) -> None:
    session, recorder = _session(tmp_path, _records())
    assert session.run() == 0

    lanes = _lanes(recorder)
    assert "finish" in lanes
    tool_stages = [call[1] for lane, call in recorder.calls if lane == "tool"]
    assert tool_stages.index("issue") < tool_stages.index("result")
    assert lanes.index("outbox") < lanes.index("delivery")
    assert lanes.count("provider") == 2

    tool_issue = [call for lane, call in recorder.calls if lane == "tool" and call[1] == "issue"]
    assert tool_issue[0][2:] == ("call-1", "read_fixture", {"path": "a.txt"})
    delivery = [call for lane, call in recorder.calls if lane == "delivery"][0]
    assert delivery[1] == "delivered"

    turns = session._memory.l1_store.turns.turns
    assert len(turns) == 1
    from pal.shared.tool_protocol import ToolResultIR

    results = [
        part
        for message in turns[0].messages
        for part in message.parts
        if isinstance(part, ToolResultIR)
    ]
    assert results and results[0].ok is True and results[0].call_id == "call-1"
    assert session._point_status == "saved"
    session.shutdown()


def test_revoked_tool_is_refused_at_authority_and_body_is_not_consumed(tmp_path: Path) -> None:
    schedule = [
        {
            "incarnation": 1,
            "boundary": "first_tool_in_flight",
            "occurrence": 1,
            "stimulus": "revoked_tool",
            "fault": "revoked",
            "site": "authority_check",
            "visit": 1,
        }
    ]
    records = _records(schedule=schedule)
    records["tool_responses"] = []
    session, recorder = _session(tmp_path, records, script="revoked_tool")
    assert session.run() == 0
    fault = [call for lane, call in recorder.calls if lane == "tool" and call[1] == "fault"]
    assert fault and fault[0][2] == "call-1"
    assert fault[0][-1]["stage"] == "authority_check"
    session.shutdown()


def _frame_once(request: int, text: str) -> dict:
    return {
        "incarnation": 1,
        "request": request,
        "frame": 1,
        "last": True,
        "payload": {
            "id": f"gen-{request}",
            "model": "reference-offline-model",
            "choices": [{"message": {"role": "assistant", "content": text}, "finish_reason": "stop"}],
            "usage": {"prompt_tokens": 4, "completion_tokens": 2},
        },
    }


def _stages(recorder: "_Recorder", lane: str) -> list[str]:
    return [call[1] for name, call in recorder.calls if name == lane]


def test_two_ingress_turns_replay_two_accepted_replies(tmp_path: Path) -> None:
    records = _records()
    records["ingress"] = [
        {"message_id": "turn-1", "text": "first", "binding": "offline://primary"},
        {"message_id": "turn-2", "text": "second", "binding": "offline://primary"},
    ]
    records["provider_frames"] = [_frame_once(1, "first answer"), _frame_once(2, "second answer")]
    records["transport_responses"] = [
        {"incarnation": 1, "reply_id": "reply:1", "outcome": "delivered"},
        {"incarnation": 1, "reply_id": "reply:2", "outcome": "delivered"},
    ]
    records["tool_responses"] = []
    records["tool_schemas"] = []
    session, recorder = _session(tmp_path, records, script="ordinary")
    assert session.run() == 0
    assert _stages(recorder, "outbox") == ["accepted", "accepted"]
    assert _stages(recorder, "delivery") == ["delivered", "delivered"]
    assert len(recorder.providers) == 2


def test_continuing_text_records_present_update_only(tmp_path: Path) -> None:
    from types import SimpleNamespace

    session, recorder = _session(tmp_path, _records())
    session._turn = SimpleNamespace(
        turn_id="turn-1", round=0, effects=0, lease=None, pending_effects={}
    )
    session.on_present_update(None)
    resident = [call[0] for name, call in recorder.calls if name == "resident"]
    assert [record[3] for record in resident] == ["effect_submitted", "effect_completed"]
    assert [record[4] for record in resident] == ["present_update", "present_update"]
    assert [record[5:] for record in resident] == [[1, "queued"], [1, "ok"]]
    assert _stages(recorder, "outbox") == []
    assert _stages(recorder, "delivery") == []


class _ScopeSession:
    incarnation = 1

    def __init__(self, secondary: bool) -> None:
        self.secondary = secondary
        self.presented = 0
        self.accepted = 0

    def is_secondary_scope(self, binding) -> bool:
        return self.secondary

    def on_present_update(self, binding) -> None:
        self.presented += 1

    def on_delivery_pending(self) -> None:
        raise AssertionError("a presentation must not reach delivery pending")

    def next_reply_receipt(self) -> str:
        self.accepted += 1
        return "receipt"

    def bind_accepted_reply(self, incarnation, receipt) -> str:
        return "reply:1"

    def on_outbox_accepted(self, receipt, text) -> None:
        raise AssertionError("a presentation must not accept an outbox reply")


def test_secondary_scope_acknowledgement_presents_without_a_reply_slot() -> None:
    from reference_endpoints import OfflineDeliveryEndpoint

    class _Message:
        text = "Message added to the active conversation."

    session = _ScopeSession(secondary=True)
    endpoint = OfflineDeliveryEndpoint(None, session)
    assert endpoint.queue_reply(object(), _Message()) is None
    assert session.presented == 1
    assert session.accepted == 0


def test_restart_marker_publication_is_after_signal_handlers_are_armed(monkeypatch, tmp_path):
    import signal
    from types import SimpleNamespace
    import reference_resident

    handlers = {signal.SIGTERM: signal.SIG_DFL, signal.SIGINT: signal.SIG_DFL}

    def install(number, handler):
        previous = handlers[number]
        handlers[number] = handler
        return previous

    notified = []
    def publish(directory, digest):
        assert directory == tmp_path and digest == "d" * 64
        assert callable(handlers[signal.SIGTERM]) and callable(handlers[signal.SIGINT])
        # Mimic a supervisor that sends the signal at the publication boundary,
        # even before the child reaches Event.wait().
        handlers[signal.SIGTERM](signal.SIGTERM, None)
        notified.append(True)

    monkeypatch.setattr(reference_resident.signal, "signal", install)
    monkeypatch.setattr(reference_resident, "publish_restart_ready", publish)
    session = object.__new__(ReferenceSession)
    session._arguments = SimpleNamespace(evidence_dir=tmp_path, sha256="d" * 64)
    session._restart_cut_done = False
    session._publish_restart_and_wait()
    assert notified == [True] and session._restart_cut_done
    assert handlers == {signal.SIGTERM: signal.SIG_DFL, signal.SIGINT: signal.SIG_DFL}
