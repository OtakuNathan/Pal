"""Scripted fault ends of the reference replay.

Each committed fixture declares which records the actual production run may
consume. ``adverse_effects`` requires: a revoked tool never runs, an outbox
rejection has no local acceptance and no remote outcome, a remote failure may
follow an accepted local reply, and transport loss after issue keeps the
uncertainty without a duplicate invocation or a fabricated success.
"""
from __future__ import annotations

from .conftest import marks, run_child, stages


def test_revoked_tool_is_refused_at_the_authority_check(tmp_path):
    run = run_child("revoked_tool", "openai_completion", tmp_path)
    assert run.returncode == 0, run.stderr
    assert run.complete

    assert len(run.lanes("provider")) == 2
    tool = run.lanes("tool")
    assert [(record[3], record[4]) for record in tool] == [
        ("issue", "call_1"),
        ("fault", "call_1"),
    ]
    fault = tool[1][6]
    assert fault["stage"] == "authority_check"
    assert fault["fault"] == "revoked"

    assert stages(run, "outbox") == ["accepted"]
    assert stages(run, "delivery") == ["delivered"]
    assert "point_saved" in marks(run)


def test_outbox_rejection_has_no_local_acceptance_or_delivery(tmp_path):
    run = run_child("outbox_rejection", "openai_completion", tmp_path)
    assert run.returncode == 0, run.stderr
    assert run.complete

    assert run.lanes("tool") == []
    outbox = run.lanes("outbox")
    assert [record[3] for record in outbox] == ["rejected"]
    assert outbox[0][4] is None, "a rejected reply has no accepted receipt id"
    assert outbox[0][6], "the rejected text must be recorded"
    assert run.lanes("delivery") == [], "missing local acceptance is not a delivery event"
    assert "point_saved" in marks(run)
    assert run.lanes("closure")[-1][3] == "completed"


def test_remote_failure_follows_local_acceptance(tmp_path):
    run = run_child("remote_failure", "openai_completion", tmp_path)
    assert run.returncode == 0, run.stderr
    assert run.complete

    outbox = run.lanes("outbox")
    delivery = run.lanes("delivery")
    assert stages(run, "outbox") == ["accepted"]
    assert stages(run, "delivery") == ["failed"]
    assert outbox[0][4] == delivery[0][4]
    assert "local_reply_accepted" in marks(run)


def test_transport_loss_keeps_uncertainty_without_duplicate_invocation(tmp_path):
    run = run_child("transport_loss", "openai_completion", tmp_path)
    assert run.returncode == 0, run.stderr
    assert run.complete

    assert len(run.lanes("provider")) == 1, "the fixture declares one model send"

    tool = run.lanes("tool")
    issues = [record[4] for record in tool if record[3] == "issue"]
    assert issues, "the authorized call must be issued"
    assert len(issues) == len(set(issues)), f"a call was invoked twice: {issues}"
    assert set(issues) <= {"call_1", "call_2"}
    assert not [record for record in tool if record[3] == "result"], (
        "the fixture declares no tool body for this replay"
    )
    for call_id in issues:
        outcomes = [
            record[3]
            for record in tool
            if record[4] == call_id and record[3] in {"result", "fault"}
        ]
        assert outcomes, f"the observed uncertainty for {call_id} is not recorded"

    assert run.lanes("outbox") == [], "transport loss cannot produce an accepted reply"
    assert run.lanes("delivery") == []
