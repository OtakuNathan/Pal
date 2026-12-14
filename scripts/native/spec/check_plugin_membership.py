"""Verify generated plugin membership relation and finite ticket/cleanup guards."""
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
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((ROOT / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match project pin")
    tool = jacquard / "tools/tla.py"
    phase = SPEC / "PluginMembershipPhase.tla"
    safety = SPEC / "PluginMembershipSafety.tla"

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

    with tempfile.TemporaryDirectory(prefix="pal-plugin-membership-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="plugin_membership_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check", "--terminals", "{}")
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        for name, before, after, invariant in (
            ("replace_occupied", "/\\ Next /\\ event'=\"ClaimGeneration\"",
             "/\\ state'=\"Generation\" /\\ event'=\"ClaimGeneration\"", "FreshClaim"),
            ("reuse_ticket", "serial'=serial+1 /\\ ticket'=serial'",
             "serial'=serial /\\ ticket'=serial'", "FreshTicket"),
            ("reuse_generation", "genSerial'=genSerial+1 /\\ generation'=genSerial'",
             "genSerial'=genSerial /\\ generation'=genSerial'", "GenerationAllocation"),
            ("rollback_generation", "generation'=0 /\\ genSerial'=genSerial",
             "generation'=0 /\\ genSerial'=genSerial+1", "RollbackDoesNotAllocateGeneration"),
            ("foreign_ticket", "/\\ selected=ticket /\\ selectedKind=state /\\ joined",
             "/\\ selectedKind=state /\\ joined", "ExactRelease"),
            ("foreign_kind", "/\\ selected=ticket /\\ selectedKind=state /\\ joined",
             "/\\ selected=ticket /\\ joined", "ExactKind"),
            ("early_release", "/\\ selected=ticket /\\ selectedKind=state /\\ joined",
             "/\\ selected=ticket /\\ selectedKind=state", "CleanupRequired"),
        ):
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
