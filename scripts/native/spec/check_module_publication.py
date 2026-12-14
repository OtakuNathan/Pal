"""Verify the two generated projection relations and exact receipt safety."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "kernel"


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

    def check(module, name, support=None, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support is not None:
            command += ["--support-module", support]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-publication-tlc-") as directory:
        work = Path(directory)
        for dsl, relation, terminals, safety, mutations in (
            ("module_publication_phase", "ModulePublicationPhase", "{}",
             "ModulePublicationSafety", (
                 ("stale_commit", '/\\ Next /\\ event\'="ApplyOK" /\\ attempted\' \\in 1..4 /\\ attempted\'=ticket',
                  '/\\ Next /\\ event\'="ApplyOK" /\\ attempted\' \\in 1..4', "CommitExact"),
                 ("commit_failed", '/\\ UNCHANGED <<committed,candidate>>\n\nCleanup',
                  '/\\ committed\'=candidate /\\ UNCHANGED candidate\n\nCleanup', "CommitExact"),
                 ("forget_pending", '/\\ pending\'=candidate /\\ serial\'=serial+1',
                  '/\\ pending\'=0 /\\ serial\'=serial+1', "PendingExact"),
             )),
            ("module_compensation_phase", "ModuleCompensationPhase", '{"Done"}',
             "ModuleCompensationSafety", (
                 ("repeat_withdraw", '/\\ state="Restore" /\\ last\'="restorefailed"\n  /\\ UNCHANGED <<state,event,previous,target,withdrawn,restored,retiring>>',
                  '/\\ state="Restore" /\\ last\'="restorefailed"\n  /\\ withdrawn\'=[withdrawn EXCEPT ![target]=@+1]\n  /\\ UNCHANGED <<state,event,previous,target,restored,retiring>>',
                  "DoNotRepeat"),
                 ("discard_wrong_target", 'target\'=IF state="Restore" THEN previous ELSE target',
                  "target'=target", "ExactDiscard"),
             )),
        ):
            emitter = work / (dsl + "-emitter")
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                f'-DSM_DEF="{dsl}.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
                "--check", "--terminals", terminals)
            phase = SPEC / (relation + ".tla")
            product = SPEC / (safety + ".tla")
            check(phase, relation)
            check(product, safety, phase)
            source = product.read_text()
            for name, old, new, invariant in mutations:
                if old not in source:
                    raise RuntimeError(f"mutation source missing: {name}")
                path = work / name
                path.mkdir()
                module = path / product.name
                module.write_text(source.replace(old, new, 1))
                module.with_suffix(".cfg").write_text(
                    f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
                check(module, name, phase, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
