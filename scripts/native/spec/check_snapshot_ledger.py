"""Check both generated snapshot relations and bounded ownership safety."""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "execution"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    tool = jacquard / "tools/tla.py"
    expected = json.loads((SPEC.parents[1] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")

    def run(*command):
        subprocess.run([str(arg) for arg in command], check=True)

    def check(module, name, *, support=(), invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        for item in support:
            command += ["--support-module", item]
        if invariant is not None:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-snapshot-tlc-") as temp:
        work = Path(temp)
        support = []
        for dsl, phase, terminal in (
            ("snapshot_ref_phase.inc", "SnapshotRefPhase", '{"Retired"}'),
            ("snapshot_ledger_phase.inc", "SnapshotLedgerPhase", '{"Closed"}'),
        ):
            executable = work / phase
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                f'-DSM_DEF="{dsl}"', jacquard / "tools/emit_tla.cpp", "-o", executable)
            run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
                "--check", "--terminals", terminal)
            module = SPEC / f"{phase}.tla"
            support.append(module)
            check(module, phase)
        custody = SPEC / "ResidentSnapshotCustodySafety.tla"
        ledger_phase = SPEC / "SnapshotLedgerPhase.tla"
        check(custody, custody.stem, support=(ledger_phase,))
        source = custody.read_text()
        for mutant, before, after, invariant in (
            ("custody_unvalidated", r"/\ offered /\ valid /\ ~restored", r"/\ offered /\ ~restored", "ValidatedInventory"),
            ("custody_finish_early", r'/\ restored /\ owners=Survivors /\ state="Conservative" /\ ~released',
             r'/\ restored /\ owners=Survivors /\ ~released', "FinishProtected"),
            ("custody_publish_early", r'/\ released /\ ~ready /\ owners=Survivors /\ state="Conservative"',
             r'/\ restored /\ ~ready', "PublicationProtected"),
            ("custody_wrong_history", r"/\ ready /\ historyExact /\ sourceExact /\ payloadExact", r"/\ ready /\ sourceExact /\ payloadExact", "ExactCheckpoint"),
            ("custody_wrong_source", r"/\ ready /\ historyExact /\ sourceExact /\ payloadExact",
             r"/\ ready /\ historyExact /\ payloadExact", "ExactCheckpoint"),
            ("custody_wrong_payload", r"/\ ready /\ historyExact /\ sourceExact /\ payloadExact", r"/\ ready /\ historyExact /\ sourceExact", "ExactCheckpoint"),
            ("custody_drops_unbound", "persisted'=nodes", "persisted'=Survivors", "PreserveInventory"),
            ("custody_unowned_retirement", r"/\ ready /\ nodes={}", r"/\ ready", "NoUnownedRetirement"),
        ):
            if source.count(before) != 1:
                raise ValueError(f"expected exact mutation target: {before!r}")
            location = work / mutant
            location.mkdir()
            target = location / custody.name
            target.write_text(source.replace(before, after, 1))
            target.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(target, mutant, support=(ledger_phase,), invariant=invariant)
        name = "SnapshotOwnershipSafety"
        module = SPEC / f"{name}.tla"
        check(module, name, support=support)
        sweep = SPEC / "SnapshotSweepSafety.tla"
        check(sweep, sweep.stem, support=(SPEC / "SnapshotLedgerPhase.tla",))

        mutants = (
            ("claim_owned", 'ledgerState="Active" /\\ owners={} /\\ ~pending', 'ledgerState="Active" /\\ ~pending', "NoOwnerDuringRetirement"),
            ("acquire_retiring", 'state="Live" /\\ ledgerState# "Closed"', 'state#"Retired" /\\ ledgerState# "Closed"', "NoOwnerDuringRetirement"),
            ("claim_disabled", 'ledgerState="Active" /\\ owners={}', 'ledgerState#"Closed" /\\ owners={}', "NoClaimAfterDisable"),
            ("wrong_ticket", 'IF submitted=ticket THEN', 'IF TRUE THEN', "ExactSettlement"),
            ("drop_on_transfer", "owners'=(owners \\ {predecessor}) \\cup {successor}", "owners'=owners \\ {predecessor}", "NoGapInTransfer"),
            ("close_unjoined", '  /\\ state#"Retiring"\n  /\\ Ledger!Next', '  /\\ Ledger!Next', "ClosedJoined"),
        )
        original = module.read_text()
        for mutant, before, after, invariant in mutants:
            location = work / mutant
            location.mkdir()
            if before not in original:
                raise AssertionError(f"mutant {mutant} did not match the model")
            target = location / module.name
            target.write_text(original.replace(before, after, 1))
            (location / f"{name}.cfg").write_text((SPEC / f"{name}.cfg").read_text())
            check(target, mutant, support=support, invariant=invariant)
        sweep_mutants = (
            ("sweep_active_capture", 'state="Active" /\\ ~capture /\\ ~retiring', 'state="Active" /\\ ~retiring', "NoConcurrentEffect"),
            ("sweep_mutate", '  /\\ ~Sweeping /\\ state#"Closed"\n  /\\ version', '  /\\ state#"Closed"\n  /\\ version', "FrozenInventory"),
            ("sweep_new_capture", '~Sweeping /\\ state#"Closed" /\\ ~capture', 'state#"Closed" /\\ ~capture', "NoConcurrentEffect"),
            ("sweep_preview_pin", 'state="Active" /\\ ~capture /\\ ~retiring /\\ ~preview', 'state="Active" /\\ ~capture /\\ ~retiring', "NoConcurrentEffect"),
            ("retire_preview_pin", 'state="Active" /\\ ~retiring /\\ ~preview', 'state="Active" /\\ ~retiring', "NoRetireWhilePreview"),
            ("sweep_wrong_ticket", 'IF submitted=ticket THEN', 'IF TRUE THEN', "ExactJoin"),
        )
        source = sweep.read_text()
        for mutant, before, after, invariant in sweep_mutants:
            location = work / mutant
            location.mkdir()
            if before not in source:
                raise AssertionError(f"mutant {mutant} did not match the model")
            target = location / sweep.name
            target.write_text(source.replace(before, after, 1))
            (location / "SnapshotSweepSafety.cfg").write_text((SPEC / "SnapshotSweepSafety.cfg").read_text())
            check(target, mutant, support=(SPEC / "SnapshotLedgerPhase.tla",), invariant=invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
