"""Schedule correlation and fault-visit semantics of the reference child."""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

REFERENCE_DIR = Path(__file__).resolve().parents[3] / "experiments" / "native_core" / "reference"
if str(REFERENCE_DIR) not in sys.path:
    sys.path.insert(0, str(REFERENCE_DIR))

from reference_schedule import Schedule, ScheduleError  # noqa: E402


def _row(**overrides: object) -> dict[str, object]:
    row = {
        "incarnation": 1,
        "boundary": "model_stream_open",
        "occurrence": 1,
        "stimulus": "ordinary",
        "fault": None,
    }
    row.update(overrides)
    return row


def test_reaches_fire_at_their_occurrence_once() -> None:
    schedule = Schedule([_row(occurrence=2)], script="ordinary")
    assert schedule.reach("model_stream_open", 1) == ()
    fired = schedule.reach("model_stream_open", 1)
    assert len(fired) == 1
    assert schedule.reach("model_stream_open", 1) == ()
    schedule.assert_consumed(1)


def test_occurrence_counters_are_per_incarnation_and_boundary() -> None:
    schedule = Schedule([_row(occurrence=1)], script="ordinary")
    assert schedule.reach("model_stream_open", 2) == ()
    assert len(schedule.reach("model_stream_open", 1)) == 1


def test_repeated_stimuli_are_distinct_rows() -> None:
    schedule = Schedule(
        [
            _row(boundary="first_tool_in_flight", stimulus="stop_after_accept"),
            _row(boundary="first_tool_in_flight", stimulus="stop_after_accept"),
        ],
        script="stop_after_accept",
    )
    assert len(schedule.reach("first_tool_in_flight", 1)) == 2


def test_armed_fault_fires_at_the_named_visit_after_trigger() -> None:
    schedule = Schedule(
        [
            _row(
                fault="revoked",
                site="authority_check",
                visit=2,
                boundary="first_tool_in_flight",
                stimulus="revoked_tool",
            )
        ],
        script="revoked_tool",
    )
    schedule.reach("first_tool_in_flight", 1)
    assert schedule.fault_for("authority_check", 1) is None
    assert schedule.fault_for("authority_check", 1) == "revoked"
    assert schedule.fault_for("authority_check", 1) is None
    schedule.assert_consumed(1)


def test_fault_is_not_visible_before_its_trigger() -> None:
    schedule = Schedule(
        [
            _row(
                fault="transport",
                site="tool_after_issue",
                visit=1,
                boundary="model_stream_open",
                stimulus="transport_loss",
            )
        ],
        script="transport_loss",
    )
    assert schedule.fault_for("tool_after_issue", 1) is None
    schedule.reach("model_stream_open", 1)
    assert schedule.fault_for("tool_after_issue", 1) == "transport"


def test_mismatched_stimulus_is_rejected() -> None:
    with pytest.raises(ScheduleError):
        Schedule([_row(stimulus="remote_failure")], script="ordinary")


@pytest.mark.parametrize(
    "row",
    [
        _row(incarnation=0),
        _row(occurrence=-1),
        _row(boundary="unknown_gate"),
        _row(fault="revoked", site="unknown_site", visit=1),
        _row(fault="unknown_fault", site="authority_check", visit=1),
        _row(fault="revoked", site="authority_check", visit=0),
        _row(fault="revoked", site="authority_check"),
    ],
)
def test_malformed_rows_are_rejected(row: dict[str, object]) -> None:
    with pytest.raises(ScheduleError):
        Schedule([row], script="ordinary")


def test_unreached_row_fails_the_run() -> None:
    schedule = Schedule([_row()], script="ordinary")
    with pytest.raises(ScheduleError):
        schedule.assert_consumed(1)


def test_untaken_armed_fault_fails_the_run() -> None:
    schedule = Schedule(
        [
            _row(
                fault="transport",
                site="tool_after_issue",
                visit=1,
                stimulus="transport_loss",
            )
        ],
        script="transport_loss",
    )
    schedule.reach("model_stream_open", 1)
    with pytest.raises(ScheduleError):
        schedule.assert_consumed(1)
