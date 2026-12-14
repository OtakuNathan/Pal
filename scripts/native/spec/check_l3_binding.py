"""Verify generated L3 binding phase and exact generation settlement."""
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

    phase = SPEC / "L3BindingPhase.tla"
    safety = SPEC / "L3BindingSafety.tla"

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", phase]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-l3-binding-tlc-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="l3_binding_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", "{}")
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        for name, old, new, invariant in (
            ('stale_operation', " /\\ attempt'=operation", '', 'SettlementExact'),
            ('stale_mount', " /\\ attemptMount'=pin", '', 'SettlementExact'),
            ('failed_callback', "IF success' /\\ catalogOK' /\\ repositoryOK' /\\ backendOK'", "IF catalogOK' /\\ repositoryOK' /\\ backendOK'", 'CommitEvidence'),
            ('changed_catalog', "IF success' /\\ catalogOK' /\\ repositoryOK' /\\ backendOK'", "IF success' /\\ repositoryOK' /\\ backendOK'", 'CommitEvidence'),
            ('wrong_repository', "IF success' /\\ catalogOK' /\\ repositoryOK' /\\ backendOK'", "IF success' /\\ catalogOK' /\\ backendOK'", 'CommitEvidence'),
            ('unready_backend', "IF success' /\\ catalogOK' /\\ repositoryOK' /\\ backendOK'", "IF success' /\\ catalogOK' /\\ repositoryOK'", 'CommitEvidence'),
            ('busy_withdrawal', ' /\\ state="Idle" /\\ mount#0 /\\ mount\'=0', " /\\ mount#0 /\\ mount'=0", 'PendingExact'),
            ('wrong_selection', 'IF event\'="Commit" THEN target ELSE selected', 'IF event\'="Commit" THEN 0 ELSE selected', 'SelectionExact'),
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
        mounts = SPEC / "MemoryReviewMountCustody.tla"
        check(mounts, "actual_mount_custody")
        source = mounts.read_text()
        for name, old, new, invariant in (
            ("mount_stale_anchor", r'proof /\ catalogue="A"', 'proof', "ExactPublication"),
            ("mount_unproved", r'proof /\ catalogue="A"', 'catalogue="A"', "ExactPublication"),
            ("mount_stale_ticket", r'/\ receipt=claimed', '', "ExactPublication"),
            ("mount_active_detach", r'/\ target="B" /\ catalogue="A"', r'/\ catalogue="A"', "ActiveProtected"),
            ("mount_stale_detach", r'/\ target="B" /\ catalogue="A"', r'/\ target="B"', "ExactRetirement"),
            ("mount_publish_before_join", "UNCHANGED <<catalogue,visible,activeMounted,joined,seenProof,seenAnchor,seenToken>>",
             "/\\ visible'=claimed' /\\ UNCHANGED <<catalogue,activeMounted,joined,seenProof,seenAnchor,seenToken>>", "UnpublishedClaim"),
            ("mount_unjoined_shutdown", r'Shutdown == /\ ~joined /\ ~pending', r'Shutdown == /\ ~joined', "JoinedRetirement"),
        ):
            if old not in source:
                raise RuntimeError(f"mount mutation missing: {name}")
            path = work / name
            path.mkdir()
            module = path / mounts.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION CustodySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
