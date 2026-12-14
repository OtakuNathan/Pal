"""Check the composite configuration publication/retirement guard."""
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
    args = parser.parse_args()
    jar = args.jar.resolve()
    expected = json.loads((SPEC.parents[1] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the project pin")
    tool = args.jacquard.resolve() / "tools/tla.py"
    output = args.output.resolve()
    source = SPEC / "ConfigurationDirectorySafety.tla"

    def check(module: Path, name: str, invariant: str | None = None) -> None:
        command = [sys.executable, str(tool), "check", "--module", str(module), "--jar", str(jar),
                   "--output", str(output / name), "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        subprocess.run(command, check=True)

    check(source, "safety")
    original = source.read_text()
    with tempfile.TemporaryDirectory(prefix="pal-configuration-directory-tlc-") as tmp:
        for name, old, new, invariant in (
            ("partial_publish", "IF candidate=Expected(selected') THEN candidate ELSE {}", "candidate", "CompletePublication"),
            ("omit_installed_plugins", "IF candidate=Expected(selected') THEN candidate ELSE {}", "IF candidate=Base THEN candidate ELSE {}", "CompletePublication"),

            ("early_retire", r"\A token \in active: token.directory # selected'", "TRUE", "ExactRetirement"),
            ("wrong_settle", "IF selected'=offered'.directory THEN active \\ {offered'} ELSE active",
             "active \\ {offered'}", "ExactSettlement"),
        ):
            if old not in original:
                raise RuntimeError(f"mutant source missing: {name}")
            directory = Path(tmp) / name
            directory.mkdir()
            module = directory / source.name
            module.write_text(original.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
