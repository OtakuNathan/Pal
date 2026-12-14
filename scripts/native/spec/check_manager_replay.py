"""Verify generated Manager replay identity custody and bounded receipt safety."""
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
DSL = SPEC.parent / "model"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((ROOT / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match project pin")
    tool = jacquard / "tools/tla.py"
    phase = SPEC / "ManagerReplayPhase.tla"
    safety = SPEC / "ManagerReplaySafety.tla"

    def run(*values):
        subprocess.run([str(value) for value in values], check=True)

    def check(module, name, *, safety_spec=False, invariant=None):
        cmd = [sys.executable, tool, "check", "--module", module, "--jar", jar,
               "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if safety_spec:
            cmd += ["--support-module", phase]
        if invariant:
            cmd += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*cmd)

    with tempfile.TemporaryDirectory(prefix="pal-manager-replay-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="manager_replay_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check",
            "--terminals", '{"Retired"}')
        check(phase, "phase")
        check(safety, "safety", safety_spec=True)
        source = safety.read_text()
        for name, before, after, invariant in (
            ("retire_kept", '/\\ event\'="Retire" /\\ ~desired', '/\\ event\'="Retire"', "RetirementFence"),
            ("reserve_full", "/\\ proofs < Limit", "", "ReserveCapacity"),
            ("duplicate_seed", '/\\ state # "Retired" /\\ seeds=0', '/\\ state # "Retired"', "OneSeed"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, safety_spec=True, invariant=invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
