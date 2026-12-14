"""Local prompt assembly cost with and without the discarded L1 draft.

Run from the repository root with PYTHONPATH=python:.:<native build>.
"""
from dataclasses import replace
import math
import statistics
import time
import tracemalloc

import _pal_native_resident as module
from pal.core.native_prompt_layout import NativePromptLayout
from tests.legacy_host.prompt_compiler import PromptCompiler
from pal.shared.prompting import PromptAssemblyContext
from tests.test_native_prompt_layout import fragment, context_for


def stats(values):
    ordered = sorted(values)
    return tuple(round(v / 1000, 2) for v in (
        statistics.median(ordered), ordered[math.ceil(.95 * len(ordered)) - 1]))


def measure(layout, size, length):
    fragments = [fragment("identity", "system", "identity")]
    fragments += [fragment("artifact", "user_context", f"reference-{i}",
        ("Authored context 继续 " * length)[:length], block_id=f"ref_{i}") for i in range(size)]
    context = context_for(fragments)
    try:
        compiler = PromptCompiler(context, layout)
        metadata = {"active_l1_owns_primary_input": True, "prompt_epoch_pinned": True, "prompt_epoch_warm": True}
        legacy = PromptAssemblyContext(metadata=metadata)
        native = replace(legacy, native_l1_surface=True)
        for _ in range(8):
            assert compiler.build_canonical_prompt(legacy).metadata == compiler.build_canonical_prompt(native).metadata
        samples = [[], []]
        for i in range(41):
            order = ((0, legacy), (1, native)) if i % 2 == 0 else ((1, native), (0, legacy))
            for index, ctx in order:
                start = time.perf_counter_ns()
                result = compiler.build_canonical_prompt(ctx)
                samples[index].append(time.perf_counter_ns() - start)
            assert not compiler.build_canonical_prompt(native).messages
        peaks = []
        for ctx in (legacy, native):
            tracemalloc.start()
            result = compiler.build_canonical_prompt(ctx)
            _, peak = tracemalloc.get_traced_memory()
            tracemalloc.stop()
            peaks.append(peak)
            del result
        print(size, length, stats(samples[0]), stats(samples[1]), peaks, flush=True)
    finally:
        context.execution_runtime.shutdown()


if __name__ == "__main__":
    layout = NativePromptLayout(module)
    assert layout.supports_surface
    for size, length in ((8, 256), (64, 1024), (128, 8192)):
        measure(layout, size, length)
