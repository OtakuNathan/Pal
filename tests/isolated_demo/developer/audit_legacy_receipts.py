"""Cross-check the pinned offline matrix from Generate to close, without editing either trace."""
from __future__ import annotations

import argparse
from collections import Counter
from copy import deepcopy
from datetime import datetime
import json
from pathlib import Path
from uuid import UUID

from tests.isolated_demo.developer.audit_legacy_provider import RECOVERY, audit as audit_requests, recovery_text


def exact(expected, actual):
    assert json.dumps(expected, sort_keys=True, allow_nan=False) == json.dumps(actual, sort_keys=True, allow_nan=False)


def check_generate(lanes, cancelled):
    """Join real provider records with both resident marks by effect identity."""
    marks = iter(r for r in lanes["resident"] if r[4] == "generate")
    if cancelled:
        assert len(lanes["provider"]) == 1
    for request in lanes["provider"]:
        start = next(marks, None)
        end = next(marks, None)
        assert start and end
        exact([request[0], request[2]], [start[0], start[2]])
        assert start[3] == "effect_submitted" and start[6] == "queued"
        terminal = ["fault", "cancelled", "applied"] if cancelled else "ok"
        exact([*start[:3], "effect_completed", "generate", start[5], terminal], end)
    assert next(marks, None) is None


def check_receipts(old, new, incarnation):
    """Account for the concrete DTOs of the two offline endpoints."""
    reservations = [r for r in new["resident"] if r[3] == "reserved"]
    exact([r for r in old["resident"] if r[3] == "reserved"], reservations)
    owners = {r[0]: r[1] for r in reservations}
    assert len(owners) == len(reservations)
    rounds = {}
    for turn, generation, number, *_ in new["provider"]:
        exact(owners[turn], generation)
        rounds[turn] = number
    for lane in ("tool", "outbox", "delivery", "closure"):
        for source, actual in zip(old[lane], new[lane], strict=True):
            expected = deepcopy(source)
            turn, generation, number, stage = source[:4]
            if lane == "closure":
                exact(owners[turn], generation)
                exact(rounds[turn], number)
                expected[2] = None
            else:
                assert generation is None
                expected[1] = owners[turn]
            if lane == "tool" and stage == "result":
                result = source[6]
                exact({"incarnation": incarnation, "call_id": source[4], "outcome": "return",
                       "value": result["value"]}, result)
                expected[6] = result["value"]
            elif lane == "outbox":
                assert stage in ("accepted", "rejected")
                reason = {"reason": "outbox_rejected"} if stage == "rejected" else {}
                exact({"endpoint": "reference-offline", **reason}, source[5])
                expected[5] = {"binding": f"binding:{owners[turn]}", **reason}
            elif lane == "delivery":
                if stage == "delivered":
                    exact({"endpoint": "reference-offline"}, source[5])
                    expected[5] = {"delivered": True}
                else:
                    assert stage == "failed" and set(source[5]) == {"diagnostic"}
                    expected[5] = {"kind": "transport", **source[5]}
            exact(expected, actual)


FAILURE_POSITIONS = {"revoked_tool": (2,), "transport_loss": (2, 3)}


def add_expected_recovery(script, index, failure):
    name, text, hint, fields = RECOVERY[script]
    assert index in FAILURE_POSITIONS[script]
    assert failure["kind"] == "tool_result" and failure["name"] == name
    assert failure["call_id"] == f"call_{index - 1}" and failure["ok"] is False
    assert failure["effect"] == fields["effect"] and failure["status"] == fields["error_code"]
    details = failure["structured"]
    assert details["llm_text"] == text and details["recovery_hint"] == ""
    exact(fields, {key: details[key] for key in fields})
    failure["content"] = recovery_text(script, failure["content"])
    details["recovery_hint"] = hint


def check_messages(old, new, identities, *, script=None):
    """Compare the two stored DTOs at every common checkpoint in one scenario."""
    count = 0
    boundaries = (row for row in new["history"] if row[3] != "round")
    for left, right in zip(old["history"], boundaries, strict=True):
        for before, after in zip(left[4], right[4], strict=True):
            exact(before["turn_id"], after["turn_id"])
            pairs = zip(before["messages"], after["messages"], strict=True)
            for index, (message, actual) in enumerate(pairs):
                expected = deepcopy(message)
                position = (before["turn_id"], index)
                for lane, record in zip(identities, (message, actual), strict=True):
                    uid = record["message_id"]
                    if record is actual and message["semantic_kind"] == "user_interjection":
                        assert uid == "msg:2"  # Fixed envelope in priority_and_barriers.
                    else:
                        assert str(UUID(uid)) == uid
                    stamp = record["metadata"].get("conversation_timestamp")
                    if "conversation_timestamp" in record["metadata"]:
                        assert datetime.fromisoformat(stamp).tzinfo is not None
                    if position not in lane:
                        assert all(previous != uid for previous, _ in lane.values())
                    exact(lane.setdefault(position, (uid, stamp)), (uid, stamp))

                # Only generated links to this message change with its UUID.
                expected["message_id"] = actual["message_id"]
                metadata = expected["metadata"]
                if "conversation_timestamp" in metadata:
                    metadata["conversation_timestamp"] = actual["metadata"]["conversation_timestamp"]
                for item in metadata.get("committed_items", []):
                    owner, _, suffix = item["item_id"].partition(":")
                    if owner == message["message_id"]:
                        assert suffix.isdecimal()
                        item["item_id"] = actual["message_id"] + ":" + suffix
                assert expected.pop("instruction_scope") == "persistent"
                for part in expected["parts"]:
                    assert "kind" not in part
                    part["kind"] = ("text" if "text" in part else
                                    "tool_call" if "arguments" in part else "tool_result")
                if left[3] == "close" and index in FAILURE_POSITIONS.get(script, ()):
                    failure, = expected["parts"]
                    add_expected_recovery(script, index, failure)
                exact(expected, actual)
                count += 1
    return count


def check_history(old, new, script, saved):
    """Check frozen native messages even at rounds omitted from the legacy trace."""
    history = new["history"]
    boundaries = [entry for entry in history if entry[3] != "round"]
    for left, right in zip(old["history"], boundaries, strict=True):
        exact([left[0], left[3]], [right[0], right[3]])
        for before, after in zip(left[4], right[4], strict=True):
            exact([before["state"], len(before["messages"])],
                  [after["state"], len(after["messages"])])
    if saved is not None:
        assert script == "restart" and len(history) == 1
        expected = deepcopy(saved)
        assert expected[-1]["state"] == "active"
        assert "interrupt_reason" not in expected[-1]["metadata"]
        expected[-1]["state"] = "interrupted"
        expected[-1]["metadata"]["interrupt_reason"] = "resident process restart"
        exact([[None, None, None, "restore", expected]], history)
        return None

    rounds = [entry[:3] for entry in new["provider"]]
    if script == "stop_before_accept":
        assert len(rounds) == 1
        rounds = []
    actual = [entry[:3] for entry in history if entry[3] == "round"]
    exact([[turn, generation, None] for turn, generation, _ in rounds], actual)
    for previous, current in zip(history, history[1:]):
        left, right = previous[4], current[4]
        if current[3] == "admission":
            exact(left, right[:-1])
            continue
        exact(previous[:2], current[:2])
        exact(left[:-1], right[:-1])
        exact(left[-1]["turn_id"], right[-1]["turn_id"])
        prefix = left[-1]["messages"]
        exact(prefix, right[-1]["messages"][:len(prefix)])
        if current[3] == "round":
            assert len(right[-1]["messages"]) > len(prefix)
    if script == "restart":
        assert history[-1][3] == "round"
        return history[-1][4]
    return None


def read_run(path, index, native):
    from tests.python_boundary_reference.verifier.conftest import (
        HEADER_NAME, LANES, incarnation_dir_name, lane_file_name, parse_pairs, parse_record,
    )

    header = parse_pairs((path / HEADER_NAME).read_text(), "evidence header")
    lanes = {lane: [] for lane in LANES}
    records = {}
    for lane, values in lanes.items():
        data = (path / incarnation_dir_name(index) / lane_file_name(lane)).read_bytes()
        for line in data.split(b"\n"):
            if not line:
                continue
            name, incarnation, ordinal, links, payload = parse_record(line)
            assert (name, incarnation, ordinal) == (lane, index, len(values) + 1)
            values.append(payload)
            records[f"{index}:{lane}:{ordinal}"] = (links, payload)
        assert len(values) == int(header[f"count.{index}.{lane}"])
    if native:
        for links, payload in records.values():
            for parent in links:
                exact(payload[:2], records[parent][1][:2])
    return lanes


def audit(directory):
    requests = audit_requests(directory)
    totals = Counter()
    for row in json.loads((directory / "observable-summary.json").read_text()):
        root = Path(row["run"])
        saved = None
        identities = ({}, {})
        for index in range(1, 3 if row["script"] == "restart" else 2):
            try:
                old = read_run(root / "reference-evidence", index, False)
                new = read_run(root / "native-evidence", index, True)
                check_generate(old, False)
                check_generate(new, row["script"] == "stop_before_accept")
                check_receipts(old, new, index)
                totals["messages"] += check_messages(old, new, identities, script=row["script"])
                saved = check_history(old, new, row["script"], saved)
            except (AssertionError, ValueError, KeyError, IndexError) as exc:
                raise ValueError(f"Unexpected receipt at {row['script']}/{row['wire']} run {index}") from exc
            totals.update({lane: len(new[lane]) for lane in ("provider", "tool", "outbox", "delivery", "closure")})
        assert saved is None
    assert totals["provider"] == requests
    # The pinned corpus includes one rejected outbox without a delivery
    # and a restart cut with no closure. Missing both sides cannot pass.
    assert dict(totals) == dict(provider=83, tool=284, outbox=10, delivery=9, closure=13, messages=265), totals
    return dict(totals)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    if not __debug__:
        parser.error("requires enabled assertions")
    print("Receipt records checked", audit(parser.parse_args().directory))
