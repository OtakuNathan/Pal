"""Verifier corpus for comparable evidence v1.

Independent boundary checks for this module's accepted contract: the shared
writer declarations in ``experiments/native_core/contracts/pal_native_evidence.pyi``
and the ``read_evidence``/``project_resident`` declarations in the frozen
``pal_native/python_edge.hpp`` edge.

What the checks establish, mapped to the contract clauses they cover:

* ``test_reader_rejects_missing_required_observations`` -- read_evidence
  "validates ... required observations for the selected fixture/terminal path"
  and a missing observation is a diagnostic, "never an empty comparable stream".
* ``test_reader_rejects_payloads_outside_the_v1_schema`` -- read_evidence
  validates "schema"; a schema mismatch is rejected at open or next.
* ``test_writer_rejects_boundary_outside_the_v1_history_vocabulary`` -- the
  history boundary is a v1 field with declared spellings (admission, round,
  close, restore); "a bad field ... makes completion impossible".
* ``test_both_origins_stream_identical_comparable_records`` -- both origins
  normalize through one implementation, so the reader yields identical
  comparable records for the same observed history.
* ``test_every_projected_mark_is_written_and_read_back`` -- every Mark the C++
  projection can emit is exactly what the Python writer accepts and the reader
  returns, with the declared identity relabeling and preserved aliasing.
* ``test_reader_refuses_a_still_owned_run`` -- artifacts are consumed only
  after the producer exits/joins.
"""

from __future__ import annotations

import json
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[3]
EVIDENCE_DIR = ROOT / "experiments" / "native_core" / "evidence"
INCLUDE_DIR = ROOT / "experiments" / "native_core" / "include"
PROBE_SOURCE = Path(__file__).resolve().parent / "evidence_probe.cpp"

sys.path.insert(0, str(EVIDENCE_DIR))

import _evidence_format as fmt  # noqa: E402
import pal_native_evidence as evidence  # noqa: E402

DIGEST = "0123456789abcdef" * 4

# Declared v1 identity policy for the ids this corpus observes: opaque
# runtime-generated turn/message/reply values are relabeled by kind and first
# definition ordinal, and every reference keeps the same label.
EXPECTED_LABELS = {
    "turn-a": "turn-1",
    "turn-b": "turn-2",
    "msg-9": "message-1",
    "reply-9f2": "reply-1",
}


def open_run(directory: Path, *, origin="native", script="ordinary",
             wire="openai_completion", resume=False):
    return evidence.open_writer(directory, origin, script, wire, DIGEST, resume=resume)


def write_sample(writer, *, turn: str, message: str, reply: str, call_id: str) -> dict:
    """One ordinary accepted multi-call history, reported as a producer would."""
    queued = writer.resident([None, None, None, "queued_user", None, None, message], [])
    reserved = writer.resident([turn, 3, None, "reserved", None, None, "chat"], [queued])
    history = writer.history((turn, 3, 1), "admission", {"turns": [{"text": "hello"}]}, [reserved])
    provider = writer.provider(
        (turn, 3, 1), b'{"model":"fixture","messages":[]}', [{"role": "user"}],
        [{"name": "search"}], {"mode": "ordinary"}, {"prefix": "stable"}, [history]
    )
    issue = writer.tool((turn, 3, 1), "issue", call_id, "search", {"q": "hello"}, [provider])
    result = writer.tool((turn, 3, 1), "result", call_id, "search", {"ok": True}, [issue])
    outbox = writer.outbox((turn, 3, 1), "accepted", reply, {"channel": "demo"}, "answer", [result])
    delivery = writer.delivery((turn, 3, 1), "delivered", reply, {"remote": "ok"}, [outbox])
    closure = writer.closure(
        (turn, 3, 1), "completed", "closed", "saved", None, "applied", True, [delivery]
    )
    return {"closure": closure, "outbox": outbox}


def lane_path(directory: Path, incarnation: int, lane: str) -> Path:
    return Path(directory) / fmt.incarnation_dir_name(incarnation) / fmt.lane_file_name(lane)


def lane_records(directory: Path, incarnation: int, lane: str) -> list[str]:
    return lane_path(directory, incarnation, lane).read_text(encoding="utf-8").splitlines()


def declare_count(directory: Path, incarnation: int, lane: str, count: int) -> None:
    """Re-declare one lane count in the finished run header, as a producer writing
    an extra observation would have. Keeps the artifact otherwise valid so the
    check targets reader validation, not header parsing."""
    header = fmt.parse_pairs((Path(directory) / fmt.HEADER_NAME).read_text(), "evidence header")
    header[f"{fmt.COUNT_PREFIX}.{incarnation}.{lane}"] = str(count)
    (Path(directory) / fmt.HEADER_NAME).write_text(
        fmt.render_pairs(list(header.items())), encoding="utf-8"
    )


def append_record(directory: Path, incarnation: int, lane: str, ordinal: int, payload: str) -> None:
    path = lane_path(directory, incarnation, lane)
    path.write_bytes(path.read_bytes() + fmt.encode_record(lane, incarnation, ordinal, [], payload))
    declare_count(directory, incarnation, lane, ordinal)


@pytest.fixture(scope="session")
def probe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    if shutil.which("g++") is None:
        pytest.skip("g++ is unavailable")
    binary = tmp_path_factory.mktemp("evidence-probe") / "evidence_probe"
    sources = [
        PROBE_SOURCE,
        EVIDENCE_DIR / "evidence_format.cpp",
        EVIDENCE_DIR / "evidence_reader.cpp",
        EVIDENCE_DIR / "resident_projection.cpp",
    ]
    completed = subprocess.run(
        [
            "g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
            "-I", str(INCLUDE_DIR), "-I", str(EVIDENCE_DIR),
            "-o", str(binary), *[str(source) for source in sources],
        ],
        capture_output=True,
        text=True,
    )
    assert completed.returncode == 0, completed.stderr
    return binary


def read_artifact(probe: Path, directory: Path, *, origin="native", script="ordinary",
                  wire="openai_completion", digest=DIGEST) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(probe), "read", str(directory), origin, script, wire, digest],
        capture_output=True,
        text=True,
    )


def records_of(completed: subprocess.CompletedProcess[str]) -> list[str]:
    return [line for line in completed.stdout.splitlines() if line.startswith("record ")]


def relabel(value: object) -> object:
    if isinstance(value, str):
        return EXPECTED_LABELS.get(value, value)
    if isinstance(value, list):
        return [relabel(item) for item in value]
    if isinstance(value, dict):
        return {key: relabel(item) for key, item in value.items()}
    return value


# -- reader: required observations -------------------------------------------


def test_reader_rejects_missing_required_observations(probe: Path, tmp_path: Path) -> None:
    """A finalized ordinary run must carry the observations the selected path
    requires; a run holding one history record cannot be a comparable stream."""
    directory = tmp_path / "history-only"
    writer = open_run(directory)
    writer.history((None, None, None), "admission", [], [])
    writer.finish()

    completed = read_artifact(probe, directory)
    assert completed.returncode != 0, (
        "read_evidence returned a successful comparable stream for a finalized "
        "'ordinary' artifact that holds only one history observation, so no "
        "resident, provider, tool, outbox, delivery or closure observation is "
        "evidence of anything: " + completed.stdout.strip()
    )
    assert "eof" not in completed.stdout.split(), (
        "a missing required observation must never be reported as validated EOF: "
        + completed.stdout.strip()
    )

    partial = tmp_path / "resident-and-history"
    writer = open_run(partial)
    writer.resident([None, None, None, "queued_user", None, None, "msg-9"], [])
    writer.history((None, None, None), "admission", [], [])
    writer.finish()

    partial_read = read_artifact(probe, partial)
    assert partial_read.returncode != 0, (
        "read_evidence returned a successful comparable stream for a finalized "
        "'ordinary' artifact holding one resident queue mark and one history "
        "observation: the ordinary path's provider request/prefix/ordered schemas/"
        "replay/route, tool issue/result, outbox acceptance, delivery and closure "
        "observations are all missing, so both origins could lose the same stages "
        "and still compare equal: " + partial_read.stdout.strip()
    )

    # The path's resident account needs both marks, not either one alone.
    for name, marks in {
        "queued-only": [[None, None, None, "queued_user", None, None, "msg-9"]],
        "reserved-only": [["turn-1", 1, None, "reserved", None, None, "chat"]],
    }.items():
        directory = tmp_path / name
        writer = open_run(directory)
        for mark in marks:
            writer.resident(mark, [])
        writer.finish()
        account_read = read_artifact(probe, directory)
        assert account_read.returncode != 0, (
            f"read_evidence accepted a finalized 'ordinary' artifact holding only {name}, so the "
            "selected path's resident account is not required: " + account_read.stdout.strip()
        )
        assert "eof" not in account_read.stdout.split()


def test_reader_rejects_payloads_outside_the_v1_schema(probe: Path, tmp_path: Path) -> None:
    """CRC-correct records whose payload is not the declared lane array are a
    schema mismatch and must be rejected, not compared."""
    malformed = {
        "wrong-arity": ("resident", '["not-a-v1-resident-observation"]'),
        "invalid-json": ("resident", '["a" "b"]'),
        "closure-extent": (
            "closure",
            '[null,null,null,"completed","closed","saved",null,"teleported",true]',
        ),
        "provider-bytes": (
            "provider",
            '[null,null,null,["bytes","not base64!!"],{},[],{},"{}"]',
        ),
    }
    accepted: list[str] = []
    for name, (lane, payload) in malformed.items():
        directory = tmp_path / name
        writer = open_run(directory)
        writer.resident([None, None, None, "queued_user", None, None, "msg-9"], [])
        writer.history((None, None, None), "admission", [], [])
        writer.finish()
        append_record(directory, 1, lane, len(lane_records(directory, 1, lane)) + 1, payload)
        completed = read_artifact(probe, directory)
        if completed.returncode == 0:
            accepted.append(f"{name}: {payload}")
    assert not accepted, (
        "read_evidence accepted lane payloads that do not match the v1 schema, "
        "so a non-conforming record is compared as if it were comparable evidence: "
        + "; ".join(accepted)
    )


def test_reader_refuses_a_still_owned_run(probe: Path, tmp_path: Path) -> None:
    """Evidence is consumed after the producer exits or joins."""
    directory = tmp_path / "owned"
    writer = open_run(directory)
    write_sample(writer, turn="turn-a", message="msg-9", reply="reply-9f2", call_id="call-9f2")
    writer.finish()
    assert read_artifact(probe, directory).returncode == 0

    (directory / fmt.LOCK_NAME).write_text("pid=1\n", encoding="utf-8")
    owned = read_artifact(probe, directory)
    assert owned.returncode == 3, owned.stdout
    assert "still owns" in owned.stderr, owned.stderr


# -- writer: declared v1 vocabulary ------------------------------------------


def test_writer_rejects_boundary_outside_the_v1_history_vocabulary(tmp_path: Path) -> None:
    """history is recorded at admission, round, close and restore; any other
    boundary is a bad field and cannot become comparable evidence."""
    accepted = tmp_path / "declared"
    writer = open_run(accepted)
    for boundary in ("admission", "round", "close", "restore"):
        writer.history((None, None, None), boundary, [], [])
    writer.finish()

    leaked: list[str] = []
    for boundary in ("admisson", "elided", "admission "):
        directory = tmp_path / f"boundary-{boundary.strip() or 'blank'}-{len(boundary)}"
        stray = open_run(directory)
        try:
            stray.history((None, None, None), boundary, [], [])
        except evidence.EvidenceError:
            stray.abort()
            continue
        leaked.append(repr(boundary))
        stray.abort()
    assert not leaked, (
        "the writer recorded history boundaries outside the declared v1 "
        "vocabulary, so a misspelled boundary is stored as comparable evidence: "
        + ", ".join(leaked)
    )


# -- comparable output across both origins -----------------------------------


def test_both_origins_stream_identical_comparable_records(probe: Path, tmp_path: Path) -> None:
    """Different runtime identities and origin must not change the comparable
    record stream the reader yields."""
    native = open_run(tmp_path / "native", origin="native")
    write_sample(native, turn="turn-a", message="msg-9", reply="reply-9f2", call_id="call-9f2")
    native.finish()

    reference = open_run(tmp_path / "reference", origin="reference")
    write_sample(reference, turn="7c1e", message="aa04", reply="b3d9", call_id="call-9f2")
    reference.finish()

    native_read = read_artifact(probe, tmp_path / "native", origin="native")
    reference_read = read_artifact(probe, tmp_path / "reference", origin="reference")
    assert native_read.returncode == 0, native_read.stderr
    assert reference_read.returncode == 0, reference_read.stderr
    assert records_of(native_read) == records_of(reference_read)
    assert records_of(native_read)[-1].startswith("record 1 closure 1 ")
    # Aliasing is preserved at every reference: one label per observed id.
    assert '"reply-1"' in records_of(native_read)[-3]
    assert '"message-1"' in records_of(native_read)[0]
    assert '"turn-1"' in records_of(native_read)[1]


def test_every_projected_mark_is_written_and_read_back(probe: Path, tmp_path: Path) -> None:
    """The C++ projection and the Python writer share one v1 schema: every Mark
    projection output must be writable, relabeled by the declared policy, and
    readable again."""
    projected = subprocess.run([str(probe), "projection"], capture_output=True, text=True)
    assert projected.returncode == 0, projected.stderr
    lines = [line for line in projected.stdout.splitlines() if line]
    observed = [json.loads(line.partition("\t")[2]) for line in lines]
    assert {fields[3] for fields in observed} == {
        "queued_user", "reserved", "admission_refused", "safe_point", "effect_submitted",
        "effect_rejected", "effect_completed", "batch_accepted", "result_recorded",
        "stop_latched", "local_reply_accepted", "point_saved", "point_degraded",
        "program_finished", "cleanup_pending", "stale", "illegal", "released", "failure",
    }, "the probe must exercise every declared v1 Mark"
    assert len(observed) == 21, "effect_completed must cover its ok, fault and close statuses"

    directory = tmp_path / "projected"
    writer = open_run(directory)
    written: list[list] = []
    for fields in observed:
        writer.resident(fields, [])
        written.append(fields)
    writer.finish()

    completed = read_artifact(probe, directory)
    assert completed.returncode == 0, completed.stderr
    yielded = [json.loads(record.split(" ", 5)[5]) for record in records_of(completed)]
    assert yielded == [relabel(fields) for fields in written]

    stale = next(payload for payload in yielded if payload[3] == "stale")
    subject_turn = stale[0]
    presented, expected_identity = stale[6][1], stale[6][2]
    assert presented[0] == subject_turn, "a presented identity keeps the subject's label"
    assert expected_identity[0] != subject_turn, "distinct turns keep distinct labels"


DECLARED_OPERATIONS = (
    "open", "preflight", "interject", "generate", "accept", "invoke", "seal_round", "reply",
    "close_turn", "present_update",
)


def test_declared_trace_operations_are_comparable_v1_evidence(
    probe: Path, tmp_path: Path
) -> None:
    """resident.hpp declares TraceOp (the presentation update included); every
    spelling is a v1 value in the resident effect_kind column and in an identity,
    and an undeclared spelling is a schema mismatch in both places."""
    directory = tmp_path / "present-update"
    writer = open_run(directory)
    writer.resident([None, None, None, "queued_user", None, None, "msg-9"], [])
    writer.resident(["turn-a", 3, None, "reserved", None, None, "chat"], [])
    writer.resident(["turn-a", 3, 1, "effect_completed", "present_update", 7, "ok"], [])
    writer.resident(
        ["turn-a", 3, 1, "effect_completed", "present_update", 8,
         ["fault", "transport", "uncertain"]],
        [],
    )
    writer.resident(
        ["turn-a", 3, 1, "stale", "present_update", 9,
         ["admit", ["turn-a", "chat", 3, "present_update", 9], None, "running"]],
        [],
    )
    for operation in DECLARED_OPERATIONS:
        writer.resident(["turn-a", 3, 1, "effect_completed", operation, 10, "ok"], [])
    writer.finish()

    completed = read_artifact(probe, directory)
    assert completed.returncode == 0, completed.stderr
    records = records_of(completed)
    assert not any(record.split(" ")[2] in ("outbox", "delivery") for record in records), (
        "a presentation update is not a terminal reply: neither success nor fault creates an "
        "outbox or delivery observation"
    )
    payloads = [json.loads(record.split(" ", 5)[5]) for record in records]
    assert payloads[2][3:5] == ["effect_completed", "present_update"]
    assert payloads[3][6] == ["fault", "transport", "uncertain"]
    assert payloads[4][6][1] == ["turn-1", "chat", 3, "present_update", 9]
    assert [payload[4] for payload in payloads[5:]] == list(DECLARED_OPERATIONS)

    accepted: dict[str, str] = {}
    for name, payload in {
        "identity-op": '[null,null,null,"stale",null,null,'
                       '["admit",["turn-a","chat",3,"teleported",2],null,"running"]]',
        "effect-kind": '[null,null,null,"effect_completed","teleported",7,"ok"]',
    }.items():
        forged = tmp_path / name
        writer = open_run(forged)
        writer.resident([None, None, None, "queued_user", None, None, "msg-9"], [])
        writer.resident(["turn-a", 3, None, "reserved", None, None, "chat"], [])
        writer.finish()
        append_record(forged, 1, "resident", 3, payload)
        forged_read = read_artifact(probe, forged)
        if forged_read.returncode == 0:
            accepted[name] = payload
    assert not accepted, (
        "read_evidence accepted declared-operation fields that are not v1 TraceOp spellings, "
        "so a non-conforming operation is compared as comparable evidence: " + str(accepted)
    )
