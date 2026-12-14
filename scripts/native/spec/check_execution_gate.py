"""Verify both generated lifecycle relations and their bounded safety models."""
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

    def emit(source: Path, filename: str, executable: Path) -> None:
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{source}",
            f'-DSM_DEF="{filename}"', jacquard / "tools/emit_tla.cpp", "-o", executable)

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

    with tempfile.TemporaryDirectory(prefix="pal-execution-gate-") as temp:
        work = Path(temp)
        cases = [
            ("lifecycle_gate_phase.inc", "ExecutionGatePhase", "ExecutionGateSafety", '{}'),
            ("lifecycle_ticket_phase.inc", "ExecutionGateTicket", "ExecutionGateTicketSafety",
             '{"Released", "Refused"}'),
        ]
        for filename, phase, safety, terminals in cases:
            executable = work / phase
            emit(DSL, filename, executable)
            run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
                "--check", "--terminals", terminals)
            check(SPEC / f"{phase}.tla", phase)
            check(SPEC / f"{safety}.tla", safety, SPEC / f"{phase}.tla")

        for name, filename, phase, safety, terminals, before, after, invariant in [
            ("wrong_writer_phase", *cases[0], "ON(Idle, Writer, Exclusive)",
             "ON(Idle, Writer, Shared)", "PhaseCoherent"),
            ("release_queued", *cases[1], "END_MACHINE",
             "  ON(Queued, Release, Released)\nEND_MACHINE", "ReleaseNeedsGrant"),
            ("regrant_released", *cases[1], "END_MACHINE",
             "  ON(Released, Grant, Granted)\nEND_MACHINE", "OneUse"),
        ]:
            mutant = work / name
            mutant.mkdir()
            (mutant / filename).write_text((DSL / filename).read_text().replace(before, after))
            image = mutant / "emitter"
            emit(mutant, filename, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", terminals)
            check(SPEC / f"{safety}.tla", name, mutant / f"{phase}.tla", invariant)

        mutant = work / "reader_bypasses_writer"
        mutant.mkdir()
        safety = SPEC / "ExecutionGateSafety.tla"
        original = safety.read_text()
        start = original.index("ReadFirst ==")
        text = original[:start] + original[start:].replace(r" /\ waiting=0", "")
        (mutant / safety.name).write_text(text)
        (mutant / safety.with_suffix(".cfg").name).write_text(safety.with_suffix(".cfg").read_text())
        check(mutant / safety.name, "reader_bypasses_writer", SPEC / "ExecutionGatePhase.tla", "WriterPreferred")

        mutant = work / "refuse_before_credit_return"
        mutant.mkdir()
        safety = SPEC / "ExecutionGateTicketSafety.tla"
        original = safety.read_text()
        guard = r'state="Refused" /\ ~credit /\ ~notified'
        assert original.count(guard) == 1
        (mutant / safety.name).write_text(original.replace(guard, r'state="Refused" /\ ~notified'))
        (mutant / safety.with_suffix(".cfg").name).write_text(safety.with_suffix(".cfg").read_text())
        check(mutant / safety.name, mutant.name, SPEC / "ExecutionGateTicket.tla", "QuiescentOnRefusal")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
