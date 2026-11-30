"""Public reader behaviour: verified opens, cursors, lifecycle and streaming.

The module under test is ``experiments/native_core/corpus/pal_native_corpus.py``,
consumed through the frozen ``open_fixture`` / ``FixtureView`` surface.
"""

from __future__ import annotations

import base64
import tracemalloc

import pytest

import corpus_support as support

SELECTIONS = support.SELECTIONS
STREAMS = support.STREAMS


def _published(stream: str, record: dict) -> dict:
    """The consumer shape of one stored record (payload bytes are decoded)."""
    shape = dict(record)
    if stream == "provider_frames":
        payload = record["payload"]
        shape["payload"] = (
            base64.b64decode(payload["value"]) if payload["kind"] == "bytes" else payload["value"]
        )
    return shape


@pytest.mark.parametrize(("script", "wire"), SELECTIONS)
def test_every_selection_opens_and_publishes_all_six_streams(script: str, wire: str, corpus) -> None:
    path = support.package_path(script, wire)
    view = corpus.open_fixture(path, script, wire, support.digest_of(path))
    _, stored = support.parse_package(path)
    try:
        for stream in STREAMS:
            records = list(view.records(stream))
            expected = [_published(stream, record) for tag, record in stored if tag == stream]
            assert records == expected, f"{script}/{wire}/{stream}: reader view differs from the package bytes"
            assert [list(record) for record in records] == [
                list(record) for record in expected
            ], f"{script}/{wire}/{stream}: member order differs"
    finally:
        view.close()


def test_shapes_match_the_declared_record_types(corpus) -> None:
    for script, wire in SELECTIONS:
        for stream in STREAMS:
            for record in support.stream_records(script, wire, stream):
                if stream == "ingress":
                    assert tuple(record) == ("message_id", "text", "binding")
                elif stream == "tool_schemas":
                    assert tuple(record) == ("name", "description", "input_schema")
                elif stream == "provider_frames":
                    assert tuple(record) == ("incarnation", "request", "frame", "payload", "last")
                elif stream == "tool_responses":
                    assert tuple(record) in (
                        ("incarnation", "call_id", "outcome", "value"),
                        ("incarnation", "call_id", "outcome", "error_code", "message"),
                    )
                elif stream == "transport_responses":
                    assert tuple(record) in (
                        ("incarnation", "reply_id", "outcome"),
                        ("incarnation", "reply_id", "outcome", "diagnostic"),
                    )
                else:
                    assert tuple(record) in (
                        ("incarnation", "boundary", "occurrence", "stimulus", "fault"),
                        ("incarnation", "boundary", "occurrence", "stimulus", "fault", "site", "visit"),
                    )


def test_cursors_are_independent_and_records_are_consumer_owned(corpus) -> None:
    view = support.open_committed("ordinary", "openai_completion")
    try:
        left = view.records("provider_frames")
        right = view.records("provider_frames")
        first = next(left)
        assert first["frame"] == 1
        first_payload = first["payload"]
        first["frame"] = 99
        first["payload"] = None
        first["last"] = "mutated"
        assert next(right)["frame"] == 1
        assert next(left)["frame"] == 2
        fresh = next(view.records("provider_frames"))
        assert fresh["frame"] == 1
        assert fresh["payload"] == first_payload
        # Interleaved cursors over the same stream see identical sequences.
        left = view.records("schedule")
        right = view.records("schedule")
        assert list(left) == list(right) == support.stream_records("ordinary", "openai_completion", "schedule")
    finally:
        view.close()


def test_close_is_idempotent_and_releases_every_cursor(corpus) -> None:
    view = support.open_committed("restart", "openai_completion")
    cursor = view.records("provider_frames")
    assert next(cursor)["frame"] == 1
    view.close()
    view.close()
    with pytest.raises(support.failures()):
        view.records("ingress")
    with pytest.raises(support.failures()):
        next(cursor)


def test_a_closed_view_never_lends_records_to_a_neighbour(corpus) -> None:
    first = support.open_committed("ordinary", "openai_completion")
    second = support.open_committed("ordinary", "openai_completion")
    try:
        assert len(list(first.records("tool_responses"))) == len(list(second.records("tool_responses")))
        first.close()
        assert list(second.records("tool_responses")) == support.stream_records(
            "ordinary", "openai_completion", "tool_responses"
        )
    finally:
        second.close()


def test_cursors_can_be_reopened_after_exhaustion(corpus) -> None:
    view = support.open_committed("long_history", "anthropic_messages")
    try:
        once = [record["message_id"] for record in view.records("ingress")]
        twice = [record["message_id"] for record in view.records("ingress")]
        assert once == twice
        cursor = view.records("provider_frames")
        assert len(list(cursor)) == len(support.stream_records("long_history", "anthropic_messages", "provider_frames"))
        assert len(list(cursor)) == 0
        assert list(view.records("provider_frames"))
    finally:
        view.close()


def test_reading_never_modifies_the_package(corpus) -> None:
    path = support.package_path("transport_loss", "openai_completion")
    before = (path.read_bytes(), path.stat().st_mtime_ns)
    view = corpus.open_fixture(path, "transport_loss", "openai_completion", support.digest_of(path))
    try:
        for stream in STREAMS:
            list(view.records(stream))
    finally:
        view.close()
    assert (path.read_bytes(), path.stat().st_mtime_ns) == before


def test_open_verifies_records_it_does_not_publish(tmp_path, corpus) -> None:
    """A malformed schedule or transport row still blocks the open (no partial exposure)."""
    _, records = support.parse_package(support.package_path("revoked_tool", "openai_completion"))
    for name, stream, changes in (
        ("schedule_visit", "schedule", {"visit": 0}),
        ("transport_slot", "transport_responses", {"reply_id": "reply:7"}),
    ):
        damaged = [
            (tag, {**record, **changes} if tag == stream else record) for tag, record in records
        ]
        assert damaged != records, name
        path, digest = support.write_package(tmp_path, "revoked_tool", "openai_completion", damaged)
        with pytest.raises(corpus.FixtureError):
            corpus.open_fixture(path, "revoked_tool", "openai_completion", digest)


def test_a_truncated_slice_mid_stream_is_a_diagnostic_not_end(tmp_path, corpus) -> None:
    """A read error or short slice is never reported as the verified end of a stream."""
    _, records = support.parse_package(support.package_path("ordinary", "openai_completion"))
    path, digest = support.write_package(tmp_path, "ordinary", "openai_completion", records)
    view = corpus.open_fixture(path, "ordinary", "openai_completion", digest)
    try:
        cursor = view.records("provider_frames")
        assert next(cursor)["frame"] == 1
        data = path.read_bytes()
        cut = data.rindex(b"\n", 0, len(data) // 2) + 5
        path.write_bytes(data[:cut])
        with pytest.raises(corpus.FixtureError):
            list(cursor)
    finally:
        view.close()


def test_long_package_streams_without_buffering_the_run(tmp_path, corpus) -> None:
    """A multi-megabyte slice is consumed incrementally, not loaded whole."""
    frames = 20_000
    records: list[tuple[str, dict]] = [
        ("ingress", {"message_id": "msg:1", "text": "stream it", "binding": "binding:1"}),
        ("tool_schemas", {"name": "note_read", "description": "", "input_schema": {"type": "object"}}),
    ]
    for number in range(1, frames + 1):
        records.append((
            "provider_frames",
            {
                "incarnation": 1,
                "request": 1,
                "frame": number,
                "payload": {"kind": "json", "value": {"n": number}},
                "last": number == frames,
            },
        ))
    path, digest = support.write_package(tmp_path, "long_history", "openai_completion", records)
    size = path.stat().st_size
    assert size > 2_000_000, f"fixture too small to prove streaming: {size} bytes"

    view = corpus.open_fixture(path, "long_history", "openai_completion", digest)
    try:
        tracemalloc.start()
        cursor = view.records("provider_frames")
        first = next(cursor)
        _, first_peak = tracemalloc.get_traced_memory()
        tracemalloc.stop()
        assert first["frame"] == 1
        assert first_peak < 256 * 1024, f"first record cost {first_peak} bytes for a {size}-byte package"

        tracemalloc.start()
        seen = sum(1 for _ in view.records("provider_frames"))
        _, peak = tracemalloc.get_traced_memory()
        tracemalloc.stop()
        assert seen == frames
        assert peak < 1024 * 1024, f"full stream cost {peak} bytes for a {size}-byte package"
    finally:
        view.close()
