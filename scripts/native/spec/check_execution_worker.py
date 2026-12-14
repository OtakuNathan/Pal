"""Verify worker lifecycle and the generated parent-ticket release guards."""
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

    def check(module: Path, name: str, support: tuple[Path, ...] = (),
              invariant: str | None = None) -> None:
        command = [sys.executable, str(tool), "check", "--module", str(module),
                   "--jar", str(jar), "--output", str(output / name),
                   "--workers", "1", "--heap", "128m", "--timeout", "60"]
        for dependency in support:
            command.extend(("--support-module", str(dependency)))
        if invariant is not None:
            command.extend(("--kind", "mutant", "--expect-invariant", invariant))
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-execution-worker-") as temp:
        work = Path(temp)
        process = "local_process_phase.inc"
        emitter = work / "process"
        emit(DSL, process, emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Settled"}')
        relation = SPEC / "LocalProcessPhase.tla"
        safety = SPEC / "LocalProcessSafety.tla"
        check(relation, relation.stem)
        check(safety, safety.stem, (relation,))
        for name, transition in [
            ("double_stop", "ON(Stopping, Stop, Stopping)"),
            ("late_signal", "ON(Collecting, Stop, Stopping)"),
            ("release_live", "ON(Running, Deliver, Settled)"),
            ("spawn_again", "ON(Running, Spawn, Running)"),
        ]:
            mutant = work / name
            mutant.mkdir()
            source = (DSL / process).read_text()
            (mutant / process).write_text(source.replace("END_MACHINE", f"  {transition}\nEND_MACHINE"))
            image = mutant / "emitter"
            emit(mutant, process, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", '{"Settled"}')
            check(safety, name, (mutant / relation.name,), "OwnedChild")

        delivery = "tool_delivery_phase.inc"
        emitter = work / "delivery"
        emit(DSL, delivery, emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Settled"}')
        relation = SPEC / "ToolDeliveryPhase.tla"
        safety = SPEC / "ToolDeliverySafety.tla"
        check(relation, relation.stem)
        check(safety, safety.stem, (relation,))
        for name, transition in [
            ("premature_ack", "ON(Reserved, StartAck, Acknowledging)"),
            ("replay_commit", "ON(Refused, StartCommit, Committing)"),
            ("late_abort", "ON(Committed, StartAbort, Aborting)"),
        ]:
            mutant = work / name
            mutant.mkdir()
            source = (DSL / delivery).read_text()
            (mutant / delivery).write_text(source.replace("END_MACHINE", f"  {transition}\nEND_MACHINE"))
            image = mutant / "emitter"
            emit(mutant, delivery, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", '{"Settled"}')
            check(safety, name, (mutant / relation.name,), "OrderedDelivery")

        filename, phase = "worker_phase.inc", "ExecutionWorkerPhase"
        executable = work / phase
        parent = SPEC / "ExecutionGateTicket.tla"
        gate_emitter = work / "gate"
        emit(DSL, "lifecycle_ticket_phase.inc", gate_emitter)
        run(sys.executable, tool, "generate", "--emitter", gate_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Released", "Refused"}')
        emit(DSL, filename, executable)
        run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
            "--check", "--terminals", '{"Settled"}')
        check(SPEC / f"{phase}.tla", phase)
        check(SPEC / "ExecutionWorkerSafety.tla", "worker_safety", (SPEC / f"{phase}.tla", parent))

        for name, before, after, invariant in [
            ("claim_after_cancel", "END_MACHINE", "  ON(CancelledQueued, Claim, Running)\nEND_MACHINE", "NoStartAfterCancel"),
            ("cancel_is_completion", "ON(Running, Cancel, Cancelling)", "ON(Running, Cancel, Settled)", "NoEarlySettlement"),
        ]:
            mutant = work / name
            mutant.mkdir()
            text = (DSL / filename).read_text()
            assert before in text
            (mutant / filename).write_text(text.replace(before, after))
            image = mutant / "emitter"
            emit(mutant, filename, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", '{"Settled"}')
            check(SPEC / "ExecutionWorkerSafety.tla", name, (mutant / f"{phase}.tla", parent), invariant)

        safety = SPEC / "ExecutionWorkerSafety.tla"
        text = safety.read_text()
        for name, before, after, invariant in [
            ("settle_before_exit", '  /\\ observed \\in {"returned","raised"}', "", "NoEarlySettlement"),
            ("release_before_settlement", "  /\\ ~attached", "", "NoEarlyRelease"),
        ]:
            mutant = work / name
            mutant.mkdir()
            assert before in text
            (mutant / safety.name).write_text(text.replace(before, after, 1))
            (mutant / safety.with_suffix(".cfg").name).write_text(safety.with_suffix(".cfg").read_text())
            check(mutant / safety.name, name, (SPEC / f"{phase}.tla", parent), invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
