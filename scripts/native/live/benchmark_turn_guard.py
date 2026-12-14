"""Isolated portable/native stagnation-window CPU and process high-water benchmark."""
from __future__ import annotations

import argparse
import json
import resource
import sys
import time

from pal.core.native_backend import load_native_extension
from pal.core.runtime_config import RuntimeConfig
from tests.legacy_host.tool_stagnation import NativeToolStagnationGuard, ToolExecutionRecord, ToolStagnationGuardProcess


def _peak_kib() -> int:
    value = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    return int(value // 1024 if sys.platform == "darwin" else value)


def run(mode: str, records: int) -> dict[str, str | int | float]:
    # Both measurements load the same extension, but the portable
    # observation path retains the reference's complete history.
    module = load_native_extension()
    config = RuntimeConfig.defaults()
    guard = (NativeToolStagnationGuard(module, config) if mode == "native"
             else ToolStagnationGuardProcess.from_config(config))
    before = _peak_kib()
    start = time.perf_counter()
    checksum = 0
    for index in range(records):
        record = ToolExecutionRecord("turn", index,
                                     format((index // 2) % 31, "064x"),
                                     format((index // 2) % 17, "064x"))
        outcome = guard.observe_batch("turn", [record])
        checksum += outcome.last_repeated
    after = _peak_kib()
    return {"mode": mode, "records": records, "ms": (time.perf_counter() - start) * 1000,
            "peak_before_kib": before, "peak_after_kib": after,
            "additional_high_water_kib": after - before, "checksum": checksum}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("native", "python"))
    parser.add_argument("--records", default=150_000, type=int)
    args = parser.parse_args()
    if args.records <= 0:
        parser.error("--records must be positive")
    print(json.dumps(run(args.mode, args.records)))
