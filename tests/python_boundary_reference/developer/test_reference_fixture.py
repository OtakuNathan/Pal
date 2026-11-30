"""Fixture correlation cursors: send ordinals, call ids and reply bindings."""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

REFERENCE_DIR = Path(__file__).resolve().parents[3] / "experiments" / "native_core" / "reference"
if str(REFERENCE_DIR) not in sys.path:
    sys.path.insert(0, str(REFERENCE_DIR))

from reference_fixture import FixtureCorrelationError, FixtureStreams  # noqa: E402


class _View:
    def __init__(self, streams: dict[str, list[dict]]) -> None:
        self._streams = streams
        self.closed = False

    def records(self, stream: str):
        return iter(self._streams[stream])

    def close(self) -> None:
        self.closed = True


def _streams(**streams: list[dict]) -> FixtureStreams:
    base = {
        "ingress": [],
        "tool_schemas": [],
        "provider_frames": [],
        "tool_responses": [],
        "transport_responses": [],
        "schedule": [],
    }
    base.update(streams)
    return FixtureStreams(_View(base), script="ordinary", wire="openai_completion")


def _frame(**overrides: object) -> dict:
    frame = {
        "incarnation": 1,
        "request": 1,
        "frame": 1,
        "payload": {"choices": []},
        "last": True,
    }
    frame.update(overrides)
    return frame


def test_provider_group_requires_the_actual_request_ordinal() -> None:
    streams = _streams(provider_frames=[_frame()])
    assert len(streams.next_provider_group(1, 1)) == 1
    with pytest.raises(FixtureCorrelationError):
        streams.next_provider_group(1, 2)


def test_provider_group_rejects_a_neighbouring_request() -> None:
    streams = _streams(provider_frames=[_frame(request=2)])
    with pytest.raises(FixtureCorrelationError):
        streams.next_provider_group(1, 1)


def test_provider_group_requires_consecutive_frames_and_last() -> None:
    streams = _streams(
        provider_frames=[
            _frame(frame=1, last=False),
            _frame(frame=3, last=True),
        ]
    )
    with pytest.raises(FixtureCorrelationError):
        streams.next_provider_group(1, 1)


def test_provider_group_requires_a_last_frame() -> None:
    streams = _streams(provider_frames=[_frame(last=False)])
    with pytest.raises(FixtureCorrelationError):
        streams.next_provider_group(1, 1)


def test_tool_response_is_keyed_by_call_id_and_consumed_once() -> None:
    streams = _streams(
        tool_responses=[
            {"incarnation": 1, "call_id": "call-b", "outcome": "return", "value": 2},
            {"incarnation": 1, "call_id": "call-a", "outcome": "return", "value": 1},
        ]
    )
    assert streams.tool_response(1, "call-b")["value"] == 2
    assert streams.tool_response(1, "call-a")["value"] == 1
    with pytest.raises(FixtureCorrelationError):
        streams.tool_response(1, "call-a")


def test_missing_tool_response_is_a_diagnostic() -> None:
    streams = _streams(tool_responses=[])
    with pytest.raises(FixtureCorrelationError):
        streams.tool_response(1, "call-a")


def test_transport_lookup_uses_the_bound_acceptance_receipt() -> None:
    streams = _streams(
        transport_responses=[
            {"incarnation": 1, "reply_id": "reply:1", "outcome": "delivered"},
        ]
    )
    slot = streams.bind_accepted_reply(1, "reference-outbox:1:1")
    assert slot == "reply:1"
    assert streams.transport_response(1, "reference-outbox:1:1")["outcome"] == "delivered"
    with pytest.raises(FixtureCorrelationError):
        streams.transport_response(1, "reference-outbox:1:1")


def test_transport_lookup_refuses_an_unbound_receipt() -> None:
    streams = _streams(
        transport_responses=[{"incarnation": 1, "reply_id": "reply:1", "outcome": "delivered"}]
    )
    with pytest.raises(FixtureCorrelationError):
        streams.transport_response(1, "unbound")


def test_reply_slots_follow_acceptance_order_not_dispatch_order() -> None:
    streams = _streams(
        transport_responses=[
            {"incarnation": 1, "reply_id": "reply:2", "outcome": "failed", "diagnostic": "remote"},
            {"incarnation": 1, "reply_id": "reply:1", "outcome": "delivered"},
        ]
    )
    streams.bind_accepted_reply(1, "first")
    streams.bind_accepted_reply(1, "second")
    assert streams.transport_response(1, "second")["outcome"] == "failed"
    assert streams.transport_response(1, "first")["outcome"] == "delivered"


def test_duplicate_reply_binding_is_refused() -> None:
    streams = _streams()
    streams.bind_accepted_reply(1, "same")
    with pytest.raises(FixtureCorrelationError):
        streams.bind_accepted_reply(1, "same")


def test_tool_schemas_are_unique_and_read_once() -> None:
    streams = _streams(
        tool_schemas=[
            {"name": "read_fixture", "description": "d", "input_schema": {"type": "object"}},
            {"name": "read_fixture", "description": "d", "input_schema": {"type": "object"}},
        ]
    )
    with pytest.raises(FixtureCorrelationError):
        streams.tool_schemas()


def test_ingress_ends_at_stream_end_and_validates_records() -> None:
    streams = _streams(
        ingress=[
            {"message_id": "turn-1", "text": "hi", "binding": "offline://x"},
            {"message_id": "", "text": "hi", "binding": "offline://x"},
        ]
    )
    assert streams.next_ingress()["message_id"] == "turn-1"
    with pytest.raises(FixtureCorrelationError):
        streams.next_ingress()
    assert streams.next_ingress() is None


def test_restore_only_incarnation_rejects_orphan_send_rows() -> None:
    streams = _streams(provider_frames=[_frame(incarnation=2, request=1)])
    with pytest.raises(FixtureCorrelationError):
        streams.assert_no_orphan_rows(2)


def test_restore_only_incarnation_accepts_earlier_rows() -> None:
    streams = _streams(provider_frames=[_frame(incarnation=1, request=1)])
    streams.assert_no_orphan_rows(2)


def test_fixture_tool_call_ids_are_ordered_and_not_consumed() -> None:
    streams = _streams(
        tool_responses=[
            {"incarnation": 1, "call_id": "call_1", "outcome": "return", "value": 1},
            {"incarnation": 1, "call_id": "call_2", "outcome": "return", "value": 2},
        ]
    )
    assert streams.fixture_tool_call_ids(1) == ("call_1", "call_2")
    assert streams.tool_response(1, "call_1")["value"] == 1
