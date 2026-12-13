"""Reject receipt mutations even when request content is unchanged."""
from copy import deepcopy

import pytest

from tests.isolated_demo.developer.audit_legacy_receipts import check_generate, check_receipts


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
