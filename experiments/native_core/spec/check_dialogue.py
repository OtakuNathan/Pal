"""Check generated ordinary-dialogue lifecycle and exact native receipt guards."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parent
DSL = SPEC.parent / "bootstrap"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((SPEC.parents[2] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")
    tool = jacquard / "tools/tla.py"

    def run(*command):
        subprocess.run([str(item) for item in command], check=True)

    phase = SPEC / "DialoguePhase.tla"
    safety = SPEC / "DialogueSafety.tla"

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "256m", "--timeout", "60"]
        if support:
            command += ["--support-module", phase]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-dialogue-tlc-") as temp:
        work = Path(temp)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="dialogue_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        for name, before, after, invariant in (
            ("wrong_ticket", r"/\ ticket=pending /\ claimed'=ticket", r"/\ claimed'=ticket", "ExactJoin"),
            ("stale_preparation", r"/\ observedRevision=revision /\ ~stopped", r"/\ ~stopped", "NoStalePreparation"),
            ("open_after_stop", r"/\ observedRevision=revision /\ ~stopped", r"/\ observedRevision=revision", "NoOpenAfterStop"),
            ("accept_without_join", r"/\ accepted'= (joined /\ terminal /\ ~stopped)", r"/\ accepted'= TRUE", "AcceptedAfterJoin"),
            ("save_without_close", r"/\ closed /\ pending=0 /\ ~stream /\ Next", r"/\ pending=0 /\ ~stream /\ Next", "SaveAfterClose"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(source.replace(before, after, 1))
            (mutant / safety.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        control = SPEC / "DialogueControlSafety.tla"
        check(control, "control", True)
        source = control.read_text()
        for name, before, after, invariant in (
            ("wrong_confirmation", r"/\ token=permit /\ claimed'=token", r"/\ claimed'=token", "ExactConfirmation"),
            ("incompatible_confirmation", "permit'=(IF eligible THEN pending ELSE 0)", "permit'=pending", "EligiblePermit"),
            ("stale_turn_advice", r"/\ permit'=0 /\ revision'=revision+1", r"/\ UNCHANGED permit /\ revision'=revision+1", "CurrentPermit"),
            ("advice_writes_setting", r"UNCHANGED <<eligible,target,active,observed,revision,authorization,claimed>>",
             r"active'=1-active /\ UNCHANGED <<eligible,target,observed,revision,authorization,claimed>>", "NoAdviceWrite"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / control.name
            module.write_text(source.replace(before, after, 1))
            (mutant / control.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
