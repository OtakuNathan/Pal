"""Verify the generated mount lifecycle and atomic registry safety relations."""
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

    with tempfile.TemporaryDirectory(prefix="pal-execution-registry-") as temp:
        work = Path(temp)
        filename, phase = "mount_phase.inc", "ExecutionMountPhase"
        executable = work / phase
        emit(DSL, filename, executable)
        run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
            "--check", "--terminals", '{"Revoked"}')
        check(SPEC / f"{phase}.tla", phase)
        check(SPEC / "ExecutionMountSafety.tla", "mount_safety", SPEC / f"{phase}.tla")
        check(SPEC / "ExecutionRegistrySafety.tla", "registry_safety", SPEC / f"{phase}.tla")
        human = SPEC / "HumanControlRegistrySafety.tla"
        check(human, "human_control_registry_safety", SPEC / f"{phase}.tla")
        human_mutant = work / "human_stale_dispatch"
        human_mutant.mkdir()
        (human_mutant / human.name).write_text(human.read_text().replace(
            "granted'=(pinned=routes[\"action\"])", "granted'=(routes[\"action\"]#0)"))
        (human_mutant / human.with_suffix(".cfg").name).write_text(human.with_suffix(".cfg").read_text())
        check(human_mutant / human.name, "human_stale_dispatch", SPEC / f"{phase}.tla", "NoStaleDispatch")

        source = human.read_text()
        for name, before, after, invariant in (
            ("human_replace_gap", r"""otherEvent'="Publish"
        /\ routes'=Rows(2)
     \/""", r"""otherEvent'="Publish"
        /\ routes'=Empty
     \/""", "ExactReplacement"),
            ("human_replace_two_revisions", r"""revision'=revision+1 /\ last'="replace" """.strip(),
             r"""revision'=revision+2 /\ last'="replace" """.strip(), "RevisionCAS"),
        ):
            if source.count(before) != 1:
                raise ValueError(f"expected exact mutation target: {before!r}")
            directory = work / name
            directory.mkdir()
            (directory / human.name).write_text(source.replace(before, after, 1))
            (directory / human.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(directory / human.name, name, SPEC / f"{phase}.tla", invariant)

        batch = SPEC / "HumanControlBatchSafety.tla"
        check(batch, "human_control_batch_safety", SPEC / f"{phase}.tla")
        source = batch.read_text()
        for name, before, after, invariant in (
            ("human_batch_partial_install", r"members'=members \cup Batch", r"""members'=members \cup {"memory"}""", "AtomicBatch"),
            ("human_batch_partial_withdraw", r"members'=members \ Batch", r"""members'=members \ {"memory"}""", "AtomicBatch"),
            ("human_batch_alien_withdraw", r"members'=members \ Batch", "members'={}", "PreserveResident"),
            ("human_batch_wrong_revision", r"members'=members \cup Batch /\ generation'=generation+1",
             r"members'=members \cup Batch /\ generation'=generation+2", "RevisionStep"),
            ("human_batch_partial_refusal", r"/\ UNCHANGED <<state,event,memoryState,memoryEvent,modelState,modelEvent,members,generation,held>>"
             + "\n  " + r'''/\ last'="collision"''',
             r"/\ UNCHANGED <<state,event,memoryState,memoryEvent,modelState,modelEvent,generation,held>>"
             + "\n  " + r'''/\ members'=members \cup {"memory"} /\ last'="collision"''', "RefusalUntouched"),
            ("human_batch_stale_admission", r"""allowed'=("memory" \in members)""", "allowed'=TRUE", "ExactAdmission"),
        ):
            if source.count(before) != 1:
                raise ValueError(f"expected exact mutation target: {before!r}")
            directory = work / name
            directory.mkdir()
            (directory / batch.name).write_text(source.replace(before, after, 1))
            (directory / batch.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(directory / batch.name, name, SPEC / f"{phase}.tla", invariant)

        pending_phase = "PendingControlPhase"
        pending_emitter = work / pending_phase
        emit(SPEC.parent / "control", "pending_control_phase.inc", pending_emitter)
        run(sys.executable, tool, "generate", "--emitter", pending_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Retired"}')
        check(SPEC / f"{pending_phase}.tla", pending_phase)
        pending = SPEC / "PendingControlSafety.tla"
        check(pending, "pending_control_safety", SPEC / f"{pending_phase}.tla")
        for name, before, invariant in [
            ("pending_stale", "     /\\ token=generation", "NoStaleAdvance"),
            ("pending_early", '     /\\ (action="Expire" => now>=deadline)', "NoEarlyExpiry"),
            ("pending_expired_entry", "     /\\ (action \\in EntryEvents => now<deadline)", "NoExpiredEntry"),
        ]:
            directory = work / name
            directory.mkdir()
            source = pending.read_text()
            assert before in source
            (directory / pending.name).write_text(source.replace(before, "", 1))
            (directory / pending.with_suffix(".cfg").name).write_text(pending.with_suffix(".cfg").read_text())
            check(directory / pending.name, name, SPEC / f"{pending_phase}.tla", invariant)

        panel = SPEC / "HumanControlPanelSafety.tla"
        check(panel, "human_control_panel", SPEC / f"{pending_phase}.tla")
        for name, before, after, invariant in (
            ("panel_nonhuman", r'/\ input.source="human"', "", "ExactHuman"),
            ("panel_family", r'/\ input.kind=family', "", "ExactFamily"),
            ("panel_scope", r'/\ input.scope=scope', "", "ExactScope"),
            ("panel_revision", r'/\ input.revision=revision', "", "ExactRevision"),
            ("panel_choice", r'/\ input.choice=choice', "", "ExactRevision"),
            ("panel_generation", r'/\ issuedGeneration=generation', "", "ExactGeneration"),
            ("panel_expiry", r'/\ ~expired', "", "NotExpired"),
            ("panel_unmounted", r'IF mounted /\ action \in PanelActions THEN action', r'IF action \in PanelActions THEN action', "ExactPublishedRoute"),
        ):
            source = panel.read_text()
            assert source.count(before) == 1
            directory = work / name
            directory.mkdir()
            module = directory / panel.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION PanelSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, SPEC / f"{pending_phase}.tla", invariant)

        selection_phase = "ModelSelectionCommitPhase"
        selection_emitter = work / selection_phase
        emit(SPEC.parent / "control", "model_selection_commit_phase.inc", selection_emitter)
        run(sys.executable, tool, "generate", "--emitter", selection_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Published", "Failed"}')
        check(SPEC / f"{selection_phase}.tla", selection_phase)
        selection = SPEC / "ModelSelectionCommitSafety.tla"
        check(selection, "model_selection_commit_safety", SPEC / f"{selection_phase}.tla")
        selection_mutant = work / "selection_conflict"
        selection_mutant.mkdir()
        source = selection.read_text()
        guard = '       /\\ (action="AuthorizeSettings" => matches)'
        assert guard in source
        (selection_mutant / selection.name).write_text(source.replace(guard, "", 1))
        (selection_mutant / selection.with_suffix(".cfg").name).write_text(selection.with_suffix(".cfg").read_text())
        check(selection_mutant / selection.name, "selection_conflict", SPEC / f"{selection_phase}.tla", "NoCASConflict")

        mutant = work / "revive"
        mutant.mkdir()
        (mutant / filename).write_text((DSL / filename).read_text().replace(
            "END_MACHINE", "  ON(Revoked, Publish, Published)\nEND_MACHINE"))
        image = mutant / "emitter"
        emit(mutant, filename, image)
        run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
            "--terminals", '{"Revoked"}')
        check(SPEC / "ExecutionMountSafety.tla", "revive", mutant / f"{phase}.tla", "NoRevival")

        safety = SPEC / "ExecutionRegistrySafety.tla"
        text = safety.read_text()
        for name, before, after, invariant in [
            ("stale_cas", "       /\\ expected=revision", "", "RevisionCAS"),
            ("no_revoke", """    Next /\\ event'="Revoke" """.rstrip(), "    UNCHANGED <<state,event>>", "MembershipCoherent"),
            ("stale_grant", 'state \\in {"Published","Private"}\n                      ELSE', 'TRUE\n                      ELSE', "NoStaleAdmission"),
        ]:
            mutant = work / name
            mutant.mkdir()
            assert before in text
            (mutant / safety.name).write_text(text.replace(before, after, 1))
            (mutant / safety.with_suffix(".cfg").name).write_text(safety.with_suffix(".cfg").read_text())
            check(mutant / safety.name, name, SPEC / f"{phase}.tla", invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
