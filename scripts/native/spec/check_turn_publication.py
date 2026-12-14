"""Check the actual generated turn publication relation and bounded CAS model."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "history" / "turn_publication.inc"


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
            '-DSM_DEF="turn_publication.inc"', jacquard / "tools/emit_tla.cpp", "-o", executable)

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

    with tempfile.TemporaryDirectory(prefix="pal-turn-publication-") as temp:
        work = Path(temp)
        emitter = work / "emitter"
        emit(DSL.parent, emitter)
        terminals = '{"Published", "Discarded"}'
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", terminals)
        phase = SPEC / "TurnPublication.tla"
        cas = SPEC / "TurnPublicationCAS.tla"
        check(phase, "phase")
        check(cas, "cas", phase)
        closure = SPEC / "RecordClosureRollback.tla"
        check(closure, "closure_rollback", phase)
        original_closure = closure.read_text()
        for name, guard, invariant in (
            ("stale_close", r"  /\ token = 1" + "\n", "NoStaleClose"),
            ("stale_closure_rollback", r"  /\ proofToken = token" + "\n", "ExactRollbackAuthority"),
            ("foreign_closure_rollback", r'  /\ proofOwner = "owner" /\ proofTurn = "turn"' + "\n", "ExactRollbackAuthority"),
            ("pending_settlement", r"""  /\ (recordState' # "settled" \/ ~pending)""" + "\n", "ClosedProtocol"),
        ):
            mutant = work / name
            mutant.mkdir()
            assert original_closure.count(guard) == 1, (name, guard)
            (mutant / closure.name).write_text(original_closure.replace(guard, ""))
            (mutant / closure.with_suffix(".cfg").name).write_text(closure.with_suffix(".cfg").read_text())
            check(mutant / closure.name, name, phase, invariant)

        hint = SPEC / "ToolHintPublicationSafety.tla"
        check(hint, "tool_hint", phase)
        original_hint = hint.read_text()
        for name, old, new, invariant in (
            ("hint_failed_success", "candidateHint'=(resultOk' /\\ retained={})", "candidateHint'=(retained={})", "HintExact"),
            ("hint_repeated_success", "candidateHint'=(resultOk' /\\ retained={})", "candidateHint'=resultOk'", "HintExact"),
            ("hint_stale_candidate", "  /\\ epoch=baseEpoch\n", "", "NoStalePublication"),
            ("hint_discard_consumes", "/\\ UNCHANGED <<epoch,baseEpoch,retained,resultOk,candidateHint,delivered,publishedEpoch>>",
             "/\\ retained'=retained \\cup {1} /\\ UNCHANGED <<epoch,baseEpoch,resultOk,candidateHint,delivered,publishedEpoch>>", "NoEarlyConsumption"),
        ):
            mutant = work / name
            mutant.mkdir()
            assert original_hint.count(old) == 1, (name, old)
            (mutant / hint.name).write_text(original_hint.replace(old, new, 1))
            (mutant / hint.with_suffix(".cfg").name).write_text(hint.with_suffix(".cfg").read_text())
            check(mutant / hint.name, name, phase, invariant)

        control = SPEC / "ControlSelectionSafety.tla"
        check(control, "control_selection", phase)
        original_control = control.read_text()
        for name, old, new, invariant in (
            ("control_omits_active", "                  /\\ selected.count=closedCount+(IF active THEN 1 ELSE 0)", "                  /\\ TRUE", "NoActiveOmission"),
            ("control_omits_scoped", "                  /\\ selected.exact\n", "", "NoScopedOmission"),
            ("control_stale_epoch", "                  /\\ selected.epoch=settledEpoch\n", "", "ExactEpoch"),
            ("control_filtered", "                  /\\ ~selected.filtered\n", "", "Unfiltered"),
            ("control_wrong_token", "asked'#0 /\\ asked'=selected.token", "TRUE", "ExactToken"),
        ):
            mutant = work / name
            mutant.mkdir()
            assert original_control.count(old) == 1, (name, old)
            (mutant / control.name).write_text(original_control.replace(old, new, 1))
            (mutant / control.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION ControlSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(mutant / control.name, name, phase, invariant)

        # Dropping the CAS guard permits an older prepared value to overwrite
        # a winner, even though each individual state machine is legal.
        mutant = work / "missing_cas"
        mutant.mkdir()
        original = cas.read_text()
        start = original.index("PublishA ==")
        source = original[:start] + original[start:].replace(r"  /\ epoch = 0" + "\n", "")
        (mutant / cas.name).write_text(source)
        (mutant / cas.with_suffix(".cfg").name).write_text(cas.with_suffix(".cfg").read_text())
        check(mutant / cas.name, "missing_cas", phase, "NoStalePublish")

        # The generated relation itself must not reopen a discarded ticket.
        mutant = work / "reopen_discarded"
        mutant.mkdir()
        (mutant / DSL.name).write_text(DSL.read_text().replace(
            "END_MACHINE", "  ON(Discarded, Publish, Published)\nEND_MACHINE"))
        image = mutant / "emitter"
        emit(mutant, image)
        run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
            "--terminals", terminals)
        check(cas, "reopen_discarded", mutant / phase.name, "TerminalImmutable")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
