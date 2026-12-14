"""Check generation writer-token topology and ordered guard/marker safety."""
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
    def check(module, name, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)
    with tempfile.TemporaryDirectory(prefix="pal-generation-fence-") as work:
        directory = Path(work)
        emitter = directory / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{SPEC.parent / 'history'}",
            '-DSM_DEF="generation_fence_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check",
            "--terminals", '{"Released", "Abandoned"}')
        check(SPEC / "GenerationFencePhase.tla", "phase")
        safety = SPEC / "GenerationFenceSafety.tla"
        check(safety, "safety")
        source = safety.read_text()
        for name, old, new, invariant in (
            ("marker_first", 'step = "closed" /\\ ~guard /\\ ~marker', 'step = "acquiring" /\\ ~marker', "HeldClosed"),
            ("early_release", '/\\ IF retired THEN ~guard ELSE guard', '/\\ TRUE', "ReleasedExact"),
            ("retired_writable", '/\\ marker /\\ ~guard /\\ ~retired', '/\\ marker /\\ ~retired', "RetiredReadOnly"),
        ):
            if old not in source:
                raise RuntimeError(f"mutant source missing: {name}")
            path = directory / name
            path.mkdir()
            module = path / safety.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
