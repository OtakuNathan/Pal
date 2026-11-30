"""Rejections: every malformed slice fails before a record is exposed.

Each case re-encodes the committed ``ordinary``/``openai_completion`` records
(or raw bytes) into a package whose *own* digest matches its file name, so the
reader must reject on structure, discriminants and correlations, not merely on
the content address. A rejection is always a diagnostic exception, never EOF.
"""

from __future__ import annotations

import copy
from typing import Any

import pytest

import corpus_support as support

BASE = ("ordinary", "openai_completion")


def _records() -> list[tuple[str, dict[str, Any]]]:
    _, stored = support.parse_package(support.package_path(*BASE))
    return copy.deepcopy(stored)


def _positions(records: list[tuple[str, dict[str, Any]]], stream: str) -> list[int]:
    return [index for index, (tag, _) in enumerate(records) if tag == stream]


def _edit(records: list[tuple[str, dict[str, Any]]], stream: str, index: int, **changes: Any):
    position = _positions(records, stream)[index]
    records[position] = (stream, {**records[position][1], **changes})
    return records


def _drop_member(records, stream: str, index: int, member: str):
    position = _positions(records, stream)[index]
    record = dict(records[position][1])
    record.pop(member)
    records[position] = (stream, record)
    return records


def _reorder_members(records, stream: str, index: int, order: tuple[str, ...]):
    position = _positions(records, stream)[index]
    record = records[position][1]
    records[position] = (stream, {key: record[key] for key in order})
    return records


def _gap_request(records):
    position = _positions(records, "provider_frames")[-1]
    records[position] = ("provider_frames", {**records[position][1], "request": 3})
    return records


def _incarnation_gap(records):
    position = _positions(records, "provider_frames")[-1]
    records[position] = ("provider_frames", {**records[position][1], "incarnation": 3})
    return records


def _frames_after_last(records):
    frames = [records[position][1] for position in _positions(records, "provider_frames")]
    first_last = min(
        index for index, frame in enumerate(frames) if frame["last"]
    )
    return _edit(records, "provider_frames", first_last, last=False)


def _two_last_flags(records):
    frames = [records[position][1] for position in _positions(records, "provider_frames")]
    final = len(frames) - 1
    return _edit(records, "provider_frames", final - 1, last=True)


def _frame_ordinal_start(records):
    return _edit(records, "provider_frames", 0, frame=2)


def _frame_ordinal_skip(records):
    return _edit(records, "provider_frames", 2, frame=9)


def _duplicate_schema(records):
    return _edit(records, "tool_schemas", 1, name=records[_positions(records, "tool_schemas")[0]][1]["name"])


def _duplicate_tool_response(records):
    position = _positions(records, "tool_responses")[0]
    return records + [records[position]]


def _unknown_tool_outcome(records):
    return _edit(records, "tool_responses", 0, outcome="settled")


def _tool_response_missing_value(records):
    return _drop_member(records, "tool_responses", 0, "value")


def _reply_zero(records):
    return _edit(records, "transport_responses", 0, reply_id="reply:0")


def _reply_leading_zero(records):
    return _edit(records, "transport_responses", 0, reply_id="reply:01")


def _reply_slot_gap(records):
    return _edit(records, "transport_responses", 0, reply_id="reply:2")


def _delivered_with_diagnostic(records):
    return _edit(records, "transport_responses", 0, diagnostic="should not be here")


def _failed_without_diagnostic(records):
    return _edit(records, "transport_responses", 0, outcome="failed")


def _unknown_delivery_outcome(records):
    return _edit(records, "transport_responses", 0, outcome="maybe")


def _transport_incarnation_regression(records):
    return records + [
        ("transport_responses", {"incarnation": 0, "reply_id": "reply:1", "outcome": "delivered"}),
    ]


def _unknown_stream_tag(records):
    return records + [("events", {"kind": "extra"})]


def _stream_out_of_order(records):
    transport = [position for position in _positions(records, "transport_responses")]
    first = transport[0]
    moved = records.pop(first)
    tool_first = _positions(records, "tool_responses")[0]
    return records[:tool_first] + [moved] + records[tool_first:]


def _stimulus_mismatch(records):
    return records + [
        ("schedule", {"incarnation": 1, "boundary": "accepted_round_saved", "occurrence": 1,
                      "stimulus": "restart", "fault": None}),
    ]


def _occurrence_regression(records):
    return records + [
        ("schedule", {"incarnation": 1, "boundary": "delivery_pending", "occurrence": 2, "stimulus": "ordinary",
                      "fault": None}),
        ("schedule", {"incarnation": 1, "boundary": "delivery_pending", "occurrence": 1, "stimulus": "ordinary",
                      "fault": None}),
    ]


def _fault_step_without_site(records):
    return records + [
        ("schedule", {"incarnation": 1, "boundary": "delivery_pending", "occurrence": 1, "stimulus": "ordinary",
                      "fault": "revoked", "visit": 1}),
    ]


def _rendezvous_with_site(records):
    return records + [
        ("schedule", {"incarnation": 1, "boundary": "delivery_pending", "occurrence": 1, "stimulus": "ordinary",
                      "fault": None, "site": "authority_check"}),
    ]


def _unknown_fault(records):
    return records + [
        ("schedule", {"incarnation": 1, "boundary": "delivery_pending", "occurrence": 1, "stimulus": "ordinary",
                      "fault": "exploded", "site": "authority_check", "visit": 1}),
    ]


def _payload_unknown_tag(records):
    position = _positions(records, "provider_frames")[0]
    payload = records[position][1]["payload"]
    return _edit(records, "provider_frames", 0, payload={"kind": "text", "value": payload["value"]})


def _payload_bad_base64(records):
    return _edit(records, "provider_frames", 0, payload={"kind": "bytes", "value": "not*base64!"})


def _payload_bad_base64_value(records):
    return _edit(records, "provider_frames", 0, payload={"kind": "bytes", "value": 7})


def _payload_not_tagged(records):
    return _edit(records, "provider_frames", 0, payload=["a", "list"])


def _ingress_extra_member(records):
    position = _positions(records, "ingress")[0]
    record = dict(records[position][1])
    record["role"] = "user"
    records[position] = ("ingress", record)
    return records


def _ingress_blank_text(records):
    return _edit(records, "ingress", 0, text="   ")


def _ingress_member_order(records):
    return _reorder_members(records, "ingress", 0, ("message_id", "binding", "text"))


def _incarnation_zero(records):
    return _edit(records, "provider_frames", 0, incarnation=0)


def _incarnation_bool(records):
    return _edit(records, "provider_frames", 0, incarnation=True)


def _frame_bool(records):
    return _edit(records, "provider_frames", 1, frame=True)


def _last_not_bool(records):
    return _edit(records, "provider_frames", 1, last="true")


CASES: dict[str, Any] = {
    "ingress_extra_member": _ingress_extra_member,
    "ingress_blank_text": _ingress_blank_text,
    "ingress_member_order": _ingress_member_order,
    "incarnation_zero": _incarnation_zero,
    "incarnation_bool": _incarnation_bool,
    "frame_bool": _frame_bool,
    "last_not_bool": _last_not_bool,
    "frame_ordinal_start": _frame_ordinal_start,
    "frame_ordinal_skip": _frame_ordinal_skip,
    "frames_after_last": _frames_after_last,
    "two_last_flags": _two_last_flags,
    "request_gap": _gap_request,
    "incarnation_gap": _incarnation_gap,
    "duplicate_schema": _duplicate_schema,
    "duplicate_tool_response": _duplicate_tool_response,
    "unknown_tool_outcome": _unknown_tool_outcome,
    "tool_response_missing_value": _tool_response_missing_value,
    "reply_zero": _reply_zero,
    "reply_leading_zero": _reply_leading_zero,
    "reply_slot_gap": _reply_slot_gap,
    "delivered_with_diagnostic": _delivered_with_diagnostic,
    "failed_without_diagnostic": _failed_without_diagnostic,
    "unknown_delivery_outcome": _unknown_delivery_outcome,
    "transport_incarnation_regression": _transport_incarnation_regression,
    "unknown_stream_tag": _unknown_stream_tag,
    "stream_out_of_order": _stream_out_of_order,
    "stimulus_mismatch": _stimulus_mismatch,
    "occurrence_regression": _occurrence_regression,
    "fault_step_without_site": _fault_step_without_site,
    "rendezvous_with_site": _rendezvous_with_site,
    "unknown_fault": _unknown_fault,
    "payload_unknown_tag": _payload_unknown_tag,
    "payload_not_tagged": _payload_not_tagged,
}


RESTART = ("restart", "openai_completion")


def _restart_records() -> list[tuple[str, dict[str, Any]]]:
    _, stored = support.parse_package(support.package_path(*RESTART))
    return copy.deepcopy(stored)


def _insert_after_stream(records, stream: str, record: dict) -> list[tuple[str, dict]]:
    """Insert inside the stream's own block, so only the content rule can reject it."""
    last = max(index for index, (tag, _) in enumerate(records) if tag == stream)
    return records[: last + 1] + [(stream, record)] + records[last + 1:]


def _insert_before_stream(records, anchor: str, tag: str, record: dict) -> list[tuple[str, dict]]:
    first = min(index for index, (name, _) in enumerate(records) if name == anchor)
    return records[:first] + [(tag, record)] + records[first:]


def _restart_post_cut_send(records):
    return _insert_after_stream(records, "provider_frames", {
        "incarnation": 1, "request": 2, "frame": 1,
        "payload": {"kind": "json", "value": {"choices": []}}, "last": True,
    })


def _restart_restored_send(records):
    return _insert_after_stream(records, "provider_frames", {
        "incarnation": 2, "request": 1, "frame": 1,
        "payload": {"kind": "json", "value": {"choices": []}}, "last": True,
    })


def _restart_transport_row(records):
    return _insert_before_stream(records, "schedule", "transport_responses", {
        "incarnation": 1, "reply_id": "reply:1", "outcome": "delivered",
    })


def _restart_restored_tool_response(records):
    return _insert_after_stream(records, "tool_responses", {
        "incarnation": 2, "call_id": "call_3", "outcome": "return", "value": {},
    })


def _restart_restored_schedule(records):
    return _insert_after_stream(records, "schedule", {
        "incarnation": 2, "boundary": "accepted_round_saved", "occurrence": 1,
        "stimulus": "restart", "fault": None,
    })


# (mutation, diagnostic fragment) for the `restart` slice cut at accepted_round_saved.
RESTART_CUTS = {
    "post_cut_send": (_restart_post_cut_send, "post-cut send"),
    "restored_send": (_restart_restored_send, "restore-only"),
    "transport_row": (_restart_transport_row, "transport response"),
    "restored_tool_response": (_restart_restored_tool_response, "restore-only"),
    "restored_schedule": (_restart_restored_schedule, "restore-only"),
}


@pytest.mark.parametrize("name", sorted(RESTART_CUTS))
def test_restart_slice_cut_is_enforced(name: str, tmp_path, corpus) -> None:
    """interrupted_restart stops at the durable round boundary: no post-cut rows."""
    mutate, fragment = RESTART_CUTS[name]
    records = mutate(_restart_records())
    path, digest = support.write_package(tmp_path, *RESTART, records)
    with pytest.raises(corpus.FixtureError, match=fragment) as raised:
        corpus.open_fixture(path, *RESTART, digest)
    assert str(raised.value)


@pytest.mark.parametrize("name", sorted(CASES))
def test_malformed_slice_is_rejected_before_exposure(name: str, tmp_path, corpus) -> None:
    records = CASES[name](_records())
    path, digest = support.write_package(tmp_path, *BASE, records)
    with pytest.raises(corpus.FixtureError) as raised:
        corpus.open_fixture(path, *BASE, digest)
    assert str(raised.value), f"{name}: diagnostic carries no message"


def test_a_byte_payload_never_decodes_into_a_record(tmp_path, corpus) -> None:
    """An undecodable byte payload is a diagnostic, never a served payload."""
    for name, mutate in (("base64", _payload_bad_base64), ("value_type", _payload_bad_base64_value)):
        records = mutate(_records())
        path, digest = support.write_package(tmp_path, *BASE, records)
        view = corpus.open_fixture(path, *BASE, digest)
        try:
            with pytest.raises(corpus.FixtureError):
                list(view.records("provider_frames"))
        finally:
            view.close()


def test_selection_header_mismatch_is_rejected(tmp_path, corpus) -> None:
    _, restart = support.parse_package(support.package_path("restart", "openai_completion"))
    data = support.encode_package("restart", "openai_completion", restart)
    path, digest = support.write_package(
        tmp_path, "ordinary", "openai_completion", [], data=data
    )
    with pytest.raises(corpus.FixtureError, match="does not match"):
        corpus.open_fixture(path, "ordinary", "openai_completion", digest)


def test_header_schema_is_enforced(tmp_path, corpus) -> None:
    records = _records()
    for name, mutate in {
        "format": lambda header: {**header, "format": 2},
        "streams": lambda header: {**header, "streams": list(reversed(support.STREAMS))},
        "extra_member": lambda header: {**header, "generator": "second"},
    }.items():
        header = {"format": 1, "script": BASE[0], "wire": BASE[1], "streams": list(support.STREAMS)}
        tampered = mutate(header)
        lines = [support.MAGIC + "\t" + support.dumps(tampered)]
        lines.extend(tag + "\t" + support.dumps(record) for tag, record in records)
        data = ("\n".join(lines) + "\n").encode("utf-8")
        path, digest = support.write_package(tmp_path, *BASE, [], data=data)
        with pytest.raises(corpus.FixtureError) as raised:
            corpus.open_fixture(path, *BASE, digest)
        assert str(raised.value), name


def test_empty_and_header_only_slices_are_rejected(tmp_path, corpus) -> None:
    empty = support.write_package(tmp_path, *BASE, [], data=b"")
    with pytest.raises(corpus.FixtureError):
        corpus.open_fixture(empty[0], *BASE, empty[1])
    header_only = support.write_package(tmp_path, *BASE, [])
    with pytest.raises(corpus.FixtureError, match="no ingress"):
        corpus.open_fixture(header_only[0], *BASE, header_only[1])


def test_unterminated_last_line_is_rejected(tmp_path, corpus) -> None:
    source = support.package_path(*BASE).read_bytes()
    data = source.rstrip(b"\n")
    path, digest = support.write_package(tmp_path, *BASE, [], data=data)
    with pytest.raises(corpus.FixtureError, match="LF"):
        corpus.open_fixture(path, *BASE, digest)


def test_non_utf8_slice_is_rejected(tmp_path, corpus) -> None:
    source = support.package_path(*BASE).read_bytes()
    data = source.replace(b"Please read", b"Ple\xffase read", 1)
    assert data != source
    path, digest = support.write_package(tmp_path, *BASE, [], data=data)
    with pytest.raises(corpus.FixtureError, match="UTF-8"):
        corpus.open_fixture(path, *BASE, digest)


def test_digest_and_path_preconditions_are_diagnostic(tmp_path, corpus) -> None:
    path = support.package_path(*BASE)
    digest = support.digest_of(path)
    with pytest.raises(corpus.FixtureError, match="does not match expected"):
        corpus.open_fixture(path, *BASE, "0" * 64)
    with pytest.raises(corpus.FixtureError, match="lowercase hex"):
        corpus.open_fixture(path, *BASE, digest.upper())
    with pytest.raises(corpus.FixtureError, match="missing or not a regular file"):
        corpus.open_fixture(tmp_path / "absent.palcorpus", *BASE, digest)
    with pytest.raises(corpus.FixtureError, match="missing or not a regular file"):
        corpus.open_fixture(tmp_path, *BASE, digest)
    with pytest.raises(corpus.FixtureError, match="unknown replay script"):
        corpus.open_fixture(path, "ordinary_v2", BASE[1], digest)
    with pytest.raises(corpus.FixtureError, match="unknown wire"):
        corpus.open_fixture(path, BASE[0], "gemini", digest)
