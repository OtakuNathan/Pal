"""Verify the actual generated lifetime/restore relations and guarded safety."""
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
    output.mkdir(parents=True, exist_ok=True)

    def run(*command):
        subprocess.run([str(arg) for arg in command], check=True)

    def check(module, name, support=None, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support is not None:
            command += ["--support-module", support]
        if invariant is not None:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-logical-tlc-") as temp:
        work = Path(temp)
        for dsl, phase, terminal, safety in (
            ("logical_lifetime_phase.inc", "LogicalLifetimePhase", '{"Retired"}', "LogicalLifetimeSafety"),
            ("logical_restore_phase.inc", "LogicalRestorePhase", '{"Published", "Discarded"}', "LogicalRestoreSafety"),
        ):
            executable = work / phase
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                f'-DSM_DEF="{dsl}"', jacquard / "tools/emit_tla.cpp", "-o", executable)
            run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
                "--check", "--terminals", terminal)
            check(SPEC / f"{phase}.tla", phase)
            check(SPEC / f"{safety}.tla", safety, SPEC / f"{phase}.tla")
        mutants = (
            ("late_record", "LogicalLifetimeSafety", "LogicalLifetimePhase",
             ' /\\ state="Live" /\\ ownerState="Live"', ' /\\ ownerState="Live"', "RetiredNoAuthority"),
            ("wrong_candidate", "LogicalRestoreSafety", "LogicalRestorePhase",
             'candidate#0 /\\ requested=candidate', 'candidate#0', "NoStalePublish"),
            ("keep_candidate", "LogicalRestoreSafety", "LogicalRestorePhase",
             '''  /\\ IF candidate#0 THEN Next /\\ event'="Discard"
     ELSE UNCHANGED <<state,event>>
  /\\ candidate'=0''',
             '  /\\ UNCHANGED <<state,event,candidate>>', "MutationDiscards"),
        )
        for name, module, support, before, after, invariant in mutants:
            location = work / name
            location.mkdir()
            original = (SPEC / f"{module}.tla").read_text()
            if before not in original:
                raise AssertionError(f"mutant {name} did not match the model")
            (location / f"{module}.tla").write_text(original.replace(before, after, 1))
            (location / f"{module}.cfg").write_text((SPEC / f"{module}.cfg").read_text())
            check(location / f"{module}.tla", name, SPEC / f"{support}.tla", invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
