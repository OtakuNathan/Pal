"""Verify generated module work admission and exact generation retirement."""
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

    phase = SPEC / "ModuleBackgroundPhase.tla"
    safety = SPEC / "ModuleBackgroundSafety.tla"

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", phase]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-module-background-tlc-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="module_background_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", "{}")
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        for name, old, new, invariant in (
            ("retire_busy", '/\\ generation#0 /\\ active={} /\\ Next /\\ event\'="Retire"',
             '/\\ generation#0 /\\ Next /\\ event\'="Retire"', "NoRetiredWork"),
            ("unload_busy", '/\\ generation#0 /\\ active={} /\\ generation\'=0',
             '/\\ generation#0 /\\ generation\'=0', "NoUnloadWithWork"),
            ("acquire_retired", '/\\ generation#0 /\\ serial<4 /\\ Next /\\ event\'="Acquire"',
             '/\\ generation#0 /\\ serial<4 /\\ state\'=state /\\ event\'="Acquire"', "NoAcquireRetired"),
            ("foreign_close", "IF selectedGeneration'=generation THEN active",
             "IF TRUE THEN active", "ExactClose"),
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
        inventory = SPEC / "PluginInventoryObservationSafety.tla"
        check(inventory, "plugin_inventory_observation", True)
        source = inventory.read_text()
        for name, old, new, invariant in (
            ("inventory_root_changed", 'IF before /\\ root /\\ observation="good"',
             'IF before /\\ observation="good"', "ReceiptRequiresAdmission"),
            ("inventory_failed_read", 'IF before /\\ root /\\ observation="good"',
             'IF before /\\ root', "ReceiptRequiresObservation"),
            ("inventory_retire_busy", "/\\ ~held /\\ Next /\\ event'=\"Retire\"",
             "/\\ Next /\\ event'=\"Retire\"", "NoRetiredWork"),
        ):
            assert source.count(old) == 1
            path = work / name
            path.mkdir()
            module = path / inventory.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
