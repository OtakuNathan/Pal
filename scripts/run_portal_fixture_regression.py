#!/usr/bin/env python3
"""Run the legacy fixtures that depend on the Portal native extension.

The old fixtures stay: they are the oracle the new kernel is checked against
through Portal. This runs every ``tests/**/test_*.py`` that references the
extension, one pytest process per file, so an aborted native test cannot take
the rest of the session down and every file sees the same environment.

Nothing is built, installed or activated. Point the arguments at existing
private builds; the runtime root of a live Pal is never touched.
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parents[1]
DEPENDENCY = re.compile(r"_pal_native_resident|native_module|PAL_NATIVE_LIVE_DIR")
SUMMARY = re.compile(r"(\d+) ([a-z]+)")
COUNTED = ("passed", "failed", "error", "errors", "skipped", "xfailed", "xpassed", "deselected")
# Test drivers keyed by the environment variable their fixtures read.
DRIVERS = (
    ("PAL_NATIVE_WS_DRIVER", "native_ws_port_driver"),
    ("PAL_NATIVE_WS_BRIDGE_DRIVER", "native_ws_bridge_driver"),
    ("PAL_NATIVE_WS_PHASE_DRIVER", "native_ws_phase_driver"),
    ("PAL_NATIVE_HTTP_DRIVER", "native_http_port_driver"),
    ("PAL_NATIVE_HTTP_BRIDGE_DRIVER", "native_http_bridge_driver"),
    ("PAL_NATIVE_HTTP_RESIDENT_DRIVER", "native_http_resident_driver"),
)


def dependent_tests() -> list[Path]:
    return [
        path
        for path in sorted((ROOT / "tests").rglob("test_*.py"))
        if DEPENDENCY.search(path.read_text(encoding="utf-8"))
    ]


def environment(live_dir: Path, direct_dir: Path, legacy_root: Path | None) -> dict[str, str]:
    live_dir, direct_dir = live_dir.resolve(), direct_dir.resolve()
    # The extension directory goes on PYTHONPATH: some fixtures import it
    # directly instead of through the fixture that reads PAL_NATIVE_LIVE_DIR.
    env = {
        **os.environ,
        "PYTHONPATH": os.pathsep.join([str(live_dir), str(ROOT / "src"), str(ROOT)]),
        "PAL_NATIVE_LIVE_DIR": str(live_dir),
        "PAL_NATIVE_MODEL_BUILD": str(direct_dir),
    }
    if legacy_root is not None and legacy_root.is_dir():
        env["PAL_NATIVE_CATALOGUE_LEGACY_ROOT"] = str(legacy_root.resolve())
        env["PAL_NATIVE_COLD_HISTORY_LEGACY_ROOT"] = str(legacy_root.resolve())
    for variable, executable in DRIVERS:
        if (direct_dir / executable).is_file():
            env[variable] = str(direct_dir / executable)
    return env


def parse_summary(text: str) -> dict[str, int]:
    counts: dict[str, int] = {}
    for line in reversed(text.splitlines()):
        found = SUMMARY.findall(line)
        if found and any(kind in COUNTED for _, kind in found) and " in " in line:
            for number, kind in found:
                if kind in COUNTED:
                    counts[kind] = counts.get(kind, 0) + int(number)
            break
    return counts


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--live-dir", type=Path, default=ROOT / "build/native-resident-cutover-full",
                        help="private build containing _pal_native_resident (default: %(default)s)")
    parser.add_argument("--direct-dir", type=Path, default=ROOT / "build/native-resident-cutover-direct",
                        help="private independent build with model SOs and test drivers (default: %(default)s)")
    parser.add_argument("--legacy-root", type=Path, default=ROOT / "build/native-cutover-legacy-27874658",
                        help="pinned independent legacy checkout used as an oracle (default: %(default)s)")
    parser.add_argument("--output", type=Path, help="directory for per-file logs and the TSV summary (required unless --list)")
    parser.add_argument("--file-timeout", type=int, default=420, help="seconds allowed per test file (default: %(default)s)")
    parser.add_argument("--list", action="store_true", help="print the selected test files and exit")
    args = parser.parse_args(argv)

    files = dependent_tests()
    if args.list:
        for path in files:
            print(path.relative_to(ROOT).as_posix())
        return 0
    if not list(args.live_dir.glob("_pal_native_resident*.so")):
        print(f"no _pal_native_resident extension in {args.live_dir}", file=sys.stderr)
        return 2
    if args.output is None:
        parser.error("--output is required unless --list is given")
    args.output.mkdir(parents=True, exist_ok=True)
    env = environment(args.live_dir, args.direct_dir, args.legacy_root)

    totals: dict[str, int] = {}
    rows: list[str] = []
    unhealthy: list[str] = []
    started = time.time()
    for path in files:
        relative = path.relative_to(ROOT).as_posix()
        log = args.output / (relative.replace("/", "_") + ".log")
        begun = time.time()
        try:
            with log.open("w", encoding="utf-8") as stream:
                completed = subprocess.run(
                    [sys.executable, "-m", "pytest", "-q", "-rfEs", "-p no:cacheprovider", relative],
                    cwd=ROOT, env=env, stdout=stream, stderr=subprocess.STDOUT, timeout=args.file_timeout, check=False,
                )
            code = completed.returncode
        except subprocess.TimeoutExpired:
            code = 124
        counts = parse_summary(log.read_text(encoding="utf-8", errors="replace"))
        summary = ", ".join(f"{counts[kind]} {kind}" for kind in COUNTED if counts.get(kind)) or "no summary"
        for kind, number in counts.items():
            totals[kind] = totals.get(kind, 0) + number
        rows.append(f"{relative}\t{code}\t{summary}\t{time.time() - begun:.0f}s")
        if code != 0:
            unhealthy.append(f"{relative}\t{code}\t{summary}")
        print(f"[{len(rows):3d}/{len(files)}] rc={code} {summary}  {relative}", flush=True)

    (args.output / "summary.tsv").write_text("file\trc\tsummary\tseconds\n" + "\n".join(rows) + "\n", encoding="utf-8")
    print(f"files: {len(files)}  " + "  ".join(f"{totals.get(kind, 0)} {kind}" for kind in COUNTED if totals.get(kind))
          + f"  in {time.time() - started:.0f}s")
    for row in unhealthy:
        print(f"UNHEALTHY rc/summary: {row}")
    return 1 if unhealthy else 0


if __name__ == "__main__":
    raise SystemExit(main())
