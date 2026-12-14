"""Check generated plugin management phase and preference/cleanup receipts."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
ROOT = SPEC.parents[1]
DSL = SPEC.parent / "config"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((ROOT / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match project pin")
    tool = jacquard / "tools/tla.py"
    phase = SPEC / "PluginManagementPhase.tla"
    safety = SPEC / "PluginManagementSafety.tla"

    def run(*values):
        subprocess.run([str(value) for value in values], check=True)

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", phase]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-plugin-management-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="plugin_management_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check",
            "--terminals", '{"Done"}')
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        for name, before, after, invariant in (
            ("wrong_receipt", "receipt'=seq", r"receipt' \in 0..7", "ExactReceipt"),
            ("skip_reload_cleanup", "detached'=TRUE", "detached'=FALSE", "ReloadAfterCleanup"),
            ("skip_disable_cleanup", "detached'=TRUE", "detached'=FALSE", "DisableAfterCleanup"),
            ("skip_stage", "staged'=TRUE", "staged'=FALSE", "StagedBeforeEnable"),
            ("skip_restore", r"restoreEvidence' \in 1..2", "restoreEvidence'=0", "RestoreAfterFailedAttach"),
            ("commit_without_attach", "attachOK'=TRUE", "attachOK'=FALSE", "CommitAfterSuccess"),
            ("false_commit", "success'=committed'", "success'=TRUE", "WriteReceipt"),
            ("false_disable", "success'=disabled'", "success'=TRUE", "WriteReceipt"),
            ("read_as_commit", "success'=FALSE", "success'=TRUE", "ObservedIsNotCommit"),
            ("unreadable_advances", "UNCHANGED <<state,event,seq,success>>",
             r"seq'=seq+1 /\ UNCHANGED <<state,event,success>>", "UnreadableRetainsAttempt"),
            ("unknown_abort", "~closed /\\ ~Unconfirmed", "~closed", "NoUnknownAbort"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
