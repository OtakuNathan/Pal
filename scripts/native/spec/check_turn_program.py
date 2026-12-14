"""Check the resident turn program's generated stages and guarded receipt safety."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "kernel" / "turn_program_phase.inc"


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

    def emit(source: Path, executable: Path, definition: str = "turn_program_phase.inc"):
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{source}",
            f'-DSM_DEF="{definition}"', jacquard / "tools/emit_tla.cpp", "-o", executable)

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

    with tempfile.TemporaryDirectory(prefix="pal-turn-program-") as temp:
        work = Path(temp)
        emitter = work / "emitter"
        foreground_emitter = work / "foreground-emitter"
        emit(DSL.parent, foreground_emitter, "foreground_phase.inc")
        run(sys.executable, tool, "generate", "--emitter", foreground_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Returned", "Withdrawn"}')
        foreground = SPEC / "ForegroundPhase.tla"
        handoff = SPEC / "ForegroundHandoff.tla"
        check(foreground, "foreground-phase")
        check(handoff, "foreground-handoff", foreground)
        premature = work / handoff.name
        premature.write_text(replace_one(handoff.read_text(), 'state = "Returned"', 'state = "Driving"'))
        (work / "ForegroundHandoff.cfg").write_text((SPEC / "ForegroundHandoff.cfg").read_text())
        check(premature, "early-foreground-join", foreground, "JoinAfterReturn")
        resource_emitter = work / "resource-emitter"
        emit(DSL.parent, resource_emitter, "round_resource_phase.inc")
        run(sys.executable, tool, "generate", "--emitter", resource_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        resource_phase = SPEC / "RoundResourcePhase.tla"
        resource_safety = SPEC / "RoundResourceSafety.tla"
        check(resource_phase, "round-resource-phase")
        check(resource_safety, "round-resource-safety", resource_phase)
        for name, before, after, invariant in (
            ("round_early_complete", "(event' = \"Complete\" /\\ requireJoin => joined)", 'TRUE', "JoinBeforeCompletion"),
            ("round_unjoined_cancel", 'state = "Generating" /\\ submitted /\\ joined',
             'state = "Generating" /\\ submitted', "CancelEvidence"),
            ("round_early_submission", 'Submission == /\\ state = "Generating" /\\ ~joined',
             'Submission == /\\ state = "Fresh" /\\ ~joined', "EvidenceAfterStart"),
        ):
            mutant_dir = work / name
            mutant_dir.mkdir()
            mutant = mutant_dir / resource_safety.name
            mutant.write_text(replace_one(resource_safety.read_text(), before, after))
            (mutant_dir / "RoundResourceSafety.cfg").write_text((SPEC / "RoundResourceSafety.cfg").read_text())
            check(mutant, name, resource_phase, invariant)
        mode_emitter = work / "mode-emitter"
        emit(DSL.parent, mode_emitter, "tool_loop_mode.inc")
        run(sys.executable, tool, "generate", "--emitter", mode_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Finalization"}')
        check(SPEC / "ToolLoopMode.tla", "tool-loop-mode")
        emit(DSL.parent, emitter)
        terminals = '{"Released"}'
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", terminals)
        phase = SPEC / "TurnProgramPhase.tla"
        safety = SPEC / "TurnProgramSafety.tla"
        check(phase, "phase")
        check(safety, "safety", phase)

        for name, original, replacement, invariant in (
            ("accept_without_draft", "ON(Preflight, GenerateReady, Generate)", "ON(Preflight, GenerateReady, Accept)", "DraftBeforeAccept"),
            ("call_before_publish", "ON(Generate, DraftReady, Accept)", "ON(Generate, DraftReady, Invoke)", "AcceptedBeforeExecution"),
            ("seal_unsettled_calls", "ON(Accept, CallsReady, Invoke)", "ON(Accept, CallsReady, Seal)", "SealingHasNoCalls"),
            ("reuse_released_program", "ON(Close, Release, Released)", "ON(Close, Release, Preflight)", "ReleaseByReceipt"),
            ("release_without_close", "ON(Open, Opened, Preflight)", "ON(Open, Opened, Released)", "ReleaseByReceipt"),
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
            ("wrong_offered_position", 'offeredIndex\' = IF state = "Invoke" THEN nextIndex ELSE offeredIndex',
             'offeredIndex\' = IF state = "Invoke" THEN nextIndex + 1 ELSE offeredIndex', "NoWrongPosition"),
            ("wrong_offered_sequence", 'offeredSequence\' = IF state = "Invoke" THEN toolSequence ELSE offeredSequence',
             'offeredSequence\' = IF state = "Invoke" THEN toolSequence + 1 ELSE offeredSequence', "NoWrongPosition"),
            ("missing_sequence_advance", 'THEN toolSequence + 1 ELSE toolSequence',
             'THEN toolSequence ELSE toolSequence', "ExactToolSequence"),
            ("missing_position_advance", 'THEN nextIndex + 1 ELSE nextIndex',
             'THEN nextIndex ELSE nextIndex', "ExactCallPosition"),
            ("finalization_accepts_batch", '  /\\ (state = "Accept" /\\ finalizing => event\' = "SealReady" /\\ answer\')\n',
             "", "NoFinalizationBatch"),
            ("finalization_reset", 'ELSE {finalizing}\n  /\\ finalizeSeen',
             'ELSE IF event\' = "NextRound" THEN {FALSE} ELSE {finalizing}\n  /\\ finalizeSeen', "FinalizationIsSticky"),
            ("success_without_receipt", '/\\ state \\in Active /\\ state # "Reply" /\\ outstanding = state',
             '/\\ state \\in Active /\\ state # "Reply"', "NoUnjoinedAdvance"),
            ("launch_after_stop", '  /\\ ~stopPending\n  /\\ (~stopLatched',
             '  /\\ (~stopLatched', "NoLaunchAfterStop"),
            ("stopped_seal_replies", '(event\' = "ReplyReady" => ~stopLatched /\\ answer)',
             '(event\' = "ReplyReady" => answer)', "NoStoppedSealReply"),
        ):
            mutant = work / name
            mutant.mkdir()
            (mutant / safety.name).write_text(replace_one(safety.read_text(), original, replacement))
            (mutant / "TurnProgramSafety.cfg").write_text((SPEC / "TurnProgramSafety.cfg").read_text())
            check(mutant / safety.name, name, phase, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
