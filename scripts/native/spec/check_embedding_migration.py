"""Check the generated embedding journal transition relation and bounded receipt safety."""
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
ROOT = SPEC.parents[1]


def compare(driver: Path) -> None:
    source = (SPEC / "EmbeddingMigrationPhase.tla").read_text()
    states = re.findall(r'"([^"]+)"', re.search(r"^States == (.*)$", source, re.M)[1])
    events = re.findall(r'"([^"]+)"', re.search(r"^Events == (.*)$", source, re.M)[1])
    edges = {(states.index(before), events.index(event)): states.index(after)
             for before, after, event in re.findall(r'state = "([^"]+)" /\\ state\' = "([^"]+)" /\\ event\' = "([^"]+)"', source)}
    expected = [f"{s} {e} {edges.get((s, e), -1)}" for s in range(len(states)) for e in range(len(events))]
    actual = subprocess.check_output([str(driver), "--relation"], text=True).splitlines()
    if expected != actual:
        raise RuntimeError("native embedding journal relation differs from the generated relation")
    print(f"Verified {len(actual)} exact native relation observations")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--driver", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((ROOT / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match project pin")
    tool = jacquard / "tools/tla.py"

    def run(*values):
        subprocess.run([str(value) for value in values], check=True)

    def check(module, name, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if module.name != "EmbeddingMigrationPhase.tla":
            command += ["--support-module", SPEC / "EmbeddingMigrationPhase.tla"]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-embedding-journal-") as work:
        directory = Path(work)
        emitter = directory / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{SPEC.parent / 'history'}",
            '-DSM_DEF="embedding_migration_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check",
            "--terminals", '{"Completed"}')
        compare(args.driver.resolve())
        check(SPEC / "EmbeddingMigrationPhase.tla", "phase")
        safe = SPEC / "EmbeddingMigrationSafety.tla"
        check(safe, "safety")
        source = safe.read_text()
        for name, old, new, invariant in (
            ("unbacked", 'Begin == /\\ ~started /\\ backup', 'Begin == /\\ ~started', "HeadHasBackup"),
            ("unpublished", 'e = "Published" -> published', 'e = "Published" -> TRUE', "ConfigurationNeedsPublication"),
            ("unfinished", 'e = "Finish" -> published /\\ configured', 'e = "Finish" -> published', "CompletionProved"),
        ):
            if old not in source:
                raise RuntimeError(f"mutant source missing: {name}")
            path = directory / name
            path.mkdir()
            phase = SPEC / "EmbeddingMigrationPhase.tla"
            (path / phase.name).write_text(phase.read_text())
            module = path / safe.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION JournalSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
        lifetime = SPEC / "EmbeddingCliLifetimeSafety.tla"
        check(lifetime, "cli_lifetime")
        source = lifetime.read_text()
        for name, old, new, invariant in (
            ("cli_busy", r"/\ ~busy /\ ~held", r"/\ ~held", "NoBusyEffects"),
            ("cli_eager_provider", r"/\ held /\ needsProvider /\ attempts=0", r"/\ held /\ attempts=0", "LazyProvider"),
            ("cli_provider_without_lease", r"/\ held /\ needsProvider /\ attempts=0", r"/\ needsProvider /\ attempts=0", "NoPhysicalWithoutLease"),
            ("cli_repeated_open", r"/\ needsProvider /\ attempts=0", r"/\ needsProvider /\ attempts<2", "NoRepeatedOpen"),
            ("cli_release_unjoined", r"/\ held /\ finished /\ retired", r"/\ held /\ finished", "ExactRetirement"),
            ("cli_success_unbound", r"/\ released /\ retired /\ (~needsProvider \/ bound)", r"/\ released /\ retired", "SuccessJoined"),
        ):
            if old not in source:
                raise RuntimeError(f"mutant source missing: {name}")
            path = directory / name
            path.mkdir()
            module = path / lifetime.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
