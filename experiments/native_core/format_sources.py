"""Switch native sources between compact development and human review format.

One source tree, two representations. Run from the intended worktree.
The format-only human branch is derived from a known development commit.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
NATIVE = Path("experiments/native_core")
ROOTS = (NATIVE, Path("tests/isolated_demo/developer"))
SUFFIXES = {".cpp", ".hpp", ".cc", ".cxx", ".h"}


def tracked_sources() -> list[Path]:
    raw = subprocess.check_output(
        ["git", "ls-files", "-z", "--", *(str(p) for p in ROOTS)], cwd=ROOT
    )
    return [p for p in map(Path, filter(None, raw.decode().split("\0"))) if p.suffix in SUFFIXES]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("compact", "human"), required=True)
    parser.add_argument("--all", action="store_true", help="all tracked native C++ sources and native developer drivers")
    parser.add_argument("--check", action="store_true", help="verify instead of changing files")
    parser.add_argument("paths", nargs="*", type=Path)
    args = parser.parse_args()
    if args.all == bool(args.paths):
        parser.error("choose --all or explicitly name the files to format")
    paths = tracked_sources() if args.all else [p.resolve().relative_to(ROOT) for p in args.paths]
    if not paths:
        parser.error("no native source files selected")
    for path in paths:
        if path.suffix not in SUFFIXES or not any(path.is_relative_to(r) for r in ROOTS):
            parser.error(f"not a native C++ source: {path}")
    config = ROOT / NATIVE / (".clang-format.compact" if args.mode == "compact" else ".clang-format")
    flags = ["--dry-run", "--Werror"] if args.check else ["-i"]
    subprocess.run(
        ["clang-format", f"--style=file:{config}", *flags, *(str(p) for p in paths)], cwd=ROOT, check=True
    )
    print(f"{'Checked' if args.check else 'Formatted'} {len(paths)} native C++ files in {args.mode} mode.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
