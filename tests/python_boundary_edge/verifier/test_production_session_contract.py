"""Verifier checks against the real production surface of the native effect port.

These cases use the module's published entry points only: the verified fixture package
owned by python_boundary_corpus, the shared evidence writer owned by
python_boundary_evidence, and the production composition in
pal_native_edge_ports.ProductionPorts (real MemoryService L1, encrypted
journal/checkpoint stores, channel outbox). No double stands in for an owner here.

Expected behaviour comes from the frozen contracts:

* ``python_edge.hpp``: "Compose only narrow production Python ports: Prompt IR,
  compiler/preflight, projection prepare/accept/abandon, post-hook codec result and
  native replay; MemoryService + ResidentHistory and its encrypted checkpoint/journal;
  Execution dispatch/published-capability check at use; opening TurnDeliveryBinding and
  ChannelRuntime.queue_reply." and "Evidence includes canonical requests, ordered
  schemas/replay/prefix and cache-routing inputs before I/O".
* ``effects.hpp``: Preflight yields Prepared|NeedsCompaction, Generate yields a
  DraftRef, Accept yields Batch|Answer, Invoke yields RecordedResult, Reply yields an
  outbox receipt whose kind is local acceptance, not delivery.
* ``pal_native_evidence.pyi``: "A bad field/link, capture loss or I/O error makes
  completion impossible; abort and preserve diagnostics." The writer's declared
  ``abort(self) -> None`` is the only abort entry point.
"""

from __future__ import annotations

import hashlib
import json
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[3]
EDGE_DIR = ROOT / "experiments" / "native_core" / "edge"
CORPUS_DIR = ROOT / "experiments" / "native_core" / "corpus"
EVIDENCE_DIR = ROOT / "experiments" / "native_core" / "evidence"
PACKAGES = CORPUS_DIR / "packages"
for _path in (EDGE_DIR, CORPUS_DIR, EVIDENCE_DIR):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

pytest.importorskip("pal.memory.service", reason="the pinned Pal production tree is absent")

import pal_native_edge as edge  # noqa: E402
import pal_native_evidence  # noqa: E402


class WriterSpy:
    """Delegates to the shared writer and records the lanes and lifecycle calls.

    ``abort``/``finish`` are declared with their published signatures, so a caller that
    passes prose to ``abort`` fails here exactly as it fails against the real writer.
    """

    def __init__(self, inner) -> None:
        self.inner = inner
        self.lanes: list[str] = []
        self.provider_calls: list[tuple] = []
        self.aborted = 0
        self.finished = 0

    def provider(self, *args, **kwargs):
        self.lanes.append("provider")
        self.provider_calls.append(args)
        return self.inner.provider(*args, **kwargs)

    def outbox(self, *args, **kwargs):
        self.lanes.append("outbox")
        return self.inner.outbox(*args, **kwargs)

    def delivery(self, *args, **kwargs):
        self.lanes.append("delivery")
        return self.inner.delivery(*args, **kwargs)

    def abort(self) -> None:
        self.aborted += 1
        return self.inner.abort()

    def finish(self) -> None:
        self.finished += 1
        return self.inner.finish()

    def __getattr__(self, name):
        return getattr(self.inner, name)


def ordinary_package() -> tuple[Path, str]:
    matches = sorted(PACKAGES.glob("ordinary.openai_completion.*.palcorpus"))
    assert len(matches) == 1, f"expected one authored ordinary/openai package, found {matches}"
    file = matches[0]
    return file, hashlib.sha256(file.read_bytes()).hexdigest()


class ReleasingGates:
    def __init__(self, release: bool = True) -> None:
        self.release = release
        self.hits: list[str] = []

    def arrive(self, gate: str) -> bool:
        self.hits.append(gate)
        return self.release


@pytest.fixture()
def live(tmp_path, monkeypatch):
    """A real session over the real fixture, writer and production ports."""
    file, digest = ordinary_package()
    root = tmp_path / "root"
    root.mkdir()
    config = {
        "script": "ordinary",
        "wire": "openai_completion",
        "corpus_file": str(file),
        "corpus_sha256": digest,
        "recovery_root": str(root),
        "evidence_dir": str(tmp_path / "evidence"),
        "capacity": 8,
        "resume": False,
    }
    spies: list[WriterSpy] = []
    real_open_writer = pal_native_evidence.open_writer

    def open_writer(*args, **kwargs):
        spy = WriterSpy(real_open_writer(*args, **kwargs))
        spies.append(spy)
        return spy

    monkeypatch.setattr(pal_native_evidence, "open_writer", open_writer)
    gates = ReleasingGates()
    session = edge.open_session(json.dumps(config), gates)
    yield session, gates, spies

    def teardown() -> None:
        try:
            session.shutdown()
        except Exception:  # noqa: BLE001 - teardown diagnostics are not the assertion
            pass

    teardown()


def call(session, operation: str, *fields) -> dict:
    return json.loads(session.call_json(operation, json.dumps(list(fields))))


OPEN_FIELDS = ("turn:1", 1, 1, "msg:1",
               "Please read the alpha and beta notes and summarize them.", "binding:1")


def test_preflight_returns_a_typed_advice_for_the_ordinary_fixture(live) -> None:
    session, _gates, _spies = live
    opened = call(session, "open", *OPEN_FIELDS)
    assert opened == {"status": "ok", "point": "saved"}

    advice = call(session, "preflight", "turn:1", 1, 2)
    assert advice["status"] == "ok", (
        "preflight is a required production port (compiler/preflight advice); the edge "
        f"reported {advice.get('kind')!r}: {advice.get('diagnostic')!r}"
    )
    assert advice["advice"] in ("prepared", "needs_compaction")


def test_generate_and_accept_publish_the_ordinary_round(live) -> None:
    session, _gates, spies = live
    assert call(session, "open", *OPEN_FIELDS) == {"status": "ok", "point": "saved"}

    generated = call(session, "generate", "turn:1", 1, 3, 1)
    assert generated["status"] == "ok", (
        "generate is a required production port (Prompt IR, projection prepare, codec "
        f"encode with provider evidence); the edge reported {generated.get('kind')!r}: "
        f"{generated.get('diagnostic')!r}"
    )
    draft = generated["draft"]
    assert draft.isdigit() and int(draft) > 0
    assert spies and spies[0].lanes.count("provider") == 1, (
        "the canonical request, ordered schemas/replay/prefix and cache-routing inputs "
        "must be observed before I/O"
    )

    accepted = call(session, "accept", "turn:1", 1, 4, 1, draft)
    assert accepted["status"] == "ok"
    if accepted["kind"] == "batch":
        assert accepted["calls"] == ["call_1", "call_2"]
        for index, call_id in enumerate(accepted["calls"], start=1):
            invoked = call(session, "invoke", "turn:1", 1, 10 + index, 1, accepted["batch"],
                           call_id)
            assert invoked == {"status": "ok", "call_id": call_id, "tool_ok": True}
        sealed = call(session, "seal_round", "turn:1", 1, 20, 1)
        assert sealed["status"] == "ok"
    else:
        assert accepted["kind"] == "answer"
        assert accepted["text"].isdigit()

    if accepted["kind"] == "batch":
        # Continuing text goes through the local presentation path: no reply ID,
        # outbox slot or transport response (python_edge.hpp:113-117).
        presented = call(session, "present_update", "turn:1", 1, 30, 1, accepted["mid_text"])
        assert presented == {"status": "ok", "presented": True}, presented
        assert "outbox" not in spies[0].lanes and "delivery" not in spies[0].lanes
    else:
        replied = call(session, "reply", "turn:1", 1, 30, 1, accepted["text"], "terminal")
        assert replied["status"] == "ok", replied
        assert replied["reply_id"], "local outbox acceptance returns its receipt id"


def test_second_round_records_the_replay_and_the_artifact_finalizes(live, tmp_path) -> None:
    """The ordinary history is two model rounds; both must be observable evidence."""
    session, _gates, spies = live
    assert call(session, "open", *OPEN_FIELDS) == {"status": "ok", "point": "saved"}
    assert call(session, "preflight", "turn:1", 1, 2) == {"status": "ok", "advice": "prepared"}

    first = call(session, "generate", "turn:1", 1, 3, 1)
    assert first["status"] == "ok", first
    accepted = call(session, "accept", "turn:1", 1, 4, 1, first["draft"])
    assert accepted["status"] == "ok", accepted
    assert accepted["kind"] == "batch" and accepted["calls"] == ["call_1", "call_2"]
    for index, call_id in enumerate(accepted["calls"], start=1):
        assert call(session, "invoke", "turn:1", 1, 10 + index, 1, accepted["batch"],
                    call_id)["status"] == "ok"
    assert call(session, "seal_round", "turn:1", 1, 20, 1) == {"status": "ok", "point": "saved"}
    assert call(session, "present_update", "turn:1", 1, 21, 1, accepted["mid_text"]) == {
        "status": "ok", "presented": True,
    }

    second = call(session, "generate", "turn:1", 1, 22, 2)
    assert second["status"] == "ok", second
    answer = call(session, "accept", "turn:1", 1, 23, 2, second["draft"])
    assert answer["status"] == "ok" and answer["kind"] == "answer", answer
    assert call(session, "reply", "turn:1", 1, 24, 2, answer["text"],
                "terminal")["status"] == "ok"
    assert call(session, "close_turn", "turn:1", 1, 25, "completed", "done") == {
        "status": "close", "memory": "closed", "checkpoint": "saved", "diagnostic": None,
    }

    # Two ordered requests, each with comparable provider evidence. The second one
    # replays the produced messages, so its replay inputs must also be comparable
    # JSON: a non-JSON envelope fails the writer and the run can never finalize.
    assert len(spies[0].provider_calls) == 2
    first_body, first_prefix = spies[0].provider_calls[0][1:3]
    second_body, second_prefix, _tools, second_replay, _route = spies[0].provider_calls[1][1:6]
    assert isinstance(second_body, dict)
    assert second_body["messages"], "the body is the actual encoded request"
    # v1 defines the prefix as actual provider-visible stable items, not
    # reconstructed L1 IDs. Require it to be nonempty and unchanged, and
    # separately prove the opening input and accepted tool protocol ride round 2.
    assert first_prefix and second_prefix == first_prefix
    assert first_prefix == first_body["messages"][:len(first_prefix)]
    assert second_prefix == second_body["messages"][:len(second_prefix)]
    user_text = OPEN_FIELDS[4]
    assert json.dumps(second_body["messages"], ensure_ascii=False).count(user_text) == 1
    assert [m["tool_call_id"] for m in second_body["messages"] if m["role"] == "tool"] == ["call_1", "call_2"]
    assert second_replay["replayed_messages"] == len(second_replay["envelopes"]) == 1

    try:
        session.finish()
    except edge.SessionFault as fault:
        raise AssertionError(
            "a two-round history must produce a finalizable artifact; the writer reported "
            f"{fault.diagnostic}"
        ) from fault
    assert spies[0].finished == 1
    assert spies[0].aborted == 0
    lane = tmp_path / "evidence" / "inc-000001" / "provider.v1"
    records = [json.loads(line.split(" ", 6)[-1].rsplit(" ", 1)[0])
               for line in lane.read_text(encoding="utf-8").splitlines()]
    assert len(records) == 2
    assert records[1][3] == ["json", second_body]


def test_background_observation_opens_once_and_uses_production_rounds(live) -> None:
    from pal.control.runtime_contracts import BackgroundObservation
    from pal.packages.notifications import completion_observation

    session, _gates, spies = live
    event = completion_observation("job", {"job_id": "job", "status": "ready"}, "initiating-turn")
    turn = event.event_id
    text = event.payload.text
    binding = session.ports._envelope("initiating-turn", "original-binding")
    ref = session.ports.register_background(BackgroundObservation(event, binding, "initiating-turn"))
    assert not session.ports.history_snapshot()
    for wrong_turn, wrong_ref, kind in ((turn, True, "schema"), ("wrong", ref, "stale"),
                                       (turn, ref + 1, "stale")):
        refusal = call(session, "open_background", wrong_turn, 1, 1, wrong_ref)
        assert (refusal["status"], refusal["kind"], refusal["extent"]) == ("fault", kind, "not_applied")
        assert not session.ports.history_snapshot()
    assert call(session, "open_background", turn, 1, 1, ref) == {"status": "ok", "point": "saved"}
    duplicate = call(session, "open_background", turn, 1, 2, ref)
    assert (duplicate["kind"], duplicate["extent"]) == ("stale", "not_applied")
    l1 = session.ports.memory.active_l1_turn(turn)
    assert l1.messages[0].semantic_kind == "runtime_context_artifact"
    assert l1.messages[0].metadata["opening_turn_id"] == "initiating-turn"
    assert call(session, "preflight", turn, 1, 3) == {"status": "ok", "advice": "prepared"}
    first = call(session, "generate", turn, 1, 4, 1)
    assert first["status"] == "ok", first
    accepted = call(session, "accept", turn, 1, 5, 1, first["draft"])
    assert accepted["kind"] == "batch", accepted
    for sequence, call_id in enumerate(accepted["calls"], 6):
        assert call(session, "invoke", turn, 1, sequence, 1, accepted["batch"], call_id)["tool_ok"]
    assert call(session, "seal_round", turn, 1, 10, 1)["point"] == "saved"
    second = call(session, "generate", turn, 1, 11, 2)
    assert second["status"] == "ok", second
    answer = call(session, "accept", turn, 1, 12, 2, second["draft"])
    assert answer["kind"] == "answer", answer
    assert call(session, "seal_round", turn, 1, 13, 2)["point"] == "saved"
    assert call(session, "reply", turn, 1, 14, 2, answer["text"], "terminal")["status"] == "ok"
    assert call(session, "close_turn", turn, 1, 15, "completed", "done") == {
        "status": "close", "memory": "closed", "checkpoint": "saved", "diagnostic": None,
    }
    assert len(spies[0].provider_calls) == 2
    for observed in spies[0].provider_calls:
        # The JSON encoding escapes newlines and the structured observation;
        # compare its encoded string content, not the raw multi-line text.
        assert json.dumps(text, ensure_ascii=False)[1:-1] in json.dumps(observed[1], ensure_ascii=False)
    assert session.ports._bindings[turn] == binding
    session.finish()


def test_incomplete_evidence_is_aborted_with_a_diagnostic(live) -> None:
    session, _gates, spies = live
    assert call(session, "open", *OPEN_FIELDS)["status"] == "ok"

    # A resident projection that is not the required JSON array makes completion
    # impossible: the writer must be aborted, and the run must report a diagnostic.
    session.observe_resident("{}")
    with pytest.raises(edge.SessionFault) as raised:
        session.finish()
    assert raised.value.kind in ("transport", "unsupported")
    assert spies and spies[0].aborted == 1, (
        "incomplete evidence must abort the shared writer, not leave it unfinalized"
    )
    assert spies[0].finished == 0
