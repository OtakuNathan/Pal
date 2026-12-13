"""Cross-check the pinned offline matrix from Generate to close, without editing either trace."""
from __future__ import annotations

import argparse
from collections import Counter
from copy import deepcopy
import json
from pathlib import Path

from tests.isolated_demo.developer.audit_legacy_provider import audit as audit_requests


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
        for index in range(1, 3 if row["script"] == "restart" else 2):
            try:
                old = read_run(root / "reference-evidence", index, False)
                new = read_run(root / "native-evidence", index, True)
                check_generate(old, False)
                check_generate(new, row["script"] == "stop_before_accept")
                check_receipts(old, new, index)
            except (AssertionError, ValueError, KeyError, IndexError) as exc:
                raise ValueError(f"Unexpected receipt at {row['script']}/{row['wire']} run {index}") from exc
            totals.update({lane: len(new[lane]) for lane in ("provider", "tool", "outbox", "delivery", "closure")})
    assert totals["provider"] == requests
    # The pinned corpus includes one rejected outbox without a delivery
    # and a restart cut with no closure. Missing both sides cannot pass.
    assert dict(totals) == dict(provider=83, tool=284, outbox=10, delivery=9, closure=13), totals
    return dict(totals)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    if not __debug__:
        parser.error("requires enabled assertions")
    print("Receipt records checked", audit(parser.parse_args().directory))
