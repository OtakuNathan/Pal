"""Verify generated journal lifecycle, authenticated cursor and writer fence."""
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
        subprocess.run([str(arg) for arg in command], check=True)

    topology = SPEC / "ResidentJournalPhase.tla"
    safety = SPEC / "ResidentJournalSafety.tla"

    def check(module, name, *, support=False, invariant=None, support_module=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support or support_module is not None:
            command += ["--support-module", topology if support_module is None else support_module]
        if invariant is not None:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-journal-tlc-") as temp:
        work = Path(temp)
        executable = work / topology.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="journal_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", executable)
        run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(topology, topology.stem)
        check(safety, safety.stem, support=True)
        cleanup = SPEC / "ResidentSnapshotCleanupSafety.tla"
        check(cleanup, cleanup.stem, support=True)
        cleanup_source = cleanup.read_text()
        for name, before, after, invariant in (
            ("cleanup_before_archive", r"/\ guarded /\ debt#{} /\ archiveReady", r"/\ guarded /\ debt#{}", "EffectNeedsArchive"),
            ("cleanup_unbound", r"\E ref \in debt:", r"\E ref \in refs:", "ExactDeletion"),
            ("cleanup_early_ack", r'/\ state="Ready" /\ exact /\ guarded /\ debt#{} /\ confirmed=debt',
             r'/\ state="Ready" /\ exact /\ guarded /\ debt#{}', "NoEarlyAck"),
            ("cleanup_early_publish", r'/\ acknowledged /\ state="Ready" /\ ~published',
             r'/\ state="Ready" /\ ~published', "NoEarlyPublication"),
        ):
            path = work / name
            path.mkdir()
            assert before in cleanup_source
            module = path / cleanup.name
            module.write_text(cleanup_source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, support=True, invariant=invariant)
        mutants = (
            ("stale_writer", 'state="Ready" /\\ cursor=visible /\\ readers=0', 'state="Ready" /\\ readers=0', "ExactCommit"),
            ("reader_fence", 'state="Ready" /\\ cursor=visible /\\ readers=0', 'state="Ready" /\\ cursor=visible', "WriterFenced"),
            ("uncertain_cursor", 'UNCHANGED <<cursor,durable,readers>>', "cursor'=visible' /\\ UNCHANGED <<durable,readers>>", "UnknownKeepsCursor"),
            ("unauthorized_reset", '/\\ operator\n       /\\ authorized', '/\\ authorized', "ResetAuthorized"),
        )
        original = safety.read_text()
        for name, before, after, invariant in mutants:
            path = work / name
            path.mkdir()
            if before not in original:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / safety.name
            module.write_text(original.replace(before, after, 1))
            (path / "ResidentJournalSafety.cfg").write_text((SPEC / "ResidentJournalSafety.cfg").read_text())
            check(module, name, support=True, invariant=invariant)
        revision = SPEC / "ResidentHistoryRevision.tla"
        check(revision, revision.stem)
        revision_mutants = (
            ("history_stale_base", r"/\ (capture.base=Empty \/ capture.base=ack)", r"/\ TRUE", "ExactImage"),
            ("history_missing_changes", r"/\ capture.changed=Required(capture.base,capture.current)", r"/\ TRUE", "ExactImage"),
            ("history_unknown_ack", "/\\ ack'=Empty /\\ last'=\"unknown\"", "/\\ ack'=capture.current /\\ last'=\"unknown\"", "UnknownInvalidates"),
        )
        original_revision = revision.read_text()
        for name, before, after, invariant in revision_mutants:
            path = work / name
            path.mkdir()
            if before not in original_revision:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / revision.name
            module.write_text(original_revision.replace(before, after, 1))
            # Check the intended counterexample rather than the next implied
            # invariant reported by a different TLC state exploration order.
            (path / "ResidentHistoryRevision.cfg").write_text(f"SPECIFICATION Spec\nINVARIANT {invariant}\n")
            check(module, name, invariant=invariant)
        slot = SPEC / "ResidentJournalSlot.tla"
        slot_safety = SPEC / "ResidentJournalSlotSafety.tla"
        slot_emitter = work / slot.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="journal_slot.inc"', jacquard / "tools/emit_tla.cpp", "-o", slot_emitter)
        run(sys.executable, tool, "generate", "--emitter", slot_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(slot, slot.stem)
        check(slot_safety, slot_safety.stem, support_module=slot)
        slot_mutants = (
            ("journal_wrong_ticket", r"/\ claimed=pending", r"/\ TRUE", "ExactJoin"),
            ("journal_early_take", r'/\ state="Running" /\ receipt=pending /\ wake',
             r'/\ state="Running" /\ receipt=pending', "WakeHasReceipt"),
            ("journal_cancel_drops_ticket", r"/\ UNCHANGED <<state,event,next,pending,receipt,wake,notifyDue,joined>>",
             r"/\ pending'=0 /\ UNCHANGED <<state,event,next,receipt,wake,notifyDue,joined>>", "CancelledKeepsTicket"),
        )
        source = slot_safety.read_text()
        for name, before, after, invariant in slot_mutants:
            path = work / name
            path.mkdir()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / slot_safety.name
            module.write_text(source.replace(before, after, 1))
            (path / "ResidentJournalSlotSafety.cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, support_module=slot)

        memory = SPEC / "NativeMemoryCheckpointSafety.tla"
        check(memory, memory.stem, support_module=slot)
        memory_source = memory.read_text()
        for name, before, after, invariant in (
            ("memory_wrong_graph", r"/\ (bound=0 \/ bound=t)", r"/\ TRUE", "NoWrongGraph"),
            ("memory_failed_ack", "  /\\ IF clean\n       THEN", "  /\\ IF TRUE\n       THEN", "FailureClearsObservation"),
        ):
            path = work / name
            path.mkdir()
            assert memory_source.count(before) == 1
            module = path / memory.name
            module.write_text(memory_source.replace(before, after, 1))
            (path / memory.with_suffix(".cfg").name).write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, support_module=slot)

        lane = SPEC / "ResidentStorageLaneSafety.tla"
        check(lane, lane.stem, support_module=slot)
        lane_source = lane.read_text()
        for name, before, after, invariant in (
            ("archive_without_journal_guard", '  /\\ js="Idle"\n', '  /\\ TRUE\n', "SingleFlight"),
            ("partial_storage_close", "  /\\ A!Next /\\ ae'=\"Close\"", '  /\\ UNCHANGED <<ars,ae>>', "CloseTogether"),
        ):
            path = work / name
            path.mkdir()
            assert lane_source.count(before) == 1
            module = path / lane.name
            module.write_text(lane_source.replace(before, after, 1))
            (path / lane.with_suffix(".cfg").name).write_text(f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, support_module=slot)
        bound = SPEC / "ArchiveCheckpointFence.tla"
        check(bound, bound.stem, support_module=slot)
        bound_source = bound.read_text()
        for name, before, after, invariant in (
            ("archive_stale_head", r' /\ ~held /\ pending = head', r' /\ ~held', "FenceExact"),
            ("archive_writer_during_effect", r'/\ ~held /\ head < 3', r'/\ head < 3', "FenceExact"),
            ("archive_effect_without_guard", "  /\\ held\n", "  /\\ TRUE\n", "ArchiveExact"),
        ):
            path = work / name
            path.mkdir()
            assert bound_source.count(before) == 1
            module = path / bound.name
            module.write_text(bound_source.replace(before, after, 1))
            (path / bound.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, support_module=slot)
    # The reset storage pipeline has its own generated relation and
    # receipt guards; include it in the same full persistence gate.
    run(sys.executable, Path(__file__).resolve().with_name("check_reset_commit.py"), "--jacquard", jacquard,
        "--jar", jar, "--output", output / "reset_commit", "--cxx", args.cxx)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
