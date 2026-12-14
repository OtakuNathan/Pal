"""Verify the generated reset storage transaction and durable receipt guards."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "persistence"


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
    topology = SPEC / "ResidentResetCommit.tla"
    safety = SPEC / "ResidentResetCommitSafety.tla"

    def run(*command):
        subprocess.run([str(item) for item in command], check=True)

    def check(module, name, *, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", topology]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-reset-commit-tlc-") as temp:
        work = Path(temp)
        emitter = work / topology.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="reset_commit_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Done", "Failed"}')
        check(topology, topology.stem)
        check(safety, safety.stem, support=True)
        debt = SPEC / "ResidentSnapshotResetDebtSafety.tla"
        check(debt, debt.stem, support=True)
        debt_source = debt.read_text()
        for name, before, after, invariant in (
            ("snapshot_debt_wrong_source", r"/\ prepared /\ sourceExact /\ successorExact",
             r"/\ prepared /\ successorExact", "CommitNeedsProof"),
            ("snapshot_debt_wrong_successor", r"/\ prepared /\ sourceExact /\ successorExact",
             r"/\ prepared /\ sourceExact", "CommitNeedsProof"),
            ("snapshot_debt_drop_record", "candidateRefs'=Original", "candidateRefs'=Historical", "RecordConservation"),
            ("snapshot_debt_unbound", "candidateDebt'=Historical", "candidateDebt'=Original", "DebtExact"),
            ("snapshot_debt_wrong_logical", "durableLogical'=FALSE", "durableLogical'=TRUE", "DurableTogether"),
            ("snapshot_debt_early_publish", r'/\ committed /\ state \in {"Done","Failed"} /\ ~published',
             r'/\ state \in {"Done","Failed"} /\ ~published', "NoEarlyPublication"),
            ("snapshot_debt_lost_publication", "visibleDebt'=durableDebt", "visibleDebt'={}", "VisibleDebtExact"),
        ):
            if debt_source.count(before) != 1:
                raise ValueError(f"expected exact mutation target: {before!r}")
            directory = work / name
            directory.mkdir()
            mutant = directory / debt.name
            mutant.write_text(debt_source.replace(before, after, 1))
            mutant.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(mutant, name, support=True, invariant=invariant)
        source = safety.read_text()
        for name, before, after, invariant in (
            ("reset_early_stage", r"/\ receipt /\ evidence'=[evidence EXCEPT !.stage=receipt]",
             r"/\ evidence'=[evidence EXCEPT !.stage=receipt]", "StageEvidence"),
            ("reset_early_target", r"/\ receipt /\ evidence'=[evidence EXCEPT !.target=receipt]",
             r"/\ evidence'=[evidence EXCEPT !.target=receipt]", "TargetEvidence"),
            ("reset_stale_head", r'/\ state="Targeted" /\ head="old" /\ Next /\ event\'="Commit"',
             r'/\ state="Targeted" /\ Next /\ event\'="Commit"', "ExactCAS"),
            ("reset_wrong_reconcile", r'/\ state="Committed" /\ head="new" /\ Next /\ event\'="Reconcile"',
             r'/\ state="Committed" /\ Next /\ event\'="Reconcile"', "ArchiveFromNewHead"),
            ("reset_publish_unknown", r"/\ published'=(evidence.saved /\ evidence.checked /\ evidence.attempted)",
             r"/\ published'=(evidence.unknown \/ (evidence.saved /\ evidence.checked /\ evidence.attempted))", "NoUnknownPublish"),
            ("reset_ready_early", r'/\ ready\'=(published\' /\ evidence.reconciled /\ state="Done")',
             r"/\ ready'=published'", "ReadyAfterReconcile"),
        ):
            # Match exactly the actual generated relation companion.
            before = before.replace("\\'", "'")
            after = after.replace("\\'", "'")
            assert source.count(before) == 1, name
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(source.replace(before, after, 1))
            (mutant / safety.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, support=True, invariant=invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
