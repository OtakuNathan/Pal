"""Verify generated paid deadline retirement and independent action/cancellation receipt obligations."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "bootstrap" / "cache_paid_deadline_phase.inc"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((SPEC.parents[1] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")
    tool = jacquard / "tools/tla.py"
    phase = SPEC / "CachePaidDeadlinePhase.tla"
    safety = SPEC / "CachePaidDeadlineSafety.tla"
    hot = SPEC / "PaidHotResidentPublicationSafety.tla"

    def run(*command):
        subprocess.run([str(item) for item in command], check=True)

    def emit(source, image, target, *, check=False):
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{source}",
            f'-DSM_DEF="{DSL.name}"', jacquard / "tools/emit_tla.cpp", "-o", image)
        command = [sys.executable, tool, "generate", "--emitter", image,
                   "--output", target, "--terminals", '{"Closed"}']
        if check:
            command += ["--check"]
        run(*command)

    def verify(module, name, support=None, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", support]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    def replace_one(source, old, new):
        if source.count(old) != 1:
            raise ValueError(f"expected exact mutation target: {old!r}")
        return source.replace(old, new, 1)

    with tempfile.TemporaryDirectory(prefix="pal-cache-paid-") as directory:
        work = Path(directory)
        emit(DSL.parent, work / "emitter", SPEC, check=True)
        verify(phase, "phase")
        verify(safety, "safety", phase)
        for name, old, new, invariant in (
            ("late_action_reopens", "ON(Retiring, Finish, Closed)", "ON(Retiring, Finish, Running)",
             "RetirementCoherence"),
        ):
            mutant = work / name
            mutant.mkdir()
            (mutant / DSL.name).write_text(replace_one(DSL.read_text(), old, new))
            emit(mutant, mutant / "emitter", mutant)
            verify(safety, name, mutant / phase.name, invariant)
        for name, old, new, invariant in (
            ("join_before_cancel", "/\\ ~timer /\\ ~action /\\ ~cancel\n  /\\ joined' = TRUE",
             "/\\ ~timer /\\ ~action\n  /\\ joined' = TRUE", "JoinAfterReceipts"),
            ("cancel_discards_action", "/\\ cancel /\\ cancel' = FALSE\n  /\\ UNCHANGED <<state,event,timer,action,cancelIssued,retired,attempts,joined>>",
             "/\\ cancel /\\ cancel' = FALSE /\\ action' = FALSE\n  /\\ UNCHANGED <<state,event,timer,cancelIssued,retired,attempts,joined>>",
             "ActionOwnership"),
        ):
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(replace_one(safety.read_text(), old, new))
            module.with_suffix(".cfg").write_text(safety.with_suffix(".cfg").read_text())
            verify(module, name, phase, invariant)

        verify(hot, "hot-publication", phase)
        for name, old, new, invariant in (
            ("hot_result_wrong_route", r"publication'=savedRoute", r"publication'=route", "ExactPublicationRoute"),
            ("hot_result_before_join", r"/\ joined /\ ~released /\ ~attempted /\ NeedsPublication",
             r"/\ ~released /\ ~attempted /\ NeedsPublication", "NoPublicationBeforeJoin"),
            ("hot_commit_cancelled", r"/\ action /\ ~cancelled /\ ~committed",
             r"/\ action /\ ~committed", "NoCancelledCommit"),
            ("hot_commit_lost", r"/\ joined /\ publication=0 /\ (~NeedsPublication \/ attempted)",
             r"/\ joined /\ publication=0", "NoLostCommit"),
            ("hot_release_unjoined", r"/\ joined /\ publication=0 /\ (~NeedsPublication \/ attempted)",
             r"/\ joined /\ (~NeedsPublication \/ attempted)", "JoinPublicationBeforeRelease"),
        ):
            mutant = work / name
            mutant.mkdir()
            module = mutant / hot.name
            module.write_text(replace_one(hot.read_text(), old, new))
            module.with_suffix(".cfg").write_text(hot.with_suffix(".cfg").read_text())
            verify(module, name, phase, invariant)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
