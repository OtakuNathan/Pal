"""Check paid hot-compact Dialogue cancellation and durable publication obligations."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"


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
    phases = (SPEC / "DialoguePhase.tla", SPEC / "HumanResidentControlPhase.tla")
    safety = SPEC / "PaidHotDialogueSafety.tla"
    profile = SPEC / "PaidHotProfileSafety.tla"

    def run(*command):
        subprocess.run([str(item) for item in command], check=True)

    def verify(module, name, *, mutant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if module.name in (safety.name, profile.name):
            for phase in phases:
                command += ["--support-module", phase]
        if mutant:
            command += ["--kind", "mutant", "--expect-invariant", mutant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-paid-hot-dialogue-") as directory:
        work = Path(directory)
        for phase, dsl, terminals in (
            (phases[0], "dialogue_phase.inc", '{"Closed"}'),
            (phases[1], "human_resident_control_phase.inc", '{"Closed"}'),
        ):
            emitter = work / phase.stem
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}",
                f"-I{SPEC.parent / 'bootstrap'}", f'-DSM_DEF="{dsl}"',
                jacquard / "tools/emit_tla.cpp", "-o", emitter)
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
                "--terminals", terminals, "--check")
            verify(phase, phase.stem)
        verify(safety, "safety")
        source = safety.read_text()
        for name, old, new, invariant in (
            ("pull_after_cancel", r"Observe == /\ ~cancelled /\ ~terminal", r"Observe == /\ ~terminal",
             "NoPullAfterCancel"),
            ("archive_after_cancel", r"Archive == /\ joined /\ terminal /\ ~cancelled", r"Archive == /\ joined /\ terminal",
             "NoCancelledArchive"),
            ("cancel_during_save", r'/\ state \in {"CompactBinding","CompactPreparing","CompactOpening","CompactObserving","CompactJoining"}',
             r'/\ state \in {"CompactBinding","CompactPreparing","CompactOpening","CompactObserving","CompactJoining","CompactSaving"}',
             "NoCancelledArchive"),
            ("ready_before_join", r"/\ (~opened \/ joined)", r"/\ TRUE", "NoReadyBeforeJoin"),
        ):
            if source.count(old) != 1:
                raise ValueError(f"expected exact mutation target: {old!r}")
            root = work / name
            root.mkdir()
            module = root / safety.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(safety.with_suffix(".cfg").read_text())
            verify(module, name, mutant=invariant)
        verify(profile, "profile-safety")
        source = profile.read_text()
        for name, old, new, invariant in (
            ("profile_proceed_cancelled", r'/\ state="Profile" /\ joined /\ ~cancelled',
             r'/\ state="Profile" /\ joined', "NoAdmissionAfterCancel"),
            ("profile_proceed_unjoined", r'/\ state="Profile" /\ joined /\ ~cancelled',
             r'/\ state="Profile" /\ ~cancelled', "JoinBeforeAdmission"),
            ("profile_finish_unjoined", 'FinishProfile ==\n' + r'  /\ state="Profile" /\ joined',
             'FinishProfile ==\n' + r'  /\ state="Profile"', "JoinBeforeRelease"),
        ):
            if source.count(old) != 1:
                raise ValueError(f"expected exact mutation target: {old!r}")
            root = work / name
            root.mkdir()
            module = root / profile.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(profile.with_suffix(".cfg").read_text())
            verify(module, name, mutant=invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
