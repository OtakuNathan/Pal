"""Verify the generated Dreaming attempt relation and handoff invariants."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "history"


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

    with tempfile.TemporaryDirectory(prefix="pal-dreaming-") as temp:
        work = Path(temp)
        filename, phase = "dreaming_attempt.inc", "DreamingAttempt"
        executable = work / phase
        terminals = '{"Completed", "Failed"}'
        emit(DSL, filename, executable)
        run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
            "--check", "--terminals", terminals)
        # Include refusals as well as successful transitions in the native relation.
        relation = (SPEC / f"{phase}.tla").read_text()
        def names(group: str) -> list[str]:
            line = next(row for row in relation.splitlines() if row.startswith(group + " =="))
            return re.findall(r'"(\w+)"', line)
        states, events = names("States"), names("Events")
        edges = {(start, event): end.lower() for start, end, event in
                 re.findall(r"""state = "(\w+)".*state' = "(\w+)".*event' = "(\w+)""", relation)}
        assert edges
        native = work / "attempt.cpp"
        native.write_text("""#include "dreaming_attempt.hpp"
#include <iostream>
int main() {
  using namespace pal::native_v1::memory::attempt;
  for (unsigned i=0; i<static_cast<unsigned>(State::COUNT); ++i)
    for (unsigned j=0; j<static_cast<unsigned>(Event::COUNT); ++j)
      std::cout << advance(static_cast<State>(i),static_cast<Event>(j)).value_or("-") << '\\n';
}
""")
        run(args.cxx, "-std=c++20", "-fno-exceptions", f"-I{jacquard / 'include'}",
            f"-I{DSL}", native, "-o", work / "observe")
        observed = subprocess.check_output([work / "observe"], text=True).splitlines()
        if observed != [edges.get((state, event), "-") for state in states for event in events]:
            raise RuntimeError("Dreaming native transition relation differs from the TLC input")
        print(f"Verified {len(observed)} Dreaming native transitions and refusals")
        check(SPEC / f"{phase}.tla", phase)
        safety = SPEC / "DreamingAttemptSafety.tla"
        check(safety, "attempt_safety", (SPEC / f"{phase}.tla",))
        original = (DSL / filename).read_text()
        for name, before, after, invariant in [
            ("publish_early", "END_MACHINE", "  ON(Scheduled, Published, Completed)\nEND_MACHINE", "NoEarlyPublication"),
            ("skip_commit", "Reviewed, Publishing", "Reviewed, Completed", "ReviewRequiresCommit"),
            ("failed_success", "Scheduled, Rejected, Failed", "Scheduled, Rejected, Completed", "NoFalseCompletion"),
        ]:
            mutant = work / name
            mutant.mkdir()
            assert original.count(before) == 1
            (mutant / filename).write_text(original.replace(before, after))
            image = mutant / "emitter"
            emit(mutant, filename, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", terminals)
            check(safety, name, (mutant / f"{phase}.tla",), invariant)
        mutant = work / safety.name
        guard = "Next\n  /\\ current\n"
        assert safety.read_text().count(guard) == 1
        mutant.write_text(safety.read_text().replace(guard, "Next\n"))
        mutant.with_suffix(".cfg").write_text(safety.with_suffix(".cfg").read_text())
        check(mutant, "ignore_attempt", (SPEC / f"{phase}.tla",), "NoStaleWrite")
        phase, filename = "DreamingBatch", "dreaming_batch.inc"
        emit(DSL, filename, executable)
        run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
            "--check", "--terminals", terminals)
        relation = (SPEC / f"{phase}.tla").read_text()
        states, events = names("States"), names("Events")
        transitions = {(start, event): str(states.index(end)) for start, end, event in
                       re.findall(r"""state = "(\w+)".*state' = "(\w+)".*event' = "(\w+)""", relation)}
        native.write_text("""#include "dreaming_batch.hpp"
#include <iostream>
int main() {
  using namespace pal::native_v1::dreaming::batch;
  for (unsigned i=0; i<static_cast<unsigned>(State::COUNT); ++i)
    for (unsigned j=0; j<static_cast<unsigned>(Event::COUNT); ++j) {
      auto target = advance(static_cast<State>(i),static_cast<Event>(j));
      std::cout << (target ? static_cast<int>(*target) : -1) << '\\n';
    }
}
""")
        run(args.cxx, "-std=c++20", "-fno-exceptions", f"-I{jacquard / 'include'}",
            f"-I{DSL}", native, "-o", work / "observe")
        observed = subprocess.check_output([work / "observe"], text=True).splitlines()
        if observed != [transitions.get((state, event), "-1") for state in states for event in events]:
            raise RuntimeError("Dreaming batch relation differs from the TLC input")
        print(f"Verified {len(observed)} batch transitions and refusals")
        check(SPEC / f"{phase}.tla", phase)
        safety = SPEC / "DreamingBatchSafety.tla"
        check(safety, "batch_safety", (SPEC / f"{phase}.tla",))
        original = (DSL / filename).read_text()
        for name, before, after, invariant in [
            ("unreviewed", "Inspect, Unchanged", "Inspect, Approved", "ApprovalNeedsReview"),
            ("retry_invalid", "Merge, Invalid, Failed", "Merge, Invalid, Commit", "NoInvalidCommit"),
            ("lost_split", "Merge, Split, Ready", "Merge, Split, Commit", "SplitReplans"),
        ]:
            mutant = work / name
            mutant.mkdir()
            assert original.count(before) == 1
            (mutant / filename).write_text(original.replace(before, after))
            image = mutant / "emitter"
            emit(mutant, filename, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", terminals)
            check(safety, name, (mutant / f"{phase}.tla",), invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
