"""The native owner keeps only the relevant digest window; reference parity is exact."""
from __future__ import annotations

from dataclasses import replace
import random

import pytest

from pal.core.runtime_config import RuntimeConfig
from pal.core.tool_stagnation import (
    NativeToolStagnationGuard,
    ToolExecutionRecord,
    ToolStagnationGuardProcess,
)
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("repeat,oscillation", [(0, 0), (1, 4), (2, 2), (3, 1), (3, 3), (3, 4), (4, 5), (5, 8), (7, 10)])
def test_native_stagnation_matches_reference_over_bounded_windows(native_module, repeat, oscillation):
    config = replace(RuntimeConfig.defaults(), stagnation_repeat_threshold=repeat, stagnation_oscillation_window=oscillation)
    native = NativeToolStagnationGuard(native_module, config)
    portable = ToolStagnationGuardProcess.from_config(config)
    rng = random.Random(9187)
    turns = ("turn-a", "turn-b", "turn-c", "turn-🌱")
    for sequence in range(1000):
        turn = rng.choice(turns)
        if sequence % 37 == 0:
            portable.clear(turn)
            native.clear(turn)
        else:
            records = [
                ToolExecutionRecord(turn, sequence, str(rng.randrange(3)), str(rng.randrange(3)))
                for _ in range(rng.randrange(7))
            ]
            try:
                expected = portable.observe_batch(turn, records)
            except IndexError:
                # Preserve the reference's explicitly surfaced failure for
                # undersized configured oscillation windows, not undefined
                # behavior or a silently different stop rule.
                with pytest.raises(IndexError):
                    native.observe_batch(turn, records)
            else:
                assert native.observe_batch(turn, records) == expected
        for candidate in turns:
            assert native.last_result_repeated(candidate) == portable.last_result_repeated(candidate)


def test_native_stagnation_verdict_carries_repeat_advice_without_second_query(native_module):
    native = NativeToolStagnationGuard(native_module, RuntimeConfig.defaults())
    first = native.observe_batch("turn", [ToolExecutionRecord("turn", 1, "sig", "result")])
    assert first.status == "ok" and not first.last_repeated
    second = native.observe_batch("turn", [ToolExecutionRecord("turn", 2, "sig", "result")])
    assert second.status == "ok" and second.last_repeated
    third = native.observe_batch("turn", [ToolExecutionRecord("turn", 3, "sig", "result")])
    assert third.status == "repeat_stagnation" and third.last_repeated
    assert third.matched_window == ("sig", "sig", "sig")
    assert not native.last_result_repeated("other-turn")
    native.clear("turn")
    assert not native.last_result_repeated("turn")


def test_native_stagnation_port_rejects_untyped_input(native_module):
    binding = native_module.TurnStagnation(3, 4)
    for malformed in (["turn", ()], ("turn", [("s", "f")]), ("turn", (("s",),)), ("turn", ((False, "f"),))):
        with pytest.raises((TypeError, ValueError, RuntimeError)):
            binding.observe(malformed)
    assert binding.observe(("turn", (("s", "f"),))) == (0, False, ())


def test_native_stagnation_does_not_silently_fall_back():
    with pytest.raises(RuntimeError, match="native turn stagnation contract unavailable"):
        NativeToolStagnationGuard(object(), RuntimeConfig.defaults())
