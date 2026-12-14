"""Check the generated history cut transaction and publication invariants.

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
DSL = SPEC.parent / "history" / "history_cut_txn.inc"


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
            '-DSM_DEF="history_cut_txn.inc"', jacquard / "tools/emit_tla.cpp", "-o", executable)

    def check(module: Path, name: str, support: Path | tuple[Path, ...] | None = None,
              invariant: str | None = None) -> None:
        command = [sys.executable, str(tool), "check", "--module", str(module),
                   "--jar", str(jar), "--output", str(output / name),
                   "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support is not None:
            for item in (support if isinstance(support, tuple) else (support,)):
                command.extend(("--support-module", str(item)))
        if invariant is not None:
            command.extend(("--kind", "mutant", "--expect-invariant", invariant))
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-history-cut-") as temp:
        work = Path(temp)
        emitter = work / "emitter"
        emit(DSL.parent, emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{}')
        check(SPEC / "HistoryCutTxn.tla", "transaction")
        check(SPEC / "HistoryCutPublication.tla", "publication", SPEC / "HistoryCutTxn.tla")

        # The prompt epoch uses the existing generated cut and table
        # publication machines. Check their cross-owner guard composition.
        turn_emitter = work / "turn-emitter"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL.parent}",
            '-DSM_DEF="turn_publication.inc"', jacquard / "tools/emit_tla.cpp", "-o", turn_emitter)
        turn = SPEC / "TurnPublication.tla"
        run(sys.executable, tool, "generate", "--emitter", turn_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Published", "Discarded"}')
        prompt = SPEC / "PromptEpochSafety.tla"
        support = (SPEC / "HistoryCutTxn.tla", turn)
        check(prompt, "prompt_epoch", support)
        source = prompt.read_text()
        for name, before, after, invariant in (
            ("prompt_stale_generation", r"  /\ observedGen=gen" + "\n", "", "NoStalePublish"),
            ("prompt_stale_active", r"  /\ observedRev=revision" + "\n", "", "NoStalePublish"),
            ("prompt_thaw", r"  /\ IF pins[gen]=0 THEN stable' \in Bodies ELSE stable'=pins[gen]", r"  /\ stable' \in Bodies", "NoThaw"),
        ):
            mutant = work / name
            mutant.mkdir()
            assert source.count(before) == 1
            module = mutant / prompt.name
            module.write_text(source.replace(before, after, 1))
            (mutant / prompt.with_suffix(".cfg").name).write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, support, invariant)

        # Mutate the exact generated DSL, not a hand-written duplicate TLA
        # relation. All faulty topologies must be rejected by TLC.
        for name, edge, invariant in [
            ("publish_without_prepare", "ON(Idle, Publish, Idle)", "NoIllegalPublication"),
            ("overlapping_prepare", "ON(Prepared, Prepare, Prepared)", "NoIllegalPublication"),
        ]:
            mutant = work / name
            mutant.mkdir()
            (mutant / DSL.name).write_text(DSL.read_text().replace("END_MACHINE", f"  {edge}\nEND_MACHINE"))
            image = mutant / "emitter"
            emit(mutant, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", '{}')
            check(SPEC / "HistoryCutPublication.tla", name, mutant / "HistoryCutTxn.tla", invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
