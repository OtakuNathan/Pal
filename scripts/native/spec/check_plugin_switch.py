"""Check generated plugin switch fences and exact generation receipts."""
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

    with tempfile.TemporaryDirectory(prefix="pal-plugin-switch-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        suites = (
            ("plugin_switch_phase.inc", "PluginSwitch", (
                ("stale", "receipt' = pending", "TRUE", "NoStale"),
                ("owner", "responder' = previous", "TRUE", "BoundOwner"),
                ("restore", 'THEN candidate ELSE owner', 'THEN pending ELSE owner', "OwnerPublication"),
                ("busy", 'event\' = "Idle" => ~busy', "TRUE", "NoBusy"),
                ("reject", 'IF event\' = "Commit" THEN pending ELSE active', "pending", "Publication"),
            )),
            ("plugin_service_phase.inc", "PluginService", (
                ("retry", "Count < 3", "TRUE", "Bounded"),
                ("generation", "ticket' = generation'", "TRUE", "Fresh"),
                ("early", 'event\' = "Handshake"', 'event\' = "Launch"', "Attached"),
            )),
        )
        for definition, stem, mutants in suites:
            phase = SPEC / f"{stem}Phase.tla"
            safety = SPEC / f"{stem}Safety.tla"
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                f'-DSM_DEF="{definition}"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check",
                "--terminals", '{}')
            check(phase, stem + "Phase")
            check(safety, stem + "Safety", True)
            source = safety.read_text()
            for name, before, after, invariant in mutants:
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
