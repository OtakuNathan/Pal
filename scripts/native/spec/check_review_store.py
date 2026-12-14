"""Verify generated review storage transaction phase and exact settlement."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "history"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((SPEC.parents[1] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")
    tool = jacquard / "tools/tla.py"

    def run(*command):
        subprocess.run([str(item) for item in command], check=True)

    phase = SPEC / "ReviewStorePhase.tla"
    safety = SPEC / "ReviewStoreSafety.tla"

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", phase if support is True else support]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-review-store-tlc-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="review_store_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", "{}")
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        for name, old, new, invariant in (
            ('stale_write', "attempt' \\in 1..3 /\\ attempt'=ticket", "attempt' \\in 1..3", 'ReceiptExact'),
            ('stale_settlement', 'state="Active" /\\ attempt\' \\in 1..3 /\\ attempt\'=ticket\n  /\\ Next', 'state="Active" /\\ attempt\' \\in 1..3\n  /\\ Next', 'ReceiptExact'),
            ('early_durable', '<<state,event,serial,ticket,durable,available,outcome>>', "<<state,event,serial,ticket,available,outcome>> /\\ durable'=draft'", 'DurableExact'),
            ('abort_publishes', 'ELSE IF outcome\'="unknown" THEN {durable,draft} ELSE {durable}', 'ELSE IF outcome\'="unknown" THEN {durable,draft} ELSE {draft}', 'DurableExact'),
            ('unknown_not_poisoned', 'IF outcome\'="unknown" THEN FALSE ELSE available', 'available', 'NoPoisonReuse'),
            ('wrong_commit', 'IF outcome\'="commit" THEN {draft}', 'IF outcome\'="commit" THEN {durable}', 'DurableExact'),
        ):
            if old not in source:
                raise RuntimeError(f"mutation source missing: {name}")
            path = work / name
            path.mkdir()
            module = path / safety.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        operation_phase = SPEC / "ReviewOperationPhase.tla"
        operation_safety = SPEC / "ReviewOperationSafety.tla"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="review_operation_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(operation_phase, "operation_phase")
        check(operation_safety, "operation_safety", operation_phase)
        source = operation_safety.read_text()
        for name, old, new, invariant in (
            ("wrong_operation", "claim=owner /\\ attempt>lastSequence", "attempt>lastSequence", "TxnScoped"),
            ("global_transaction_inspection", "IF claim=owner /\\ attempt=sequence THEN txn ELSE 0", "txn", "InspectionExact"),
            ("global_operation_inspection", "IF claim=request THEN owner ELSE 0", "owner", "InspectionExact"),
            ("leave_active_transaction", 'event\'="Leave" /\\ txn=0', 'event\'="Leave"', "TxnScoped"),
            ("wrong_operation_leave", "leaveClaim'=owner /\\ leaveExpected'=owner", "leaveExpected'=owner", "LeaveExact"),
        ):
            if old not in source:
                raise RuntimeError(f"mutation source missing: {name}")
            path = work / name
            path.mkdir()
            module = path / operation_safety.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, operation_phase, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
