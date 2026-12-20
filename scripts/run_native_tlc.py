#!/usr/bin/env python3
"""Run the native Jacquard relation checks, TLC models and their counterexamples."""
from __future__ import annotations

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "src"
SPEC = NATIVE / "spec"
CHECKS = ROOT / "scripts/native/spec"
DEVELOPER = ROOT / "tests/isolated_demo/developer"
DRIVERS = {
    "embedding_migration": "native_embedding_journal_driver",
    "memory_swap": "native_memory_swap_store_driver",
    "plugin_registration": "native_plugin_registration_driver",
}
FILE_EMITTERS = {
    "cancel": ("file_commit",),
    "commit": ("file_commit",),
    "execution": ("file_execution", "file_notify", "file_result_slot", "file_execution_owner"),
    "io": ("file_io",),
    "mutation": ("file_mutation",),
    "read": ("file_read",),
    "window": ("read_window",),
    "registry": ("file_registry",),
    "scope": ("lifecycle_gate", "lifecycle_ticket", "mount"),
}


def coverage(spec: Path, output: Path, *, required: tuple[str, ...] = ()) -> dict:
    """Only successful safety runs cover configs. Mutants share their filenames."""
    covered: set[str] = set()
    counts: Counter[str] = Counter()
    missing = set(required)
    for path in output.rglob("report.json"):
        report = json.loads(path.read_text())
        kind = report["kind"]
        if report["passed"] is not True:
            raise ValueError(f"Failed report {path}")
        if kind == "safety" and report["exit_code"] == 0:
            covered.add(report["config"])
        elif (kind != "mutant" or report["exit_code"] != 12 or not report["expected_invariant"]
              or report["observed_invariant"] != report["expected_invariant"]):
            raise ValueError(f"Unexpected verdict {path}")
        counts[kind] += 1
        missing.discard(path.relative_to(output).parts[0])
    for suite in FILE_EMITTERS:
        log = output / f"file-{suite}.log"
        for line in log.read_text().splitlines():
            name, _, verdict = line.partition(" ")
            expected = "expected counterexample" if name.endswith("Unsafe") else "verified"
            if verdict != expected:
                raise ValueError(f"Unexpected file model verdict in {log}: {line}")
            missing.discard(f"file-{suite}")
            covered.add(name + ".cfg")
            counts["file_" + verdict.replace(" ", "_")] += 1
    # A second suite can exercise the same configuration and mask a
    # successful but empty invocation, e.g. standalone and nested reset.
    if missing:
        raise ValueError(f"No native model verdicts for {sorted(missing)}")
    configs = {p.name for p in spec.glob("*.cfg")}
    if not configs or configs != covered:
        raise ValueError(f"Missing {sorted(configs - covered)}, unexpected {sorted(covered - configs)}")
    return {"configs": sorted(covered), "reports": dict(counts)}


def suite_environment(env: dict[str, str], scratch: Path) -> dict[str, str]:
    # TLC extracts standard modules such as Naturals.tla into java.io.tmpdir.
    # Parallel suites must not parse files another JVM is still writing.
    scratch.mkdir(mode=0o700)
    options = env.get("JAVA_TOOL_OPTIONS", "")
    return dict(env, JAVA_TOOL_OPTIONS=f'{options} "-Djava.io.tmpdir={scratch.resolve()}"'.strip())


def extra_checks(jacquard: Path, cxx: str, jar: Path, output: Path) -> dict[str, list]:
    """Additional model families sharing an entry point with a default check."""
    commands = {}
    for script, mode, flag in (
        ("dialogue", "compact-proposal", "--compact-proposal-only"),
        ("dialogue", "tool-batch", "--tool-batch-only"),
        ("package_job", "switch", "--switch"),
        ("package_job", "removal", "--removal"),
    ):
        name = f"{script}-{mode}"
        commands[name] = [sys.executable, CHECKS / f"check_{script}.py", "--jacquard", jacquard,
                          "--cxx", cxx, "--jar", jar, "--output", output / name, flag]
    return commands


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("jacquard", "jar", "build", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    jac, jar, build, out = (p.resolve() for p in (args.jacquard, args.jar, args.build, args.output))
    tool = jac / "tools/tla.py"
    pin = json.loads((ROOT / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != pin:
        parser.error("TLC jar does not match the repository pin")
    for path in (tool, jac / "tools/emit_tla.cpp", *(build / driver for driver in DRIVERS.values())):
        if not path.is_file():
            parser.error(f"Missing {path}")
    # A previous partial run must never supply evidence for this one.
    out.mkdir(parents=True, exist_ok=False)
    env = dict(os.environ, PYTHONPATH=os.pathsep.join((str(ROOT / "python"), str(ROOT))))
    commands = {}

    def run(name, command):
        log = out / (name + ".log")
        child_env = suite_environment(env, out / (name + ".tmp"))
        with log.open("x") as stream:
            result = subprocess.run(command, cwd=ROOT, env=child_env, stdout=stream, stderr=subprocess.STDOUT)
        if result.returncode:
            raise RuntimeError(f"{name} exited {result.returncode}, see {log}")
        print(f"Passed {name}", flush=True)

    emitters = out / "emitters"
    emitters.mkdir()
    for name in sorted({"resident"}.union(*FILE_EMITTERS.values())):
        folder = "kernel" if name == "resident" else "execution"
        run("emit-" + name, [args.cxx, "-std=c++14", f"-I{jac / 'include'}", f"-I{NATIVE / folder}",
                             f'-DSM_DEF="{name}_phase.inc"', jac / "tools/emit_tla.cpp", "-o", emitters / name])
    run("resident-relation", [sys.executable, tool, "generate", "--emitter", emitters / "resident",
                              "--output", SPEC, "--check", "--terminals", "{}"])
    commands["resident"] = [sys.executable, tool, "check", "--module", SPEC / "ResidentPhase.tla",
                            "--jar", jar, "--output", out / "resident", "--workers", "1", "--heap", "256m", "--timeout", "60"]
    for suite, phases in FILE_EMITTERS.items():
        params = [emitters / phase for phase in phases]
        params.insert(1 if suite == "registry" else 0, SPEC)
        commands["file-" + suite] = [sys.executable, DEVELOPER / f"file_{suite}_models.py", jar, *params]
    for script in sorted(CHECKS.glob("check_*.py")):
        name = script.stem.removeprefix("check_")
        command = [sys.executable, script, "--jacquard", jac]
        if name != "configuration_directory":
            command.extend(["--cxx", args.cxx])
        if name in DRIVERS:
            command.extend(["--driver", build / DRIVERS[name]])
        if name != "archive_admission":
            command.extend(["--jar", jar, "--output", out / name])
        commands[name] = command
    commands.update(extra_checks(jac, args.cxx, jar, out))
    with ThreadPoolExecutor(args.jobs) as pool:
        tasks = [pool.submit(run, name, cmd) for name, cmd in commands.items()]
        for task in tasks:
            task.result()
    # ArchiveAdmission checks generation only. Its TLC run belongs to the
    # memory group in spec/tlc-suite.json.
    required = tuple(name for name in commands if name != "archive_admission")
    summary = coverage(SPEC, out, required=required)
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(f"Covered {len(summary['configs'])} native configurations", summary["reports"])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
