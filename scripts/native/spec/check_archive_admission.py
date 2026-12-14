"""Check the committed archive admission relation against the pinned Jacquard DSL."""
from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import sys
import tempfile


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard = args.jacquard.resolve()
    native = Path(__file__).resolve().parents[3] / "src"
    models = native.parents[0] / "spec" / "memory"
    with tempfile.TemporaryDirectory(prefix="pal-archive-admission-relation-") as temporary:
        emitter = Path(temporary) / "ArchiveAdmissionPhase"
        subprocess.run([args.cxx, "-std=c++14", f"-I{jacquard / 'include'}",
                        f"-I{native / 'persistence'}", '-DSM_DEF="archive_admission.inc"',
                        str(jacquard / "tools/emit_tla.cpp"), "-o", str(emitter)], check=True)
        subprocess.run([sys.executable, str(jacquard / "tools/tla.py"), "generate",
                        "--emitter", str(emitter), "--output", str(models), "--check",
                        "--terminals", '{"Committed"}'], check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
