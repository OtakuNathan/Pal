"""Verify native dynamic model publication, admission and reclamation."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parent
DSL = SPEC.parent / "model"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    tool = jacquard / "tools/tla.py"
    expected = json.loads((SPEC.parents[2] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")

    def run(*command):
        subprocess.run([str(arg) for arg in command], check=True)

    topologies = (("registry_phase.inc", "ModelRegistryPhase", "Closed"),
                  ("generation_phase.inc", "ModelGenerationPhase", "Reclaimable"))
    modules = [SPEC / (name + ".tla") for _, name, _ in topologies]

    def check(module, name, *, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            for topology in modules:
                command += ["--support-module", topology]
        if invariant is not None:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-model-registry-tlc-") as temp:
        work = Path(temp)
        for definition, name, terminal in topologies:
            executable = work / name
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                f'-DSM_DEF="{definition}"', jacquard / "tools/emit_tla.cpp", "-o", executable)
            run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
                "--check", "--terminals", "{"+json.dumps(terminal)+"}")
            check(SPEC / f"{name}.tla", name)
        safety = SPEC / "ModelRegistrySafety.tla"
        check(safety, safety.stem, support=True)
        mutants = (
            ("stale_start", r'/\ generation="Active" /\ pending>0 /\ stack<Limit',
             r'/\ generation \in {"Active","Retired"} /\ pending>0 /\ stack<Limit', "NewOnlyActive"),
            ("live_handle_unload", r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0 /\ streams=0',
             r'/\ generation="Retired" /\ pending=0 /\ stack=0 /\ streams=0', "ReclaimSafe"),
            ("prepared_unload", r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0 /\ streams=0',
             r'/\ generation="Retired" /\ handles=0 /\ stack=0 /\ streams=0', "ReclaimSafe"),
            ("callback_unload", r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0 /\ streams=0',
             r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ streams=0', "ReclaimSafe"),
            ("stream_unload", r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0 /\ streams=0',
             r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0', "ReclaimSafe"),
            ("premature_registry_join", r'/\ registry="Draining" /\ generation="Reclaimable"',
             r'/\ registry="Draining"', "ClosedJoined"),
        )
        original = safety.read_text()
        for name, before, after, invariant in mutants:
            path = work / name
            path.mkdir()
            if before not in original:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / safety.name
            module.write_text(original.replace(before, after, 1))
            (path / "ModelRegistrySafety.cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, support=True, invariant=invariant)
        replacement = SPEC / "ModelRegistryReplacement.tla"
        check(replacement, replacement.stem, support=True)
        replacement_mutants = (
            ("replace_keeps_old", r""" /\ A!Next /\ ae'="Retire" """.strip(),
             r"/\ UNCHANGED <<a,ae>>", "ExactActiveIndex"),
            ("replace_stale_index", r""" /\ active'=2 /\ last'="replace" """.strip(),
             r""" /\ active'=1 /\ last'="replace" """.strip(), "ExactActiveIndex"),
            ("bind_wrong_generation", r""" /\ selected'=active /\ last'="bind" """.strip(),
             r""" /\ selected' \in {1,2} /\ last'="bind" """.strip(), "ExactBind"),
        )
        source = replacement.read_text()
        for name, before, after, invariant in replacement_mutants:
            path = work / name
            path.mkdir()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / replacement.name
            module.write_text(source.replace(before, after, 1))
            (path / "ModelRegistryReplacement.cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, support=True, invariant=invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
