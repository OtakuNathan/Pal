"""Reject receipt mutations even when request content is unchanged."""
from copy import deepcopy

import pytest

from tests.isolated_demo.developer.audit_legacy_receipts import check_generate, check_history, check_messages, check_receipts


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


@pytest.mark.parametrize("mutation", [
    "text", "kind", "item", "replay", "timestamp", "identity", "duplicate", "scope",
])
def test_checkpoint_messages_preserve_payload_and_local_links(mutation):
    old_id = "0efb20f8-d514-4c1e-8ba6-7a50a800c39e"
    new_id = "543d281a-78c3-4006-bf6a-b0e7797eaada"

    def checkpoint(uid, second, native):
        message = {
            "role": "assistant", "semantic_kind": "assistant_reply", "message_id": uid,
            "parts": [{"text": "done"}], "replay": {"payload": {"content": "done"}},
            "metadata": {"committed_items": [{"item_id": uid + ":0"}],
                         "conversation_timestamp": f"2026-01-01T00:00:0{second}+00:00"},
        }
        if native:
            message["parts"][0]["kind"] = "text"
        else:
            message["instruction_scope"] = "persistent"
        turn = {"turn_id": "msg:1", "messages": [message]}
        return {"history": [["turn-1", 1, None, "close", [turn]]]}, message

    old, source = checkpoint(old_id, 1, False)
    new, target = checkpoint(new_id, 2, True)
    identities = ({}, {})
    assert check_messages(old, new, identities) == 1
    if mutation == "text":
        target["parts"][0]["text"] = "lost"
    elif mutation == "kind":
        target["parts"][0]["kind"] = "tool_call"
    elif mutation == "item":
        target["metadata"]["committed_items"][0]["item_id"] = new_id + ":1"
    elif mutation == "replay":
        target["replay"]["payload"]["content"] = "lost"
    elif mutation == "timestamp":
        new, _ = checkpoint(new_id, 3, True)
    elif mutation == "identity":
        new, _ = checkpoint(old_id, 2, True)
    elif mutation == "duplicate":
        for run in (old, new):
            messages = run["history"][0][4][0]["messages"]
            messages.append(deepcopy(messages[0]))
    else:
        source["instruction_scope"] = "temporary"
    with pytest.raises(AssertionError):
        check_messages(old, new, identities)


@pytest.mark.parametrize("mutation", ["none", "extra", "count", "field", "truncated", "invalid", "stderr"])
def test_pinned_projection_requires_only_reviewed_prompt_differences(mutation):
    from tests.isolated_demo.developer.accept_legacy_matrix import check_projection

    lines = [
        "observable projection: DIFFERENCE",
        "difference: incarnation 1 provider #1[2][1].messages[0].content (value) x2",
        "difference: incarnation 1 provider #1[3][0].content (value) x2",
        "scope: provider",
        "not compared: trace",
    ]
    if mutation == "extra":
        lines.insert(3, "difference: incarnation 1 tool #1")
    if mutation == "count":
        lines[2] = lines[2].replace("x2", "x3")
    if mutation == "field":
        lines[1] = lines[1].replace("messages[0]", "messages[1]")
    if mutation == "truncated":
        lines[-1] = "differences truncated"
    row = dict(script="ordinary", wire="openai_completion", strict_code=1,
               code=2 if mutation == "invalid" else 1, out="\n".join(lines),
               err="invalid evidence" if mutation == "stderr" else "")
    if mutation == "none":
        check_projection(row)
    else:
        with pytest.raises(ValueError):
            check_projection(row)


@pytest.mark.parametrize("mutation", ["none", "position", "status", "call", "details", "retry", "ok"])
def test_uncertain_receipt_requires_exact_original_effect_and_call(mutation):
    from tests.isolated_demo.developer.audit_legacy_receipts import add_expected_recovery

    message = "tool issue lost its confirmation; do not repeat the effect"
    suffix = ('\n\nTool result metadata: {"effect":"unknown","error_code":"transport",'
              '"kind":"failed","retry":"reconcile_first"}')
    receipt = {
        "kind": "tool_result", "name": "note_read", "call_id": "call_2", "ok": False,
        "effect": "unknown", "status": "transport", "content": message + suffix,
        "structured": {"kind": "failed", "effect": "unknown", "error_code": "transport",
                       "llm_text": message, "retry": "reconcile_first", "recovery_hint": ""},
    }
    if mutation == "none":
        add_expected_recovery("transport_loss", 3, receipt)
        hint = "Check the operation's actual state before retrying. If it cannot be verified, stop and ask the user."
        assert receipt["content"] == message + "\n" + hint + suffix
        assert receipt["structured"]["recovery_hint"] == hint
        return
    if mutation == "status":
        receipt["status"] = "rejected"
    if mutation == "call":
        receipt["call_id"] = "call_1"
    if mutation == "details":
        receipt["structured"]["effect"] = "applied"
    if mutation == "retry":
        receipt["structured"]["retry"] = "safe"
    if mutation == "ok":
        receipt["ok"] = True
    with pytest.raises(AssertionError):
        add_expected_recovery("transport_loss", 1 if mutation == "position" else 3, receipt)
