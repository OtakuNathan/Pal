"""Check the generated module-name relation and exact generation ownership."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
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

    phase = SPEC / "ModuleNameRelation.tla"
    safety = SPEC / "ModuleNameRosterSafety.tla"

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", phase]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-module-roster-tlc-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="module_name_relation.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", "{}")
        # Compare the generated native edges to the independently generated
        # legacy ownership reducer (not to another native handwritten table).
        native = {(a.lower(), event.lower(), b.lower()) for a, b, event in re.findall(
            r'state = "([A-Za-z]+)" /\\ state\' = "([A-Za-z]+)" /\\ event\' = "([A-Za-z]+)"',
            phase.read_text())}
        legacy_file = SPEC.parents[1] / "spec/core/ModuleRegistrationReducer.tla"
        legacy = legacy_file.read_text().split("OwnershipEdges == {", 1)[1].split("}", 1)[0]
        legacy_edges = set(re.findall(r'<<"([a-z]+)", "([a-z]+)", "([a-z]+)">>', legacy))
        if not native or native != legacy_edges:
            raise RuntimeError(f"native/legacy name relation mismatch: {native} != {legacy_edges}")
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        for name, old, new, invariant in (
            ("foreign_release", 'IF state="Self" THEN 0 ELSE owner',
             'IF state#"Vacant" THEN 0 ELSE owner', "ExactRelease"),
            ("replace_name", '/\\ Next /\\ event\'="Claim"',
             '/\\ state\'="Self" /\\ event\'="Claim"', "FreshClaim"),
            ("reuse_generation", "serial'=serial+1 /\\ owner'=serial'",
             "serial'=serial /\\ owner'=serial'", "FreshClaim"),
        ):
            if old not in source:
                raise RuntimeError(f"mutant source not found: {name}")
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
