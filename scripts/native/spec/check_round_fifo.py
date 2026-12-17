"""Verify the generated queued-round FIFO lifecycle and its bounded safety model."""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "persistence"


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
        subprocess.run([str(item) for item in command], check=True)

    def check(module, name, *, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", SPEC / "RoundQueuePhase.tla"]
        if invariant is not None:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-round-fifo-") as temp:
        work = Path(temp)
        topology = SPEC / "RoundQueuePhase.tla"
        emitter = work / topology.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="round_queue_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", "{}")
        check(topology, topology.stem)
        safety = SPEC / "RoundQueueSafety.tla"
        check(safety, safety.stem, support=True)
        source = safety.read_text()
        for name, before, after, invariant in (
            ("barrier_before_drain", '/\\ state="Queued" /\\ pending=0 /\\ ~failed /\\ committed < MaxSeq\n  /\\ Next /\\ event\'="BarrierJoined"',
             '/\\ state="Queued" /\\ ~failed /\\ committed < MaxSeq\n  /\\ Next /\\ event\'="BarrierJoined"', "JoinedDrained"),
            ("flush_before_drain", '/\\ state="Queued" /\\ pending=0 /\\ ~failed\n  /\\ Next /\\ event\'="FlushJoined"',
             '/\\ state="Queued" /\\ ~failed\n  /\\ Next /\\ event\'="FlushJoined"', "JoinedDrained"),
            ("join_ignores_failure", '/\\ state="Queued" /\\ pending=0 /\\ ~failed /\\ committed < MaxSeq\n  /\\ Next /\\ event\'="BarrierJoined"',
             '/\\ state="Queued" /\\ pending=0 /\\ committed < MaxSeq\n  /\\ Next /\\ event\'="BarrierJoined"', "JoinedNoFailure"),
            ("queue_unbounded", '/\\ state \\in {"Empty","Queued"} /\\ pending < Max',
             '/\\ state \\in {"Empty","Queued"}', "QueueBound"),
            ("barrier_skips_own_delta", '/\\ committed\'=committed+1 /\\ visible\'=committed+1 /\\ last\'="barrier-joined"',
             '/\\ committed\'=committed+1 /\\ visible\'=committed /\\ last\'="barrier-joined"', "JoinedExposesAll"),
        ):
            if source.count(before) != 1:
                raise AssertionError(f"mutant {name} did not match the model")
            path = work / name
            path.mkdir()
            module = path / safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, support=True, invariant=invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
