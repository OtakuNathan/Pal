"""Check the generated streaming-round topology and ownership safety."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "history" / "round_phase.inc"


def run(*args: str | Path) -> None:
    subprocess.run([str(arg) for arg in args], check=True)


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

    def emit(source: Path, executable: Path) -> None:
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{source}",
            '-DSM_DEF="round_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", executable)

    def check(module: Path, name: str, support: Path | None = None,
              invariant: str | None = None) -> None:
        command = [sys.executable, str(tool), "check", "--module", str(module),
                   "--jar", str(jar), "--output", str(output / name),
                   "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support is not None:
            command.extend(("--support-module", str(support)))
        if invariant is not None:
            command.extend(("--kind", "mutant", "--expect-invariant", invariant))
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-history-round-") as temp:
        work = Path(temp)
        emitter = work / "emitter"
        emit(DSL.parent, emitter)
        terminals = '{}'
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", terminals)
        phase = SPEC / "HistoryRoundPhase.tla"
        safety = SPEC / "HistoryRoundSafety.tla"
        check(phase, "phase")
        check(safety, "safety", phase)

        for name, original, replacement, invariant in [
            ("update_before_start", "END_MACHINE", "  ON(Idle, Update, Open)\nEND_MACHINE", "LegalRoundEvent"),
            ("retire_leaves_open", "ON(Open, Retire, Idle)", "ON(Open, Retire, Open)", "DraftCoherence"),
        ]:
            mutant = work / name
            mutant.mkdir()
            (mutant / DSL.name).write_text(DSL.read_text().replace(original, replacement))
            image = mutant / "emitter"
            emit(mutant, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", terminals)
            check(safety, name, mutant / phase.name, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
