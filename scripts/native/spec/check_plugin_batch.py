"""Check generated plugin lifecycle batch phase and exact continuation receipt guards."""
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
    phase = SPEC / "PluginBatchPhase.tla"
    safety = SPEC / "PluginBatchSafety.tla"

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

    with tempfile.TemporaryDirectory(prefix="pal-plugin-batch-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="plugin_batch_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check",
            "--terminals", '{"Done"}')
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        for name, before, after, invariant in (
            ("wrong_receipt", "receipt'=seq", r"receipt' \in 0..8", "ExactReceipt"),
            ("skip_probe", "probed'=TRUE", "probed'=FALSE", "ProbeBeforeAttach"),
            ("skip_suspension", "suspended'=TRUE", "suspended'=FALSE", "SuspendBeforeDetach"),
            ("skip_dependent", "childDone'=TRUE", "childDone'=FALSE", "DependentsFirst"),
            ("skip_root", "rootDone'=TRUE", "rootDone'=FALSE", "VerifyAfterJoin"),
            ("false_success", "success'=verified'", "success'=TRUE", "ShutdownSuccess"),
            ("continue_failure", 'Next /\\ event\'="Finish" /\\ failed\'=TRUE', 'state\'="Detach" /\\ event\'="Detach" /\\ failed\'=TRUE', "FailureStops"),
            ("early_close", '(Next /\\ event\'="Abort")', "(UNCHANGED <<state,event>>)", "ClosedTerminal"),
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
