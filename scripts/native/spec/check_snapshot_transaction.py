"""Check the generated native checkpoint transaction and its receipt barriers."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"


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
    topology = SPEC / "ResidentSnapshotTransaction.tla"
    safety = SPEC / "ResidentSnapshotTransactionSafety.tla"

    def run(*command: object) -> None:
        subprocess.run([str(arg) for arg in command], check=True)

    def check(module: Path, name: str, *, support: bool = False, mutant: str | None = None) -> None:
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", topology]
        if mutant:
            command += ["--kind", "mutant", "--expect-invariant", mutant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-snapshot-transaction-") as temp:
        work = Path(temp)
        emitter = work / "emitter"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{SPEC.parent / 'persistence'}",
            '-DSM_DEF="snapshot_transaction.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Done", "Failed"}')
        check(topology, topology.stem)
        check(safety, safety.stem, support=True)
        original = safety.read_text()
        for name, before, after, invariant in (
            ("wrong_receipt", r"/\ claim=pending /\ joined'=claim", r"/\ joined'=claim", "ExactJoin"),
            ("early_install", r'/\ state \in Active /\ pos=n /\ pending=0',
             r'/\ state \in Active /\ pending=0', "PrepareBeforeInstall"),
        ):
            if before not in original:
                raise AssertionError(f"mutant {name} did not match")
            directory = work / name
            directory.mkdir()
            model = directory / safety.name
            model.write_text(original.replace(before, after, 1))
            (directory / "ResidentSnapshotTransactionSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(model, name, support=True, mutant=invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
