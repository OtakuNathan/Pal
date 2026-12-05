"""Verify the generated mount lifecycle and atomic registry safety relations."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parent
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
    expected = json.loads((SPEC.parents[2] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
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
