"""Run both original demo comparisons and check the pinned behavioral contract."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

from experiments.native_core.demo import check_observable
from tests.isolated_demo.developer.audit_legacy_receipts import audit


def check_projection(row: dict) -> None:
    # Every submission in the pinned corpus carries the revised system prompt.
    # Independently reconstruct its exact value in audit(), including the prefix.
    script, wire = row["script"], row["wire"]
    count = {
        "ordinary": 2, "priority_and_barriers": 2, "stale_teardown": 3,
        "revoked_tool": 2, "long_history": 33,
    }.get(script, 1)
    suffix = f" x{count}" if count > 1 else ""
    fields = {
        "openai_completion": ("[2][1].messages[0].content", "[3][0].content"),
        "anthropic_messages": ("[2][1].system[1].text", "[3][1].text"),
    }[wire]
    lines = row["out"].splitlines()
    expected = ["observable projection: DIFFERENCE"] + [
        f"difference: incarnation 1 provider #1{field} (value){suffix}" for field in fields
    ]
    if (row["strict_code"] != 1 or row["code"] != 1 or row["err"]
            or len(lines) != 5 or lines[:3] != expected
            or not lines[3].startswith("scope: ") or not lines[4].startswith("not compared: ")):
        raise ValueError(f"Unexpected projection for {script}/{wire}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--demo", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if not __debug__ or not os.environ.get("PAL_NATIVE_SINK_REFERENCE_ROOT"):
        parser.error("requires enabled assertions and a pinned PAL_NATIVE_SINK_REFERENCE_ROOT")
    directory = args.output.resolve()
    directory.mkdir(mode=0o700, parents=True, exist_ok=False)
    result = subprocess.run([
        sys.executable, check_observable.__file__, "--demo", args.demo.resolve(), "--output", directory,
    ])
    if result.returncode != 1:
        raise RuntimeError(f"Unexpected pinned matrix exit {result.returncode}")
    rows = json.loads((directory / "observable-summary.json").read_text())
    for row in rows:
        check_projection(row)
        report = (Path(row["run"]) / "report/report.txt").read_text()
        for side in ("native", "reference"):
            if f"opened and validated the {side} v1 artifact" not in report:
                raise ValueError(f"Missing validated {side} artifact")
        differences = report.split("\ndifferences\n", 1)[1].split("\n\n", 1)[0].splitlines()
        if not differences or any(not line.startswith("  - evidence: ") for line in differences):
            raise ValueError(f"Unexpected driver failures in {row['run']}")
    totals = audit(directory)
    receipt = {"strict": "DIFFERENCE", "observable": "DIFFERENCE", "cases": len(rows),
               "behavior": "accepted", "records": totals}
    (directory / "behavior.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps(receipt))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
