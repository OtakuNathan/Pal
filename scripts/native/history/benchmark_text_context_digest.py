"""Measure warmed L1 context identity work in one native image.

Run from the repository root with PYTHONPATH=python:.:<native build>.
Reports median/P95 microseconds and Python tracemalloc peaks in bytes.
"""
import math
import statistics
import time
import tracemalloc

import _pal_native_resident as module
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnIR, L1TurnStore


def stats(values):
    ordered = sorted(values)
    return tuple(round(v / 1000, 2) for v in (
        statistics.median(ordered), ordered[math.ceil(.95 * len(ordered)) - 1]))


def measure(size, length):
    base = L1TurnIR.begin("digest-bench", user_text="fixed")
    service = MemoryService(l1_store=InMemoryL1Store(
        L1TurnStore((base,), table_factory=native_turn_table_factory(module))))
    table = service.l1_store.turns._records
    candidates = [
        {"key": f"ref:{i}", "role": "user",
         "parts": [{"type": "text", "text": ("Context 继续 \\ \" " * length)[:length]}]}
        for i in range(size)
    ]

    def read(native):
        table._native_text_context_digest = native
        return service.prepare_l1_prompt_context_record(
            "digest-bench", [], candidates, boundary="fixed", freeze_preamble=True)[1]

    initial = read(False)
    for _ in range(8):
        for native in (False, True):
            result = read(native)
            assert result.revision == initial.revision and result.metadata == initial.metadata
    samples = [[], []]
    for i in range(41):
        for native in ((False, True) if i % 2 == 0 else (True, False)):
            start = time.perf_counter_ns()
            result = read(native)
            samples[int(native)].append(time.perf_counter_ns() - start)
            assert result.revision == initial.revision
    peaks = []
    for native in (False, True):
        tracemalloc.start()
        result = read(native)
        _, peak = tracemalloc.get_traced_memory()
        tracemalloc.stop()
        peaks.append(peak)
    print(size, length, stats(samples[0]), stats(samples[1]), peaks, flush=True)


if __name__ == "__main__":
    assert module.HISTORY_TEXT_CONTEXT_DIGEST_ENABLED
    for size, length in ((8, 256), (64, 1024), (128, 8192)):
        measure(size, length)
