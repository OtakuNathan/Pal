"""Focused checks for the immutable offline fixture corpus.

These cover the owned contract surface: package verification before exposure,
streaming cursors, the declared record shapes and correlations, and the fact that
the authored wire frames decode through the production codecs unchanged.
"""

from __future__ import annotations

import base64
import hashlib
import sys
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[3]
CORPUS_DIR = REPO_ROOT / "experiments" / "native_core" / "corpus"
PACKAGES = CORPUS_DIR / "packages"
if str(CORPUS_DIR) not in sys.path:
    sys.path.insert(0, str(CORPUS_DIR))

import author_corpus  # noqa: E402
import pal_native_corpus as corpus  # noqa: E402

SELECTIONS = [(script, wire) for script in corpus.REPLAY_NAMES for wire in corpus.WIRE_NAMES]


def package_path(script: str, wire: str) -> Path:
    hits = sorted(PACKAGES.glob(f"{script}.{wire}.*.palcorpus"))
    assert len(hits) == 1, f"{script}/{wire}: expected one package, found {hits}"
    return hits[0]


def digest_of(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def open_package(script: str, wire: str) -> corpus.FixtureView:
    path = package_path(script, wire)
    return corpus.open_fixture(path, script, wire, digest_of(path))


def read_stream(script: str, wire: str, stream: str) -> list[dict]:
    view = open_package(script, wire)
    try:
        return list(view.records(stream))
    finally:
        view.close()


def frame_groups(script: str, wire: str) -> dict[tuple[int, int], list[dict]]:
    groups: dict[tuple[int, int], list[dict]] = {}
    for record in read_stream(script, wire, "provider_frames"):
        groups.setdefault((record["incarnation"], record["request"]), []).append(record)
    return groups


def expected_requests(script: str, wire: str) -> dict[tuple[int, int], tuple[str, list[str]]]:
    plan = author_corpus.PLANS[script]
    expected: dict[tuple[int, int], tuple[str, list[str]]] = {}
    for incarnation, requests in enumerate(plan.incarnations, start=1):
        issued = 0
        for request, spec in enumerate(requests, start=1):
            call_ids = []
            for _ in spec.calls:
                issued += 1
                call_ids.append(author_corpus._call_id(wire, issued))
            expected[(incarnation, request)] = (spec.text, call_ids)
    return expected


def write_package(tmp_path: Path, script: str, wire: str, records: list[tuple[str, dict]]) -> tuple[Path, str]:
    data = author_corpus.encode_package(script, wire, records)
    path = tmp_path / "package.palcorpus"
    path.write_bytes(data)
    return path, hashlib.sha256(data).hexdigest()


def ordinary_records() -> list[tuple[str, dict]]:
    return author_corpus.build_records("ordinary", "openai_completion")


def replace_record(records: list[tuple[str, dict]], stream: str, index: int, **changes: object):
    mutated = [(name, dict(record)) for name, record in records]
    positions = [position for position, (name, _) in enumerate(mutated) if name == stream]
    mutated[positions[index]][1].update(changes)
    return mutated


def _frame_without_last(records):
    mutated = [(name, dict(record)) for name, record in records]
    last = max(position for position, (name, _) in enumerate(mutated) if name == "provider_frames")
    mutated[last][1]["last"] = False
    return mutated


def _duplicate_ingress(records):
    return records + [("ingress", {"message_id": "msg:1", "text": "again", "binding": "binding:9"})]


def _reply_slot_gap(records):
    body = [(name, record) for name, record in records if name != "transport_responses"]
    return body + [("transport_responses", {"incarnation": 1, "reply_id": "reply:2", "outcome": "delivered"})]


def _stimulus_mismatch(records):
    return [
        (name, {**record, "stimulus": "restart"} if name == "schedule" else record)
        for name, record in records
    ]


def _unknown_fault(records):
    return [
        (name, {**record, "fault": "exploded"} if name == "schedule" else record)
        for name, record in records
    ]


def _reordered_streams(records):
    transport = [(name, record) for name, record in records if name == "transport_responses"]
    rest = [(name, record) for name, record in records if name != "transport_responses"]
    return transport + rest


def _unknown_stream(records):
    return records + [("events", {"message_id": "msg:9"})]


def _restart_post_cut_send(records):
    return records + [("provider_frames", {"incarnation": 1, "request": 2, "frame": 1,
                                             "payload": {"kind": "json", "value": {}}, "last": True})]


def _restart_transport_row(records):
    return records + [("transport_responses", {"incarnation": 1, "reply_id": "reply:1", "outcome": "delivered"})]


def _restart_restored_rows(records):
    return records + [("tool_responses", {"incarnation": 2, "call_id": "call_1", "outcome": "return", "value": {}})]


MUTATIONS = {
    "unknown_stream": ("ordinary", _unknown_stream),
    "frame_group_without_last": ("ordinary", _frame_without_last),
    "duplicate_ingress": ("ordinary", _duplicate_ingress),
    "reply_slot_gap": ("ordinary", _reply_slot_gap),
    "reordered_streams": ("ordinary", _reordered_streams),
    "stimulus_mismatch": ("stop_before_accept", _stimulus_mismatch),
    "unknown_fault": ("stop_before_accept", _unknown_fault),
    "restart_post_cut_send": ("restart", _restart_post_cut_send),
    "restart_transport_row": ("restart", _restart_transport_row),
    "restart_restored_rows": ("restart", _restart_restored_rows),
}


@pytest.mark.parametrize(("script", "wire"), SELECTIONS)
def test_authored_packages_expose_declared_records(script: str, wire: str) -> None:
    view = open_package(script, wire)
    try:
        ingress = list(view.records("ingress"))
        assert ingress and [tuple(record) for record in ingress] == [
            ("message_id", "text", "binding")
        ] * len(ingress)
        assert all(isinstance(record[key], str) and record[key] for record in ingress for key in record)

        schemas = list(view.records("tool_schemas"))
        assert [record["name"] for record in schemas] == [name for name, _, _ in author_corpus.TOOLS]
        assert [tuple(record) for record in schemas] == [("name", "description", "input_schema")] * len(schemas)

        for group in frame_groups(script, wire).values():
            assert [record["frame"] for record in group] == list(range(1, len(group) + 1))
            assert [record["last"] for record in group] == [False] * (len(group) - 1) + [True]
            assert all(tuple(record) == ("incarnation", "request", "frame", "payload", "last") for record in group)

        for record in view.records("tool_responses"):
            assert record["outcome"] in ("return", "error")
            if record["outcome"] == "return":
                assert tuple(record) == ("incarnation", "call_id", "outcome", "value")
            else:
                assert tuple(record) == ("incarnation", "call_id", "outcome", "error_code", "message")

        for record in view.records("transport_responses"):
            assert record["outcome"] in ("delivered", "failed", "uncertain")
            assert record["reply_id"].startswith("reply:")

        for record in view.records("schedule"):
            assert record["stimulus"] == script
            assert record["boundary"] in corpus.GATE_NAMES
            if record["fault"] is None:
                assert tuple(record) == ("incarnation", "boundary", "occurrence", "stimulus", "fault")
            else:
                assert record["fault"] in corpus.FAULT_NAMES
                assert record["site"] in corpus.SITE_NAMES
                assert tuple(record) == (
                    "incarnation", "boundary", "occurrence", "stimulus", "fault", "site", "visit",
                )
    finally:
        view.close()


def test_committed_packages_match_authoring_source() -> None:
    assert author_corpus.check_packages() == []


def test_every_selection_has_exactly_one_content_addressed_package() -> None:
    for script, wire in SELECTIONS:
        path = package_path(script, wire)
        assert path.name == f"{script}.{wire}.{digest_of(path)}.palcorpus"


def test_digest_selection_and_missing_package_are_diagnostic() -> None:
    path = package_path("ordinary", "openai_completion")
    digest = digest_of(path)
    with pytest.raises(corpus.FixtureError, match="does not match expected"):
        corpus.open_fixture(path, "ordinary", "openai_completion", "0" * 64)
    with pytest.raises(corpus.FixtureError, match="does not match requested"):
        corpus.open_fixture(path, "restart", "openai_completion", digest)
    with pytest.raises(corpus.FixtureError, match="does not match requested"):
        corpus.open_fixture(path, "ordinary", "anthropic_messages", digest)
    with pytest.raises(corpus.FixtureError, match="missing or not a regular file"):
        corpus.open_fixture(PACKAGES / "absent.palcorpus", "ordinary", "openai_completion", digest)
    with pytest.raises(corpus.FixtureError, match="lowercase hex"):
        corpus.open_fixture(path, "ordinary", "openai_completion", digest.upper())
    with pytest.raises(corpus.FixtureError, match="unknown replay script"):
        corpus.open_fixture(path, "ordinary_v2", "openai_completion", digest)
    with pytest.raises(corpus.FixtureError, match="unknown fixture stream"):
        ordinary_view = open_package("ordinary", "openai_completion")
        try:
            ordinary_view.records("events")
        finally:
            ordinary_view.close()


def test_corrupted_bytes_never_expose_inputs(tmp_path: Path) -> None:
    source = package_path("ordinary", "openai_completion")
    digest = digest_of(source)
    damaged = tmp_path / source.name
    data = bytearray(source.read_bytes())
    data[len(data) // 2] ^= 0x20
    damaged.write_bytes(bytes(data))
    with pytest.raises(corpus.FixtureError, match="does not match expected"):
        corpus.open_fixture(damaged, "ordinary", "openai_completion", digest)
    truncated = tmp_path / "truncated.palcorpus"
    truncated.write_bytes(source.read_bytes()[:-40])
    with pytest.raises(corpus.FixtureError, match="does not match expected"):
        corpus.open_fixture(truncated, "ordinary", "openai_completion", digest)


@pytest.mark.parametrize("name", sorted(MUTATIONS))
def test_malformed_packages_are_rejected_before_exposure(name: str, tmp_path: Path) -> None:
    script, mutate = MUTATIONS[name]
    records = mutate(author_corpus.build_records(script, "openai_completion"))
    path, digest = write_package(tmp_path, script, "openai_completion", records)
    with pytest.raises(corpus.FixtureError):
        corpus.open_fixture(path, script, "openai_completion", digest)


def test_package_header_must_match_the_requested_selection(tmp_path: Path) -> None:
    path, digest = write_package(tmp_path, "restart", "openai_completion", ordinary_records())
    with pytest.raises(corpus.FixtureError, match="does not match requested"):
        corpus.open_fixture(path, "ordinary", "openai_completion", digest)


def test_bytes_payload_is_preserved_exactly(tmp_path: Path) -> None:
    wire_bytes = b'data: {"choices":[]}\n\ndata: [DONE]\n\n'
    records = replace_record(
        ordinary_records(),
        "provider_frames",
        0,
        payload={"kind": "bytes", "value": base64.b64encode(wire_bytes).decode("ascii")},
    )
    path, digest = write_package(tmp_path, "ordinary", "openai_completion", records)
    view = corpus.open_fixture(path, "ordinary", "openai_completion", digest)
    try:
        first = next(view.records("provider_frames"))
        assert first["payload"] == wire_bytes
        assert isinstance(first["payload"], bytes)
    finally:
        view.close()


def test_cursors_are_independent_and_close_invalidates_them() -> None:
    view = open_package("ordinary", "openai_completion")
    left = view.records("provider_frames")
    right = view.records("provider_frames")
    first = next(left)
    first["frame"] = 99
    first["payload"] = None
    assert next(right)["frame"] == 1
    assert next(left)["frame"] == 2
    view.close()
    view.close()
    with pytest.raises(corpus.FixtureError, match="closed"):
        view.records("ingress")
    with pytest.raises(corpus.FixtureError, match="closed"):
        next(left)


def test_long_history_uses_the_same_six_streams() -> None:
    for wire in corpus.WIRE_NAMES:
        groups = frame_groups("long_history", wire)
        assert sorted(groups) == [(1, request) for request in range(1, 34)]
        assert len(read_stream("long_history", wire, "tool_responses")) == 64
        assert len(read_stream("long_history", wire, "ingress")) == 1
        assert len(read_stream("long_history", wire, "transport_responses")) == 1


def test_adverse_scripts_carry_their_scripted_stimuli() -> None:
    expected = {
        "revoked_tool": ("revoked", "authority_check"),
        "outbox_rejection": ("outbox_rejected", "outbox_before_accept"),
        "transport_loss": ("transport", "tool_after_issue"),
    }
    for script, (fault, site) in expected.items():
        for wire in corpus.WIRE_NAMES:
            schedule = read_stream(script, wire, "schedule")
            assert [(row["fault"], row["site"]) for row in schedule] == [(fault, site)]
            assert schedule[0]["occurrence"] == 1
    for wire in corpus.WIRE_NAMES:
        assert read_stream("remote_failure", wire, "schedule") == []
        assert [row["outcome"] for row in read_stream("remote_failure", wire, "transport_responses")] == ["failed"]
        assert read_stream("stop_before_accept", wire, "transport_responses") == []
        assert read_stream("stop_before_accept", wire, "tool_responses") == []
        # A revoked body never runs, so no handler output may be published for it.
        revoked_calls = {row["call_id"] for row in read_stream("revoked_tool", wire, "tool_responses")}
        assert len(revoked_calls) == 0


def test_restart_slice_is_cut_before_the_continuation() -> None:
    for wire in corpus.WIRE_NAMES:
        groups = frame_groups("restart", wire)
        assert sorted(groups) == [(1, 1)]
        assert read_stream("restart", wire, "transport_responses") == []
        assert {row["incarnation"] for row in read_stream("restart", wire, "tool_responses")} == {1}
        assert [row["call_id"] for row in read_stream("restart", wire, "tool_responses")] == [
            author_corpus._call_id(wire, 1), author_corpus._call_id(wire, 2),
        ]
        assert read_stream("restart", wire, "ingress") and len(read_stream("restart", wire, "ingress")) == 1
        schedule = read_stream("restart", wire, "schedule")
        assert [(row["incarnation"], row["boundary"], row["occurrence"], row["fault"]) for row in schedule] == [
            (1, "accepted_round_saved", 1, None),
        ]


def test_lease_race_packages_declare_their_program_rows() -> None:
    for wire in corpus.WIRE_NAMES:
        priority = (
            read_stream("priority_and_barriers", wire, "schedule"),
            read_stream("priority_and_barriers", wire, "transport_responses"),
            sorted(frame_groups("priority_and_barriers", wire)),
        )
        assert [(row["boundary"], row["occurrence"], row["fault"]) for row in priority[0]] == [
            ("first_tool_in_flight", 1, None),
        ]
        # The mid-turn interjection is merged at the post-batch safe point: one
        # terminal reply for the one admitted turn, and no second opening.
        assert [row["reply_id"] for row in priority[1]] == ["reply:1"]
        assert priority[2] == [(1, 1), (1, 2)]

        stale = (
            read_stream("stale_teardown", wire, "schedule"),
            read_stream("stale_teardown", wire, "transport_responses"),
            sorted(frame_groups("stale_teardown", wire)),
        )
        first_turn_sends = 2
        assert [(row["boundary"], row["occurrence"], row["fault"]) for row in stale[0]] == [
            ("model_stream_open", 1 + first_turn_sends, None),
        ]
        assert [row["reply_id"] for row in stale[1]] == ["reply:1", "reply:2"]
        assert stale[2] == [(1, 1), (1, 2), (1, 3)]


@pytest.mark.parametrize(("script", "wire"), SELECTIONS)
def test_wire_frames_decode_through_production_codecs(script: str, wire: str) -> None:
    production_src = str(REPO_ROOT / "src")
    sys.path.insert(0, production_src)
    try:
        from pal.llm.ir import WireShape
        from pal.llm.shapes import anthropic_messages, openai_completion
        from pal.llm.shapes.base import ShapeContext, _JSONFrame
    except Exception:  # pragma: no cover - environment without the production source
        sys.path.remove(production_src)
        pytest.skip("production shape codecs are unavailable")
    finally:
        if sys.path and sys.path[0] == production_src:
            sys.path.remove(production_src)

    codecs = {
        "openai_completion": (openai_completion.OpenAICompletionCodec(),
                              ShapeContext(wire_shape=WireShape.OPENAI_COMPLETION, endpoint_id="e",
                                           model_id="gpt-4o-mini")),
        "anthropic_messages": (anthropic_messages.AnthropicMessagesCodec(),
                               ShapeContext(wire_shape=WireShape.ANTHROPIC_MESSAGES, endpoint_id="e",
                                            model_id="claude-3-5-sonnet")),
    }
    codec, context = codecs[wire]
    expected = expected_requests(script, wire)
    for key, frames in sorted(frame_groups(script, wire).items()):
        final = None
        for update in codec.decode(
            [_JSONFrame(sequence=frame["frame"] - 1, payload=frame["payload"]) for frame in frames], context
        ):
            final = update
        assert final is not None
        text, call_ids = expected[key]
        response = final.response
        assert response.text == text
        assert [call.call_id for call in response.tool_calls] == call_ids
        assert response.finish_reason == ("tool_calls" if call_ids else "stop")
