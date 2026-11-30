"""Developer corpus for comparable evidence v1 (writer, format and C++ reader).

The C++ cases compile the module's own translation units and drive the real
`read_evidence`/`project_resident` surfaces against artifacts this writer
produced, so format, framing and validation stay one implementation.
"""

from __future__ import annotations

import base64
import json
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[3]
EVIDENCE_DIR = ROOT / "experiments" / "native_core" / "evidence"
INCLUDE_DIR = ROOT / "experiments" / "native_core" / "include"
HARNESS_SOURCE = Path(__file__).resolve().parent / "evidence_harness.cpp"

sys.path.insert(0, str(EVIDENCE_DIR))

import _evidence_format as fmt  # noqa: E402
import pal_native_evidence as evidence  # noqa: E402

DIGEST = "0123456789abcdef" * 4
OTHER_DIGEST = "fedcba9876543210" * 4


def open_run(directory: Path, *, origin="native", script="ordinary",
             wire="openai_completion", resume=False):
    return evidence.open_writer(directory, origin, script, wire, DIGEST, resume=resume)


def lane_lines(directory: Path, incarnation: int, lane: str) -> list[str]:
    path = Path(directory) / fmt.incarnation_dir_name(incarnation) / fmt.lane_file_name(lane)
    return path.read_text(encoding="utf-8").splitlines()


def split_record(line: str) -> dict[str, object]:
    body, _, checksum = line.rpartition(" ")
    prefix, lane, incarnation, ordinal, causes, length, payload = body.split(" ", 6)
    return {
        "prefix": prefix,
        "lane": lane,
        "incarnation": int(incarnation),
        "ordinal": int(ordinal),
        "causes": causes,
        "length": int(length),
        "payload": payload,
        "checksum": checksum,
    }


def payload_of(directory: Path, incarnation: int, lane: str, ordinal: int) -> object:
    record = split_record(lane_lines(directory, incarnation, lane)[ordinal - 1])
    assert fmt.crc32_hex(
        f"R1 {record['lane']} {record['incarnation']} {record['ordinal']} "
        f"{record['causes']} {record['length']} {record['payload']}".encode()
    ) == record["checksum"]
    return json.loads(record["payload"])


def read_header(directory: Path) -> dict[str, str]:
    return fmt.parse_pairs((Path(directory) / fmt.HEADER_NAME).read_text(), "header")


def write_sample(writer, *, turn: str, message: str, reply: str, call_id: str):
    """One ordinary multi-call observation history, as a producer would report it.

    Accepted history is fixture-supplied L1 data and therefore identical on both
    origins; only the runtime-generated turn/message/reply identities differ.
    """
    queued = writer.resident([None, None, None, "queued_user", None, None, message], [])
    reserved = writer.resident([turn, 1, None, "reserved", None, None, "chat"], [queued])
    history = writer.history(
        (turn, 1, 1),
        "admission",
        {"turns": [{"messages": [{"id": "fixture-message", "text": "hello"}]}]},
        [reserved],
    )
    provider = writer.provider(
        (turn, 1, 1),
        b'{"model":"fixture","messages":[{"role":"user"}]}',
        [{"role": "user", "content": "hello"}],
        [{"name": "search"}],
        {"mode": "ordinary"},
        {"prefix": "stable"},
        [history],
    )
    issue = writer.tool((turn, 1, 1), "issue", call_id, "search", {"q": "hello"}, [provider])
    result = writer.tool((turn, 1, 1), "result", call_id, "search", {"ok": True}, [issue])
    outbox = writer.outbox(
        (turn, 1, 1), "accepted", reply, {"channel": "demo"}, "the answer", [result]
    )
    delivery = writer.delivery((turn, 1, 1), "delivered", reply, {"remote": "ok"}, [outbox])
    closure = writer.closure(
        (turn, 1, 1), "completed", "closed", "saved", None, "applied", True, [delivery]
    )
    return {
        "queued": queued,
        "reserved": reserved,
        "history": history,
        "provider": provider,
        "issue": issue,
        "result": result,
        "outbox": outbox,
        "delivery": delivery,
        "closure": closure,
    }


def test_records_are_lane_major_and_finalized(tmp_path: Path) -> None:
    writer = open_run(tmp_path / "run")
    ids = write_sample(writer, turn="turn-native", message="msg-native", reply="reply-native",
                       call_id="call-native")
    writer.finish()

    assert ids["queued"] == (1, "resident", 1)
    assert ids["reserved"] == (1, "resident", 2)
    assert ids["closure"] == (1, "closure", 1)

    for lane in fmt.LANES:
        records = [split_record(line) for line in lane_lines(tmp_path / "run", 1, lane)]
        assert [record["ordinal"] for record in records] == list(range(1, len(records) + 1))
        for record in records:
            assert record["prefix"] == "R1"
            assert record["lane"] == lane
            assert record["incarnation"] == 1
            assert record["checksum"] == fmt.crc32_hex(
                f"R1 {lane} {record['incarnation']} {record['ordinal']} "
                f"{record['causes']} {record['length']} {record['payload']}".encode()
            )

    header = read_header(tmp_path / "run")
    assert header[fmt.FORMAT_KEY] == fmt.FORMAT
    assert header["origin"] == "native"
    assert header["script"] == "ordinary"
    assert header["wire"] == "openai_completion"
    assert header["corpus_sha256"] == DIGEST
    assert header[fmt.INCARNATIONS_KEY] == "1"
    assert header[fmt.COMPLETE_KEY] == "true"
    assert header["count.1.resident"] == "2"
    assert header["count.1.closure"] == "1"
    assert not (tmp_path / "run" / fmt.LOCK_NAME).exists()

    queued = payload_of(tmp_path / "run", 1, "resident", 1)
    assert queued == [None, None, None, "queued_user", None, None, "message-1"]
    reserved = payload_of(tmp_path / "run", 1, "resident", 2)
    assert reserved == ["turn-1", 1, None, "reserved", None, None, "chat"]
    closure = payload_of(tmp_path / "run", 1, "closure", 1)
    assert closure == ["turn-1", 1, 1, "completed", "closed", "saved", None, "applied", True]

    closure_record = split_record(lane_lines(tmp_path / "run", 1, "closure")[0])
    assert closure_record["causes"] == "1:delivery:1"


def test_identity_is_relabeled_identically_for_both_origins(tmp_path: Path) -> None:
    native = open_run(tmp_path / "native", origin="native")
    write_sample(native, turn="turn-7f3", message="msg-7f3", reply="reply-7f3",
                 call_id="call-7f3")
    native.finish()

    reference = open_run(tmp_path / "reference", origin="reference")
    write_sample(reference, turn="9c2e", message="4a1b", reply="8d0f", call_id="call-7f3")
    reference.finish()

    for lane in fmt.LANES:
        native_lines = lane_lines(tmp_path / "native", 1, lane)
        reference_lines = lane_lines(tmp_path / "reference", 1, lane)
        assert len(native_lines) == len(reference_lines)
        for native_line, reference_line in zip(native_lines, reference_lines, strict=True):
            native_record = split_record(native_line)
            reference_record = split_record(reference_line)
            assert native_record["payload"] == reference_record["payload"]
            assert native_record["causes"] == reference_record["causes"]

    # Aliasing is preserved: the reserved turn and the history turn share one label.
    assert payload_of(tmp_path / "native", 1, "history", 1)[0] == "turn-1"
    assert payload_of(tmp_path / "native", 1, "outbox", 1)[4] == "reply-1"
    assert payload_of(tmp_path / "native", 1, "delivery", 1)[4] == "reply-1"
    assert payload_of(tmp_path / "reference", 1, "delivery", 1)[4] == "reply-1"


def test_provider_body_keeps_exact_wire_bytes(tmp_path: Path) -> None:
    writer = open_run(tmp_path / "run")
    raw = b'{"model":"fixture","messages":[],"tools":[]}'
    writer.provider((None, None, None), raw, [], [], {}, {}, [])
    writer.provider((None, None, None), {"ordered": ["json", 1]}, [], [], {}, {}, [])
    writer.finish()

    assert payload_of(tmp_path / "run", 1, "provider", 1)[3] == [
        "bytes",
        base64.b64encode(raw).decode("ascii"),
    ]
    assert payload_of(tmp_path / "run", 1, "provider", 2)[3] == ["json", {"ordered": ["json", 1]}]
    assert payload_of(tmp_path / "run", 1, "provider", 1)[0] is None


def test_abort_preserves_sealed_cut_and_resume_increments_incarnation(tmp_path: Path) -> None:
    directory = tmp_path / "run"
    writer = open_run(directory)
    write_sample(writer, turn="turn-1", message="msg-1", reply="reply-1", call_id="call-1")
    writer.seal_restart_cut()
    cut = fmt.parse_pairs(
        (directory / fmt.incarnation_dir_name(1) / fmt.CUT_NAME).read_text(), "cut"
    )
    assert cut["cut.resident"] == "2"
    assert cut["cut.closure"] == "1"
    writer.abort()

    header = read_header(directory)
    assert header[fmt.COMPLETE_KEY] == "false"
    assert (directory / fmt.ABORT_NAME).exists()

    resumed = open_run(directory, resume=True)
    assert resumed.resident([None, None, None, "queued_user", None, None, "msg-2"], []) == (
        2,
        "resident",
        1,
    )
    resumed.finish()

    header = read_header(directory)
    assert header[fmt.COMPLETE_KEY] == "true"
    assert header[fmt.INCARNATIONS_KEY] == "2"
    assert header["count.1.closure"] == "1"
    assert header["count.2.resident"] == "1"
    assert header["count.2.closure"] == "0"
    assert not (directory / fmt.ABORT_NAME).exists()
    assert (directory / fmt.incarnation_dir_name(1) / fmt.CUT_NAME).exists()


def test_resume_refuses_unsealed_or_mismatched_run(tmp_path: Path) -> None:
    directory = tmp_path / "run"
    writer = open_run(directory)
    writer.history((None, None, None), "admission", [], [])
    writer.abort()
    with pytest.raises(evidence.EvidenceError, match="sealed restart cut"):
        open_run(directory, resume=True)

    sealed = tmp_path / "sealed"
    other = open_run(sealed)
    other.history((None, None, None), "admission", [], [])
    other.seal_restart_cut()
    other.history((None, None, None), "round", [], [])
    other.abort()
    with pytest.raises(evidence.EvidenceError, match="unsealed tail"):
        open_run(sealed, resume=True)

    with pytest.raises(evidence.EvidenceError, match="corpus digest"):
        evidence.open_writer(sealed, "native", "ordinary", "openai_completion", OTHER_DIGEST,
                             resume=True)
    with pytest.raises(evidence.EvidenceError, match="origin"):
        open_run(sealed, origin="reference", resume=True)
    with pytest.raises(evidence.EvidenceError, match="script"):
        open_run(sealed, script="restart", resume=True)

    complete = tmp_path / "complete"
    finished = open_run(complete)
    finished.history((None, None, None), "admission", [], [])
    finished.finish()
    with pytest.raises(evidence.EvidenceError, match="complete"):
        open_run(complete, resume=True)


def test_open_refuses_second_owner_and_existing_run(tmp_path: Path) -> None:
    directory = tmp_path / "run"
    writer = open_run(directory)
    with pytest.raises(evidence.EvidenceError, match="overwrite"):
        open_run(directory)
    assert (directory / fmt.LOCK_NAME).exists()
    writer.abort()
    assert not (directory / fmt.LOCK_NAME).exists()


def test_owner_marker_blocks_resume(tmp_path: Path) -> None:
    directory = tmp_path / "run"
    writer = open_run(directory)
    writer.history((None, None, None), "admission", [], [])
    writer.seal_restart_cut()
    writer.abort()
    (directory / fmt.LOCK_NAME).write_text("pid=1\n")
    with pytest.raises(evidence.EvidenceError, match="still owns"):
        open_run(directory, resume=True)


def test_writer_rejects_invalid_fields_and_links(tmp_path: Path) -> None:
    writer = open_run(tmp_path / "run")
    first = writer.history((None, None, None), "admission", [], [])

    with pytest.raises(evidence.EvidenceError, match="unknown replay script"):
        evidence.open_writer(tmp_path / "other", "native", "nope", "openai_completion", DIGEST,
                             resume=False)
    with pytest.raises(evidence.EvidenceError, match="64 hexadecimal"):
        evidence.open_writer(tmp_path / "other", "native", "ordinary", "openai_completion", "abc",
                             resume=False)
    with pytest.raises(evidence.EvidenceError, match="resident mark"):
        writer.resident([None, None, None, "teleported", None, None, "x"], [])
    with pytest.raises(evidence.EvidenceError, match="v1 TraceOp"):
        writer.resident([None, None, None, "effect_completed", "teleported", 7, "ok"], [])
    with pytest.raises(evidence.EvidenceError, match="resident fields"):
        writer.resident([None, None, None, "queued_user"], [])
    with pytest.raises(evidence.EvidenceError, match="tool stage"):
        writer.tool((None, None, None), "maybe", "call-1", "search", {}, [])
    with pytest.raises(evidence.EvidenceError, match="outbox stage"):
        writer.outbox((None, None, None), "delivered", None, {}, "text", [])
    with pytest.raises(evidence.EvidenceError, match="closure memory"):
        writer.closure((None, None, None), "completed", "reopened", "saved", None, "applied",
                       True, [])
    with pytest.raises(evidence.EvidenceError, match="closure fault"):
        writer.closure((None, None, None), "completed", "closed", "saved", "exploded", "applied",
                       True, [])
    with pytest.raises(evidence.EvidenceError, match="closure fenced"):
        writer.closure((None, None, None), "completed", "closed", "saved", None, "applied", 1, [])
    with pytest.raises(evidence.EvidenceError, match="non-finite"):
        writer.history((None, None, None), "round", [float("nan")], [])
    with pytest.raises(evidence.EvidenceError, match="raw bytes"):
        writer.history((None, None, None), "round", [b"raw"], [])
    with pytest.raises(evidence.EvidenceError, match="not a string"):
        writer.history((None, None, None), "round", {1: "x"}, [])
    with pytest.raises(evidence.EvidenceError, match="does not precede"):
        writer.history((None, None, None), "round", [], [first, (1, "provider", 1)])
    with pytest.raises(evidence.EvidenceError, match="no earlier observation"):
        writer.history((None, None, None), "round", [], [(1, "resident", 1)])
    with pytest.raises(evidence.EvidenceError, match="unknown incarnation"):
        writer.history((None, None, None), "round", [], [(2, "history", 1)])
    with pytest.raises(evidence.EvidenceError, match="unknown lane"):
        writer.history((None, None, None), "round", [], [(1, "nope", 1)])
    writer.finish()
    with pytest.raises(evidence.EvidenceError, match="finished"):
        writer.history((None, None, None), "round", [], [])
    with pytest.raises(evidence.EvidenceError, match="finished"):
        writer.abort()


def test_cause_links_are_sorted_and_unique(tmp_path: Path) -> None:
    writer = open_run(tmp_path / "run")
    resident = writer.resident([None, None, None, "queued_user", None, None, "msg-1"], [])
    history = writer.history((None, None, None), "admission", [], [])
    duplicated = writer.provider(
        (None, None, None), b"{}", [], [], {}, {}, [history, resident, resident, history]
    )
    writer.finish()

    record = split_record(lane_lines(tmp_path / "run", 1, "provider")[0])
    assert record["causes"] == "1:resident:1,1:history:1"
    assert duplicated == (1, "provider", 1)


def test_abort_cannot_mark_success(tmp_path: Path) -> None:
    directory = tmp_path / "run"
    writer = open_run(directory)
    writer.history((None, None, None), "admission", [], [])
    writer.abort()
    assert read_header(directory)[fmt.COMPLETE_KEY] == "false"
    with pytest.raises(evidence.EvidenceError, match="aborted"):
        writer.finish()


# -- C++ reader and projection ------------------------------------------------


@pytest.fixture(scope="session")
def harness(tmp_path_factory: pytest.TempPathFactory) -> Path:
    if shutil.which("g++") is None:
        pytest.skip("g++ is unavailable")
    binary = tmp_path_factory.mktemp("evidence-harness") / "evidence_harness"
    sources = [
        HARNESS_SOURCE,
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


def read_artifact(harness: Path, directory: Path, *, origin="native", script="ordinary",
                  wire="openai_completion", digest=DIGEST) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(harness), "read", str(directory), origin, script, wire, digest],
        capture_output=True,
        text=True,
    )


def test_reader_streams_the_written_artifact(harness: Path, tmp_path: Path) -> None:
    writer = open_run(tmp_path / "run")
    write_sample(writer, turn="turn-1", message="msg-1", reply="reply-1", call_id="call-1")
    writer.finish()

    completed = read_artifact(harness, tmp_path / "run")
    assert completed.returncode == 0, completed.stderr
    lines = completed.stdout.splitlines()
    assert lines[0] == f"header native ordinary openai_completion {DIGEST}"
    assert lines[-1] == "eof"

    records = [line.split(" ", 5) for line in lines[1:-1]]
    assert [(int(parts[1]), parts[2], int(parts[3])) for parts in records] == [
        (1, "resident", 1),
        (1, "resident", 2),
        (1, "history", 1),
        (1, "provider", 1),
        (1, "tool", 1),
        (1, "tool", 2),
        (1, "outbox", 1),
        (1, "delivery", 1),
        (1, "closure", 1),
    ]
    assert records[-1][4] == "1:delivery:1"
    assert records[-1][5] == '["turn-1",1,1,"completed","closed","saved",null,"applied",true]'


def test_presentation_update_is_not_a_terminal_reply(harness: Path, tmp_path: Path) -> None:
    """The v1 present_update operation is its own resident observation: it writes,
    reads back with the declared spelling, and creates no outbox or delivery."""
    directory = tmp_path / "run"
    writer = open_run(directory)
    writer.resident([None, None, None, "queued_user", None, None, "msg-1"], [])
    writer.resident(["turn-1", 1, None, "reserved", None, None, "chat"], [])
    writer.resident(["turn-1", 1, 1, "effect_completed", "present_update", 7, "ok"], [])
    writer.resident(
        ["turn-1", 1, 1, "effect_completed", "present_update", 8,
         ["fault", "transport", "uncertain"]],
        [],
    )
    writer.history(("turn-1", 1, 1), "round", [], [])
    writer.finish()

    completed = read_artifact(harness, directory)
    assert completed.returncode == 0, completed.stderr
    records = completed.stdout.splitlines()
    assert (
        'record 1 resident 3 - ["turn-1",1,1,"effect_completed","present_update",7,"ok"]'
    ) in records
    assert (
        'record 1 resident 4 - ["turn-1",1,1,"effect_completed","present_update",8,'
        '["fault","transport","uncertain"]]'
    ) in records
    assert not any(" outbox " in record or " delivery " in record for record in records)


def test_reader_rejects_corruption_truncation_and_identity(harness: Path, tmp_path: Path) -> None:
    writer = open_run(tmp_path / "run")
    write_sample(writer, turn="turn-1", message="msg-1", reply="reply-1", call_id="call-1")
    writer.finish()
    directory = tmp_path / "run"

    assert read_artifact(harness, directory, digest=OTHER_DIGEST).returncode == 3
    assert read_artifact(harness, directory, origin="reference").returncode == 3
    assert "digest" in read_artifact(harness, directory, digest=OTHER_DIGEST).stderr
    assert "origin" in read_artifact(harness, directory, origin="reference").stderr

    lane_path = directory / fmt.incarnation_dir_name(1) / fmt.lane_file_name("tool")
    original = lane_path.read_bytes()
    lane_path.write_bytes(original.replace(b"true", b"fals"))
    corrupted = read_artifact(harness, directory)
    assert corrupted.returncode == 3
    assert "checksum" in corrupted.stderr
    lane_path.write_bytes(original)

    lane_path.write_bytes(original[:-6])
    truncated = read_artifact(harness, directory)
    assert truncated.returncode == 3
    assert "truncated" in truncated.stderr or "no checksum" in truncated.stderr
    lane_path.write_bytes(original)

    assert read_artifact(harness, directory).returncode == 0


def test_reader_rejects_incomplete_and_overrun_runs(harness: Path, tmp_path: Path) -> None:
    aborted = tmp_path / "aborted"
    writer = open_run(aborted)
    writer.resident([None, None, None, "queued_user", None, None, "msg-1"], [])
    writer.abort()
    incomplete = read_artifact(harness, aborted)
    assert incomplete.returncode == 3
    assert "finalized" in incomplete.stderr or "header" in incomplete.stderr

    directory = tmp_path / "overrun"
    writer = open_run(directory)
    writer.resident([None, None, None, "queued_user", None, None, "msg-1"], [])
    writer.resident(["turn-1", 1, None, "reserved", None, None, "chat"], [])
    writer.history((None, None, None), "admission", [], [])
    writer.finish()
    lane_path = directory / fmt.incarnation_dir_name(1) / fmt.lane_file_name("history")
    extra = fmt.encode_record("history", 1, 2, [], '[null,null,null,"round",[]]')
    lane_path.write_bytes(lane_path.read_bytes() + extra)
    overrun = read_artifact(harness, directory)
    assert overrun.returncode == 3
    assert "declares" in overrun.stderr

    unresolved = tmp_path / "unresolved"
    writer = open_run(unresolved)
    writer.resident([None, None, None, "queued_user", None, None, "msg-1"], [])
    writer.resident(["turn-1", 1, None, "reserved", None, None, "chat"], [])
    writer.history((None, None, None), "admission", [], [])
    writer.history((None, None, None), "round", [], [])
    writer.finish()
    lane_path = unresolved / fmt.incarnation_dir_name(1) / fmt.lane_file_name("history")
    forged = fmt.encode_record("history", 1, 2, [(1, "tool", 3)], '[null,null,null,"round",[]]')
    lane_path.write_bytes(lane_path.read_bytes().splitlines(keepends=True)[0] + forged)
    link = read_artifact(harness, unresolved)
    assert link.returncode == 3
    assert "cause" in link.stderr

    empty = tmp_path / "empty"
    writer = open_run(empty)
    writer.finish()
    nothing = read_artifact(harness, empty)
    assert nothing.returncode == 3
    assert "no resident observation" in nothing.stderr


def test_reader_requires_the_selected_path_observation(harness: Path, tmp_path: Path) -> None:
    """A finalized run that lost its whole resident account is not a comparable
    stream, even when every remaining record is individually well formed."""
    directory = tmp_path / "history-only"
    writer = open_run(directory)
    writer.history((None, None, None), "admission", [], [])
    writer.finish()

    completed = read_artifact(harness, directory)
    assert completed.returncode == 3
    assert "no resident observation" in completed.stderr
    assert "eof" not in completed.stdout.split()

    partial = tmp_path / "resident-and-history"
    writer = open_run(partial)
    writer.resident([None, None, None, "queued_user", None, None, "msg-1"], [])
    writer.history((None, None, None), "admission", [], [])
    writer.finish()

    missing_admission = read_artifact(harness, partial)
    assert missing_admission.returncode == 3
    assert "reserved observation" in missing_admission.stderr

    admitted = tmp_path / "resident-only"
    writer = open_run(admitted)
    writer.resident([None, None, None, "queued_user", None, None, "msg-1"], [])
    writer.resident(["turn-1", 1, None, "reserved", None, None, "chat"], [])
    writer.finish()
    assert read_artifact(harness, admitted).returncode == 0


def test_reader_rejects_payloads_outside_the_v1_schema(harness: Path, tmp_path: Path) -> None:
    malformed = {
        "wrong-arity": ("resident", '["not-a-v1-resident-observation"]'),
        "invalid-json": ("resident", '["a" "b"]'),
        "unknown-mark": ("resident", '[null,null,null,"teleported",null,null,"x"]'),
        "unknown-operation": (
            "resident",
            '[null,null,null,"effect_completed","teleported",7,"ok"]',
        ),
        "wrong-decision": ("resident", '[null,null,null,"queued_user",null,null,7]'),
        "stray-round": ("resident", '[null,null,"round","queued_user",null,null,"msg"]'),
        "history-boundary": ("history", '[null,null,null,"elided",[]]'),
        "tool-stage": ("tool", '[null,null,null,"maybe","call-1","search",{}]'),
        "closure-extent": (
            "closure",
            '[null,null,null,"completed","closed","saved",null,"teleported",true]',
        ),
        "closure-fault": (
            "closure",
            '[null,null,null,"completed","closed","saved","exploded","applied",true]',
        ),
        "provider-bytes": (
            "provider",
            '[null,null,null,["bytes","not base64!!"],{},[],{},"{}"]',
        ),
        "provider-bytes-padding": (
            "provider",
            '[null,null,null,["bytes","abc"],{},[],{},"{}"]',
        ),
    }
    for name, (lane, payload) in malformed.items():
        directory = tmp_path / name
        writer = open_run(directory)
        writer.resident([None, None, None, "queued_user", None, None, "msg-1"], [])
        writer.resident(["turn-1", 1, None, "reserved", None, None, "chat"], [])
        writer.finish()
        ordinal = len(lane_lines(directory, 1, lane)) + 1
        path = directory / fmt.incarnation_dir_name(1) / fmt.lane_file_name(lane)
        path.write_bytes(path.read_bytes() + fmt.encode_record(lane, 1, ordinal, [], payload))
        header = fmt.parse_pairs((directory / fmt.HEADER_NAME).read_text(), "header")
        header[f"count.1.{lane}"] = str(ordinal)
        (directory / fmt.HEADER_NAME).write_text(fmt.render_pairs(list(header.items())))

        completed = read_artifact(harness, directory)
        assert completed.returncode == 3, f"{name} was accepted: {completed.stdout}"
        assert "v1" in completed.stderr, completed.stderr


def test_writer_rejects_boundaries_outside_the_v1_vocabulary(tmp_path: Path) -> None:
    writer = open_run(tmp_path / "run")
    for boundary in ("admission", "round", "close", "restore"):
        writer.history((None, None, None), boundary, [], [])
    for boundary in ("admisson", "elided", "admission "):
        with pytest.raises(evidence.EvidenceError, match="v1 boundary"):
            writer.history((None, None, None), boundary, [], [])
    writer.finish()
    assert read_header(tmp_path / "run")[fmt.COMPLETE_KEY] == "true"


def test_reader_requires_sealed_prefix_for_restarted_runs(harness: Path, tmp_path: Path) -> None:
    directory = tmp_path / "run"
    writer = open_run(directory)
    writer.resident([None, None, None, "queued_user", None, None, "msg-1"], [])
    writer.resident(["turn-1", 1, None, "reserved", None, None, "chat"], [])
    point = writer.resident(["turn-1", 1, 2, "point_saved", "seal_round", 9, "saved"], [])
    writer.history((None, None, None), "admission", [], [point])
    writer.seal_restart_cut()
    writer.abort()

    resumed = open_run(directory, resume=True)
    restored = resumed.resident(["turn-1", 1, 2, "reserved", None, None, "chat"], [point])
    resumed.closure((None, None, None), "interrupted", "closed", "saved", None, "applied",
                    False, [restored])
    resumed.finish()

    completed = read_artifact(harness, directory)
    assert completed.returncode == 0, completed.stderr
    assert any(line.startswith("record 2 resident 1 1:resident:3 ") for line in completed.stdout.splitlines())
    (directory / fmt.incarnation_dir_name(1) / fmt.CUT_NAME).unlink()
    missing = read_artifact(harness, directory)
    assert missing.returncode == 3
    assert "sealed restart cut" in missing.stderr


def test_projection_is_the_declared_per_mark_mapping(harness: Path) -> None:
    completed = subprocess.run([str(harness), "projection"], capture_output=True, text=True)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    assert completed.stdout.strip() == "projection ok"
