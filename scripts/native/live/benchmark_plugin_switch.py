"""Installed Linux plugin-switch smoke and latency benchmark, using only loopback.

Set PAL_NATIVE_RELEASE_TEST_PREFIX to a private candidate installation with
the enhanced Shell package. Timings cover the loopback model's tool reply to
its next request. They include transport, execution, settlement and history.
"""
from __future__ import annotations

import argparse
from collections import defaultdict
import json
from math import ceil
from pathlib import Path
from statistics import median
import tempfile
from time import perf_counter_ns

from tests.isolated_demo.developer.test_native_active_tools import (
    _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import confirmed_socket_reset, installed_services


def metrics(pid: int) -> dict[str, int]:
    """Sample only this instance and its descendants, outside the timed path."""
    frontier = [(pid, None)]
    seen = set()
    totals = defaultdict(int)
    while frontier:
        current, parent = frontier.pop()
        if current in seen:
            continue
        directory = Path("/proc") / str(current)
        try:
            status = dict(line.split(":", 1) for line in (directory / "status").read_text().splitlines())
            if parent is not None and int(status["PPid"]) != parent:
                totals["skipped_children"] += 1
                continue
            if status["State"].strip().startswith("Z"):
                totals["zombies"] += 1
                continue
            sizes = {
                line.split(":")[0]: int(line.split()[1])
                for line in (directory / "smaps_rollup").read_text().splitlines()
                if line.startswith(("Pss:", "Private_Clean:", "Private_Dirty:"))
            }
            sample = {
                "rss_kib": int(status["VmRSS"].split()[0]),
                "pss_kib": sizes["Pss"],
                "private_kib": sizes["Private_Clean"] + sizes["Private_Dirty"],
                "fds": len(list((directory / "fd").iterdir())),
                "processes": 1,
            }
            tasks = list((directory / "task").iterdir())
        except (FileNotFoundError, ProcessLookupError):
            if current == pid:
                raise
            totals["skipped_children"] += 1
            continue
        seen.add(current)
        for key, value in sample.items():
            if current == pid:
                totals["resident_" + key] = value
            totals["tree_" + key] += value
        for task in tasks:
            try:
                children = (task / "children").read_text().split()
            except (FileNotFoundError, ProcessLookupError):
                totals["exited_threads"] += 1
                continue
            frontier.extend((int(child), current) for child in children)
    return dict(totals)


def run(count: int, *, steady: bool = False, reset_every: int = 0) -> dict:
    if not 1 <= count <= 200:
        raise ValueError("count must be 1..200")
    if not 0 <= reset_every <= count:
        raise ValueError("reset_every must be 0..count")
    sequence = ("enhanced",) * 5 if steady else ("enhanced", "detach", "basic", "attach", "reload")
    samples = defaultdict(list)
    surface = None
    action = ""
    start = 0
    turns = 0
    resets = 0
    expect_empty = False

    def respond(req):
        nonlocal start, surface, expect_empty
        arrival = perf_counter_ns()
        if surface is None:
            surface = req["tools"]
        assert req["tools"] == surface
        if expect_empty:
            assert not start and not any(row["role"] == "tool" for row in req["messages"])
            expect_empty = False
        if start:
            reply = req["messages"][-1]
            assert reply["role"] == "tool"
            raw = reply["content"]
            body = raw if isinstance(raw, str) else "".join(part["text"] for part in raw)
            if action in {"basic", "enhanced"}:
                # Both implementations share the same public success surface.
                assert "USB_OK" in body, body
            else:
                receipt, end = json.JSONDecoder().raw_decode(body)
                assert not body[end:] or body[end:].startswith("\n\nNext:"), body
                assert receipt["status"] == "ok" and receipt["attached"] == (action != "detach"), body
            samples[action].append((arrival - start) / 1e6)
            start = 0
            return _text_reply(f"done{turns}", "Checked.")
        if action in {"basic", "enhanced"}:
            name, args = "run_shell", {"cmd": "printf USB_OK"}
        else:
            name, args = "call_tool", {"alias": "manage_plugin", "arguments": {"name": "remote", "operation": action}}
        result = _tool_calls_reply(f"op{turns}", [(f"cmd{turns}", name, args)])
        start = perf_counter_ns()
        return result

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            def size_window(db):
                # Leave room for 1,000 exchanges on the synthetic endpoint.
                if count > 35:
                    db.execute("UPDATE llm_endpoints SET context_window=1048576")

            with installed_services(root, url, shell_execution=True, management=True,
                                    endpoint_fixture=size_window) as proc:
                initial = metrics(proc.pid)
                checkpoints = {}
                for i in range(count + 1):
                    for action in sequence:
                        turns += 1
                        frames = _send_socket_turn(root / "pal.sock", "Check.", f"req{turns}")
                        assert not start and "Checked." in "".join(row.get("text") or "" for row in frames), frames
                    if reset_every and i % reset_every == 0:
                        # Keep the process and plugin generations alive while
                        # bounding history independently of the switch count.
                        assert not start and not expect_empty
                        confirmed_socket_reset(root / "pal.sock")
                        resets += 1
                        expect_empty = True
                    if not i:
                        warm = metrics(proc.pid)
                        samples.clear()
                    elif i % 25 == 0:
                        checkpoints[i] = metrics(proc.pid)
                end = metrics(proc.pid)
    finally:
        server.shutdown()
        server.server_close()
    assert all(len(samples[name]) == count * sequence.count(name) for name in set(sequence))
    return {"cycles": count, "steady": steady, "reset_every": reset_every, "resets": resets,
            "cold": initial, "warm": warm, "final": end,
            "checkpoints": checkpoints, "roundtrip_ms": {
        name: {"median": median(row), "p95": sorted(row)[ceil(.95 * len(row)) - 1]} for name, row in samples.items()
    }}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, default=20)
    parser.add_argument("--steady", action="store_true", help="Run the same number of turns without replacing Shell")
    parser.add_argument("--reset-every", type=int, default=0, metavar="CYCLES",
                        help="Reset the private conversation after warmup and every N cycles, outside timed calls")
    args = parser.parse_args()
    print(json.dumps(run(args.count, steady=args.steady, reset_every=args.reset_every), indent=2))
