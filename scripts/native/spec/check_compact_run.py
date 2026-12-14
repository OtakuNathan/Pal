"""Check generated compact-run topology and coupled cut publication.

Requires the pinned local Jacquard source tree and the approved TLC jar.
No dependencies are fetched; all negative mutations are in temporary files.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "history" / "compact_run_phase.inc"


def run(*args: str | Path) -> None:
    subprocess.run([str(arg) for arg in args], check=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True, help="pinned Jacquard source root")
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

    def emit(source_dir: Path, executable: Path) -> None:
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{source_dir}",
            '-DSM_DEF="compact_run_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", executable)

    def check(module: Path, name: str, support: tuple[Path, ...] = (),
              invariant: str | None = None) -> None:
        command = [sys.executable, str(tool), "check", "--module", str(module),
                   "--jar", str(jar), "--output", str(output / name),
                   "--workers", "1", "--heap", "128m", "--timeout", "60"]
        for module_path in support:
            command.extend(("--support-module", str(module_path)))
        if invariant is not None:
            command.extend(("--kind", "mutant", "--expect-invariant", invariant))
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-compact-run-") as temp:
        work = Path(temp)
        emitter = work / "emitter"
        emit(DSL.parent, emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Committed", "Cancelled", "Failed"}')
        phase = SPEC / "CompactRunPhase.tla"
        cut = SPEC / "HistoryCutTxn.tla"
        check(phase, "phase")
        check(SPEC / "CompactRunSafety.tla", "safety", (phase,))
        check(SPEC / "CompactRunPublication.tla", "publication", (phase, cut))
        table = SPEC / "TurnPublication.tla"
        slot = SPEC / "ResidentJournalSlot.tla"
        durability = SPEC / "CompactInstallDurability.tla"
        check(durability, "install_durability", (phase, cut, table, slot))
        for name, old, new, invariant in [
            ("install_without_archive",
             '  /\\ state = "Ready" /\\ table = "Prepared" /\\ current /\\ staged',
             '  /\\ state = "Ready" /\\ table = "Prepared" /\\ current',
             "ArchiveBeforeInstall"),
            ("install_stale_source",
             '  /\\ current /\\ staged /\\ archive = "Idle" /\\ journal = "Idle"',
             '  /\\ staged /\\ archive = "Idle" /\\ journal = "Idle"',
             "ExactSource"),
            ("durable_without_install",
             r'  /\ metadata /\ ~durable /\ archive = "Idle"',
             r'  /\ ~durable /\ archive = "Idle"',
             "DurableAfterInstall"),
        ]:
            mutant = work / name
            mutant.mkdir()
            source = durability.read_text()
            assert old in source
            source = source.replace(old, new)
            if name == "install_without_archive":
                source = source.replace(r'  /\ current /\ staged /\ archive = "Idle" /\ journal = "Idle"',
                                        r'  /\ current /\ archive = "Idle" /\ journal = "Idle"')
            (mutant / durability.name).write_text(source)
            (mutant / durability.with_suffix(".cfg").name).write_text(durability.with_suffix(".cfg").read_text())
            check(mutant / durability.name, name, (phase, cut, table, slot), invariant)


        # Mutate the exact generated DSL, not a hand-written duplicate TLA
        # relation. All faulty topologies must be rejected by TLC.
        for name, edge, invariant in [
            ("early_commit", "ON(Running, Commit, Committed)", "CommitFromReady"),
            ("late_failure", "ON(Cancelled, Fail, Failed)", "OneWinner"),
            ("duplicate_ready", "ON(Ready, MarkReady, Ready)", "CandidateOnce"),
        ]:
            mutant = work / name
            mutant.mkdir()
            (mutant / DSL.name).write_text(DSL.read_text().replace("END_MACHINE", f"  {edge}\nEND_MACHINE"))
            image = mutant / "emitter"
            emit(mutant, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", '{"Committed", "Cancelled", "Failed"}')
            check(SPEC / "CompactRunSafety.tla", name, (mutant / phase.name,), invariant)

        # A coupled-effect mutant publishes the cut without winning the run.
        mutant = work / "split_install"
        mutant.mkdir()
        module = SPEC / "CompactRunPublication.tla"
        source = module.read_text()
        edge = next(line for line in source.splitlines() if 'event\' = "Commit"' in line)
        (mutant / module.name).write_text(source.replace(edge, r"  /\ UNCHANGED <<state,event>>"))
        (mutant / module.with_suffix(".cfg").name).write_text(module.with_suffix(".cfg").read_text())
        check(mutant / module.name, "split_install", (phase, cut), "AtomicWinner")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
