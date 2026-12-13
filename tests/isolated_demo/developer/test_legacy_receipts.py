"""Reject receipt mutations even when request content is unchanged."""
from copy import deepcopy

import pytest

from tests.isolated_demo.developer.audit_legacy_receipts import check_generate, check_history, check_receipts


@pytest.mark.parametrize("mutation", ["extent", "sequence", "order", "missing", "duplicate"])
def test_stop_after_submission_requires_exact_terminal(mutation):
    marks = [
        ["turn-1", 1, 1, "effect_submitted", "generate", 3, "queued"],
        ["turn-1", 1, 1, "effect_completed", "generate", 3, ["fault", "cancelled", "applied"]],
    ]
    lanes = {"provider": [["turn-1", 1, 1]], "resident": marks}
    check_generate(lanes, True)
    if mutation == "extent":
        marks[1][6][2] = "not_applied"
    elif mutation == "sequence":
        marks[1][5] = 4
    elif mutation == "order":
        marks.reverse()
    elif mutation == "missing":
        marks.pop()
    else:
        marks.append(marks[1])
    with pytest.raises(AssertionError):
        check_generate(lanes, True)


@pytest.mark.parametrize("lane,index,change", [
    ("tool", 4, "other-call"), ("tool", 6, {"value": 0}),
    ("outbox", 5, {"binding": "binding:2"}), ("outbox", 6, "changed"),
    ("delivery", 3, "failed"), ("closure", 7, "uncertain"), ("closure", 8, 0),
])
def test_receipts_preserve_identity_values_and_disposition(lane, index, change):
    new = {
        "resident": [["turn-1", 1, None, "reserved", None, None, "chat"]],
        "provider": [["turn-1", 1, 1]],
        "tool": [["turn-1", 1, 1, "result", "call", "read", {"value": False}]],
        "outbox": [["turn-1", 1, 1, "accepted", "reply", {"binding": "binding:1"}, "ok"]],
        "delivery": [["turn-1", 1, 1, "delivered", "reply", {"delivered": True}]],
        "closure": [["turn-1", 1, None, "completed", "closed", "saved", None, "applied", False]],
    }
    old = deepcopy(new)
    for name in ("tool", "outbox", "delivery"):
        old[name][0][1] = None
    old["tool"][0][6] = {"incarnation": 1, "call_id": "call", "outcome": "return", "value": {"value": False}}
    old["outbox"][0][5] = old["delivery"][0][5] = {"endpoint": "reference-offline"}
    old["closure"][0][2] = 1
    check_receipts(old, new, 1)
    new[lane][0][index] = change
    with pytest.raises(AssertionError):
        check_receipts(old, new, 1)


@pytest.mark.parametrize("mutation", ["rewrite", "truncate", "duplicate", "generation", "lost_round"])
def test_intermediate_snapshot_cannot_rewrite_a_frozen_message(mutation):
    def entry(stage, messages):
        return ["turn-1", 1, None, stage, [{"turn_id": "msg:1", "state": "active", "messages": messages}]]

    start = entry("admission", [{"text": "user"}])
    middle = entry("round", [{"text": "user"}, {"text": "tool"}])
    end = entry("round", [{"text": "user"}, {"text": "tool"}, {"text": "reply"}])
    old = {"history": [deepcopy(start)]}
    new = {"history": [start, middle, end], "provider": [["turn-1", 1, i] for i in (1, 2)]}
    check_history(old, new, "restart", None)
    if mutation == "rewrite":
        middle[4][0]["messages"][0]["text"] = "rewritten"
    elif mutation == "truncate":
        middle[4][0]["messages"].clear()
    elif mutation == "duplicate":
        middle[4] = deepcopy(start[4])
    elif mutation == "generation":
        middle[1] = 2
    else:
        new["history"].pop(1)
    with pytest.raises(AssertionError):
        check_history(old, new, "restart", None)


@pytest.mark.parametrize("mutation", ["reason", "payload", "identity", "metadata"])
def test_restart_only_marks_active_turn_interrupted(mutation):
    saved = [{"turn_id": "msg:1", "state": "active", "metadata": {}, "messages": [{"value": False}]}]
    restored = deepcopy(saved)
    restored[0].update(state="interrupted", metadata={"interrupt_reason": "resident process restart"})
    new = {"history": [[None, None, None, "restore", restored]]}
    old = deepcopy(new)
    assert check_history(old, new, "restart", saved) is None
    if mutation == "reason":
        restored[0]["metadata"]["interrupt_reason"] = "user"
    elif mutation == "payload":
        restored[0]["messages"][0]["value"] = 0
    elif mutation == "identity":
        restored[0]["turn_id"] = "other"
    else:
        restored[0]["metadata"]["unrelated"] = True
    with pytest.raises(AssertionError):
        check_history(old, new, "restart", saved)
