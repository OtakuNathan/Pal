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
    results = []
    for script, wire in CASES:
        if args.case and script not in args.case:
            continue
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
        print(f"{script}/{wire}: {'MATCH' if row['code']==0 else 'DIFFERENCE'}", flush=True)
        (output / "observable-summary.json").write_text(json.dumps(results, indent=2))
    return int(any(row["code"] != 0 for row in results))


if __name__ == "__main__":
    raise SystemExit(main())
