"""Verify generated administrative lifecycle selection and exact settlement."""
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

    phase = SPEC / "ModuleLifecyclePhase.tla"
    safety = SPEC / "ModuleLifecycleSafety.tla"

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", phase]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-module-lifecycle-tlc-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="module_lifecycle_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Done"}')
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        for name, old, new, invariant in (
            ("wrong_owner", "selected'=Expected", "selected'=2", "SelectedExact"),
            ("stale_ticket", "/\\ attemptedTicket'=1", "", "SettlementExact"),
            ("foreign_receipt", "/\\ attemptedOwner'=selected", "", "SettlementExact"),
            ("failed_status_changes", 'IF success\' THEN action="detach" ELSE detached',
             '(action="detach")', "StatusExact"),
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
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
