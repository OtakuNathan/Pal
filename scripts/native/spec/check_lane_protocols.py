"""Regenerate checked-in Jacquard atomic relations and run their TLC cases."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
SPEC = ROOT / "src/spec"
DSL = ROOT / "src/detail/atomic"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    tool = jacquard / "tools/tla.py"
    expected = json.loads((ROOT / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")

    def check(module: str, *dependencies: str) -> None:
        support = [arg for name in dependencies for arg in ("--support-module", SPEC / f"{name}.tla")]
        subprocess.run(
            [sys.executable, tool, "check", "--module", SPEC / f"{module}.tla",
             "--jar", jar, "--output", output / module, "--workers", "1",
             "--heap", "128m", "--timeout", "60", *support], check=True,
        )

    with tempfile.TemporaryDirectory(prefix="pal-atomic-tlc-") as work:
        for dsl in sorted(DSL.glob("*.inc")):
            emitter = Path(work) / dsl.stem
            subprocess.run(
                [args.cxx, "-std=c++17", f"-I{jacquard / 'include'}", f"-I{DSL}",
                 f'-DSM_DEF="{dsl.name}"', jacquard / "tools/emit_atomic_tla.cpp",
                 "-o", emitter], check=True,
            )
            name = subprocess.check_output([emitter, "name"], text=True).strip()
            for ext, flags in (("tla", []), ("cfg", ["cfg"])):
                if subprocess.check_output([emitter, *flags]) != (SPEC / f"{name}.{ext}").read_bytes():
                    parser.error(f"generated {name}.{ext} differs from {dsl.name}")
            check(name)
    # The atomic relations model CAS. These also check how callers spend
    # individual credits and keep immutable data pinned while reading.
    check("BlockingReplyOwnership")
    check("PublishedSlotSafety")
    check("SerialNumberOrdering", "SerialNumber")
    check("ToolCompletionSafety", "ToolCompletion")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
