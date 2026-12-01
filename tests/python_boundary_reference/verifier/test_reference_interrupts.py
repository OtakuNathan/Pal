"""Cooperative interrupt replays.

``cooperative_stop``/``interrupt_boundary``: an interrupt before acceptance
issues no tool and closes the discarded draft; after acceptance the whole
ordered batch is drained with real results and the turn closes interrupted
without a further model request. Both committed fixtures declare exactly one
provider request group and no transport response, so a second model send or a
queued reply is a divergence, not a lenient pass.
"""
from __future__ import annotations

from .conftest import run_child, stages


def test_stop_before_accept_discards_the_unaccepted_draft(tmp_path):
    run = run_child("stop_before_accept", "openai_completion", tmp_path)
    assert run.returncode == 0, run.stderr
    assert run.complete

    assert len(run.lanes("provider")) == 1, "the interrupted stream must not be re-requested"
    assert run.lanes("tool") == [], "no tool may be issued before acceptance"
    assert run.lanes("outbox") == []
    assert run.lanes("delivery") == []

    closure = run.lanes("closure")
    assert closure and closure[-1][3] == "interrupted", closure


def test_stop_after_accept_drains_the_ordered_batch_then_closes(tmp_path):
    run = run_child("stop_after_accept", "openai_completion", tmp_path)
    assert run.returncode == 0, run.stderr
    assert run.complete

    assert len(run.lanes("provider")) == 1, "an accepted batch must not request another generation"
    tool = run.lanes("tool")
    assert [(record[3], record[4], record[5]) for record in tool] == [
        ("issue", "call_1", "note_read"),
        ("result", "call_1", "note_read"),
        ("issue", "call_2", "note_read"),
        ("result", "call_2", "note_read"),
    ]

    assert run.lanes("outbox") == [], stages(run, "outbox")
    assert run.lanes("delivery") == []
    closure = run.lanes("closure")
    assert closure and closure[-1][3] == "interrupted", closure
