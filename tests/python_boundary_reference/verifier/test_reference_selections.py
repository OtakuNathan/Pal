"""The remaining verified selections the child must replay.

``main`` runs the selected replay; only a restart replay publishes
``restart-ready.v1`` and waits. ``priority_and_barriers`` and
``stale_teardown`` are ordinary verified selections with committed packages
(``lease_races``), and ``long_history`` is the long comparable fixture, so each
must drive the resident and finalize reference evidence instead of refusing.
"""
from __future__ import annotations

from .conftest import marks, run_child, stages


def test_long_history_replays_every_round(tmp_path):
    run = run_child("long_history", "openai_completion", tmp_path, timeout=300.0)
    assert run.returncode == 0, run.stderr
    assert run.complete

    assert len(run.lanes("provider")) == 33
    tool = run.lanes("tool")
    issues = [record for record in tool if record[3] == "issue"]
    results = [record for record in tool if record[3] == "result"]
    assert len(issues) == 64
    assert len(results) == 64
    assert [record[4] for record in issues] == [record[4] for record in results]

    assert stages(run, "outbox") == ["accepted"]
    assert stages(run, "delivery") == ["delivered"]
    assert "point_saved" in marks(run)


def test_priority_and_barriers_is_replayed_not_refused(tmp_path):
    run = run_child("priority_and_barriers", "openai_completion", tmp_path)
    assert "no comparison was attempted" not in run.stderr
    assert run.returncode == 0, run.stderr
    assert run.complete
    assert run.header["script"] == "priority_and_barriers"

    assert len(run.lanes("provider")) == 2, "one provider observation per fixture request group"
    tool = run.lanes("tool")
    assert [(record[3], record[4]) for record in tool] == [
        ("issue", "call_1"),
        ("result", "call_1"),
    ]
    # The queued interjection is merged at the post-batch safe point of the same
    # turn: one terminal reply and no second opening or reply slot.
    assert stages(run, "outbox") == ["accepted"], stages(run, "outbox")
    assert stages(run, "delivery") == ["delivered"]
    refusals = [
        record
        for record in run.lanes("resident")
        if record[3] == "admission_refused"
    ]
    assert any("barrier" in str(record[6]) for record in refusals), refusals


def test_stale_teardown_is_replayed_not_refused(tmp_path):
    run = run_child("stale_teardown", "openai_completion", tmp_path)
    assert "no comparison was attempted" not in run.stderr
    assert run.returncode == 0, run.stderr
    assert run.complete
    assert run.header["script"] == "stale_teardown"

    assert len(run.lanes("provider")) == 3
    tool = run.lanes("tool")
    assert [(record[3], record[4]) for record in tool] == [
        ("issue", "call_1"),
        ("result", "call_1"),
        ("issue", "call_2"),
        ("result", "call_2"),
    ]
    assert stages(run, "outbox") == ["accepted", "accepted"]
    assert stages(run, "delivery") == ["delivered", "delivered"]
    # The delayed old receipt must be observed as stale, not as successor work.
    assert "stale" in marks(run), marks(run)
    stale = [record for record in run.lanes("resident") if record[3] == "stale"][0]
    presented = stale[6][1]
    assert stale[0] == presented[0] and stale[1] == presented[2], (
        "the stale mark's subject must be the presented receipt identity"
    )
    for record in run.lanes("resident"):
        if record[3] == "released":
            assert record[6] in {"chat", "background"}, record
