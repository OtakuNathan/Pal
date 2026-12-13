"""Reproduce the observable native/reference corpus matrix in private roots."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess


CASES = (
    ("ordinary", "openai_completion"), ("ordinary", "anthropic_messages"),
    *((script, "openai_completion") for script in (
        "priority_and_barriers", "stale_teardown", "stop_before_accept",
        "stop_after_accept", "restart", "revoked_tool", "outbox_rejection",
        "remote_failure", "transport_loss")),
    ("long_history", "openai_completion"), ("long_history", "anthropic_messages"),
)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--demo", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--case", action="append", help="Optional scenario filter")
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    demo = args.demo.resolve()
    env = {**os.environ, "TMPDIR": str(output)}
    cases = [(script, wire) for script, wire in CASES if not args.case or script in args.case]
    if args.case and set(args.case) - {script for script, _ in cases}:
        parser.error("unknown scenario filter")
    summary = output / "observable-summary.json"
    summary.write_text("[]")
    results = []
    for script, wire in cases:
        mode = "measure" if script == "long_history" else "differential"
        result = subprocess.run([str(demo), mode, script, wire], env=env,
                                text=True, capture_output=True, timeout=180)
        log = result.stdout + result.stderr
        (output / f"{script}-{wire}.log").write_text(log)
        match = re.search(r"^report: (.+)/report/report\.txt$", log, re.M)
        if result.returncode not in (0, 1) or match is None:
            raise RuntimeError(f"no valid evidence pair for {script}/{wire}; see log")
        root = Path(match.group(1)).resolve()
        if not root.is_relative_to(output):
            raise RuntimeError("fixture returned a root outside the private output")
        observed = subprocess.run([str(demo), "observable", script, wire, str(root)],
                                  env=env, text=True, capture_output=True, timeout=60)
        row = {"script": script, "wire": wire, "strict_code": result.returncode,
               "code": observed.returncode, "run": str(root), "out": observed.stdout, "err": observed.stderr}
        results.append(row)
        summary.write_text(json.dumps(results, indent=2))
        verdict = {0: "MATCH", 1: "DIFFERENCE"}.get(observed.returncode)
        if not verdict or observed.stdout.splitlines()[:1] != [f"observable projection: {verdict}"]:
            print(f"{script}/{wire}: INVALID EVIDENCE (see {summary})", flush=True)
            return 2
        print(f"{script}/{wire}: {verdict}", flush=True)
    return int(any(row["code"] != 0 for row in results))


if __name__ == "__main__":
    raise SystemExit(main())
