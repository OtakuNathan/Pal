"""Check generated timer transfer and exact terminal receipt ownership."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "kernel" / "timer_transfer_phase.inc"


def run(*args):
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

    def emit(source: Path, executable: Path):
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{source}",
            '-DSM_DEF="timer_transfer_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", executable)

    def check(module: Path, name: str, support: Path | None = None, invariant: str | None = None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support is not None:
            command += ["--support-module", support]
        if invariant is not None:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    def replace_one(source: str, before: str, after: str) -> str:
        if source.count(before) != 1:
            raise ValueError(f"expected exactly one mutant target: {before}")
        return source.replace(before, after)

    with tempfile.TemporaryDirectory(prefix="pal-timer-transfer-") as temp:
        work = Path(temp)
        emitter = work / "emitter"
        emit(DSL.parent, emitter)
        terminals = '{"Settled"}'
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", terminals)
        phase = SPEC / "TimerTransferPhase.tla"
        safety = SPEC / "TimerTransferSafety.tla"
        check(phase, "phase")
        check(safety, "safety", phase)

        for name, original, replacement, invariant in (
            ("arm_discards_registry", "ON(Transferred, Arm, Armed)", "ON(Transferred, Arm, Settled)", "RegistryCoherence"),
            ("terminal_retains_registry", "ON(Transferred, ReportTerminal, Settled)", "ON(Transferred, ReportTerminal, Armed)", "RegistryCoherence"),
            ("due_loses_callback", "ON(Armed, ReportDue, Due)", "ON(Armed, ReportDue, Settled)", "RegistryCoherence"),
            ("transfer_retains_callback", "ON(Due, TransferCallback, Settled)", "ON(Due, TransferCallback, Due)", "RegistryCoherence"),
        ):
            mutant = work / name
            mutant.mkdir()
            (mutant / DSL.name).write_text(replace_one(DSL.read_text(), original, replacement))
            image = mutant / "emitter"
            emit(mutant, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", terminals)
            check(safety, name, mutant / phase.name, invariant)

        for name, original, replacement, invariant in (
            ("join_with_live_registry", '/\\ closing /\\ ~joined /\\ ~registry /\\ ~armPending',
             '/\\ closing /\\ ~joined', "JoinAfterSettlement"),
            ("late_arm_reports_again", "/\\ armPending' = FALSE\n  /\\ UNCHANGED <<state,event,registry,callback,receipts,cancelled,closing,joined>>",
             "/\\ armPending' = FALSE /\\ receipts' = receipts + 1\n  /\\ UNCHANGED <<state,event,registry,callback,cancelled,closing,joined>>", "OneReceipt"),
        ):
            mutant = work / name
            mutant.mkdir()
            (mutant / safety.name).write_text(replace_one(safety.read_text(), original, replacement))
            (mutant / "TimerTransferSafety.cfg").write_text((SPEC / "TimerTransferSafety.cfg").read_text())
            check(mutant / safety.name, name, phase, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
