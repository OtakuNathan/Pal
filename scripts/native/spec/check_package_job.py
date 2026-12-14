"""Check generated package job phase and exact continuation receipt guards."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
ROOT = SPEC.parents[1]
DSL = SPEC.parent / "config"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    family_options = parser.add_mutually_exclusive_group()
    family_options.add_argument("--removal", action="store_true", help="check resumable community plugin removal")
    family_options.add_argument("--switch", action="store_true", help="check prepared package publication")
    args = parser.parse_args()
    action = "removal" if args.removal else "switch" if args.switch else "job"
    family = f"Package{action.title()}"
    definition = f"package_{action}_phase.inc"
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((ROOT / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match project pin")
    tool = jacquard / "tools/tla.py"
    phase = SPEC / f"{family}Phase.tla"
    safety = SPEC / f"{family}Safety.tla"

    def run(*values):
        subprocess.run([str(value) for value in values], check=True)

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", phase]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-package-job-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            f'-DSM_DEF="{definition}"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check",
            "--terminals", '{"Done"}')
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        mutants = (
            ("wrong_receipt", "receipt'=1", "receipt'=2", "ExactReceipt"),
            ("double_launch", "launched+1", "launched+2", "SingleWorker"),
            ("parallel_writes", 'state="Joined" -> outstanding', 'state="Joined" -> outstanding+1', "SingleWrite"),
            ("early_save", 'saved \\/ (state="Saving"', 'saved \\/ (state="Opening"', "JoinBeforeSave"),
            ("early_notice", 'event\'="Notify" THEN sent+1', 'event\'="Timeout" THEN sent+1', "NotifyAfterCommit"),
            ("duplicate_notice", "THEN sent+1", "THEN sent+2", "NoticeOnce"),
            ("missing_ack", "acknowledged+1", "acknowledged", "NoEarlyClose"),
            ("false_success", 'event\'="Finish"', 'event\'="Finish" \\/ event\'="Fail"', "Confirmed"),
        )
        if args.switch:
            mutants = (
                ("foreign", """receipt'="current" """, """receipt'="foreign" """, "ExactReceipt"),
                ("no_withdraw", 'state="Withdraw"', 'state="Activate"', "WithdrawFirst"),
                ("no_cleanup", 'state="Cleanup"', 'state="Restore"', "CleanupFirst"),
                ("lost_files", 'state="Publish"', 'state="Restore"', "KeepFiles"),
                ("no_revert", 'state="Revert"', 'state="Restore"', "RestorePrevious"),
                ("early_success", 'state="Record"', 'state="Activate"', "Confirmed"),
            )
        if args.removal:
            mutants = (
                ("stale", """receipt'="current" """, """receipt'="stale" """, "ExactReceipt"),
                ("no_intent", 'state="Intent"', 'state="Retire"', "IntentFirst"),
                ("no_detach", """state="Detach" /\\ event'="Ok" """.strip(), 'state="Forget"', "DetachFirst"),
                ("no_retire", 'state="Retire"', 'state="Finalize"', "RetireFirst"),
                ("no_forget", 'state="Forget"', 'state="Recover"', "ForgetFirst"),
                ("lost_commit", """event' # "Fail" """.strip(), """event'="Ok" """.strip(), "RecoveryOnly"),
                ("lost_recovery", 'state="Recover"', 'state="Undo"', "RecoveryRequired"),
                ("early_success", 'state="Finalize"', 'state="Forget"', "Confirmed"),
            )
        for name, before, after, invariant in mutants:
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
