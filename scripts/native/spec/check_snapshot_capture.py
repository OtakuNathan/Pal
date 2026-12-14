"""Verify generated capture lifecycle, exact join and exclusive writer handoff."""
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

    def run(*command):
        subprocess.run([str(arg) for arg in command], check=True)

    topology = SPEC / "SnapshotCapturePhase.tla"
    safety = SPEC / "SnapshotCaptureSafety.tla"

    def check(module, name, *, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", topology]
        if invariant is not None:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-capture-tlc-") as temp:
        work = Path(temp)
        executable = work / topology.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="snapshot_capture_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", executable)
        run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(topology, topology.stem)
        check(safety, safety.stem, support=True)
        mutants = (
            ("stale_join", "IF submitted=ticket THEN", "IF TRUE THEN", "ExactJoin"),
            ("alias_writer", "slotOwns'=FALSE /\\ workOwns'=TRUE", "slotOwns'=TRUE /\\ workOwns'=TRUE", "ExclusiveWriter"),
            ("early_credit", "slotOwns'=TRUE /\\ workOwns'=FALSE /\\ credit'=TRUE", "slotOwns'=TRUE /\\ workOwns'=FALSE /\\ credit'=FALSE", "CreditWhileActive"),
            ("publish_append", "published'=FALSE /\\ ticket'=0 /\\ last'=\"join\"", "published'=TRUE /\\ ticket'=0 /\\ last'=\"join\"", "PublishAfterFinish"),
        )
        original = safety.read_text()
        for name, before, after, invariant in mutants:
            path = work / name
            path.mkdir()
            if before not in original:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / safety.name
            module.write_text(original.replace(before, after, 1))
            (path / "SnapshotCaptureSafety.cfg").write_text((SPEC / "SnapshotCaptureSafety.cfg").read_text())
            check(module, name, support=True, invariant=invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
