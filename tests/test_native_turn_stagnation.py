"""The native owner keeps only the relevant digest window; reference parity is exact."""
from __future__ import annotations

from dataclasses import replace
import random

import pytest

from pal.core.runtime_config import RuntimeConfig
from tests.legacy_host.tool_stagnation import (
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


def test_authored_stagnation_hashes_exact_canonical_values(native_module, monkeypatch):
    from tests.legacy_host import tool_stagnation as contract
    if not getattr(native_module, "TURN_STAGNATION_AUTHORED_ENABLED", False):
        pytest.skip("native authored digest boundary required")
    config = replace(RuntimeConfig.defaults(), stagnation_repeat_threshold=2, stagnation_oscillation_window=4)
    native = NativeToolStagnationGuard(native_module, config)
    assert native.authored_enabled
    name = '探测"\\\x00😀\ud800'
    provider = "provider\udc00"
    args = {"z": [True, None, 2**80, -0.0, 1e-7, float("nan"), float("inf")], "雪": "值"}
    signature = contract.authored_tool_signature(name, args, provider_id=provider)
    expected_signature = contract.canonical_tool_signature_hash(name, args, provider_id=provider)
    randomizer = random.Random(2201)
    texts = ["", "normal result", "\"\\\b\f\n\r\t\x00\x7f", "报价😀\ud800\udfff", "a" * 8192,
             "😀\n" * 4097, "".join(chr(i) for i in range(256))]
    for _ in range(80):
        texts.append("".join(chr(randomizer.randrange(0x110000)) for _ in range(randomizer.randrange(1, 100))))
    # SIMD lexical stops at every lane/tail position, including DEL and high
    # bytes. The bounded scalar path must produce the identical spelling.
    for n in range(35):
        for special in ('"', "\\", "\x00", "\x7f", "雪", "😀", "\ud800"):
            texts.append("a" * n + special + "z" * (34 - n))
    payloads = [dict(ok=i % 2 == 0, text=text, structured={
        "timestamp": i, "nested": [{"trace_id": "noise", "x": -0.0}, {"event_id": i, "number": 2**80}],
        "tuple_remains_legacy": ({"request_id": "not_normalized_inside_tuple", "x": float("-inf")},),
        "雪": "\ud800", "n": 1e-7,
    }) for i, text in enumerate(texts)]
    payloads += [{"custom": [{"timestamp": "noise", "a": 1}], "request_id": 0}, ["extension", {"event_id": "noise", "a": 1}],
                 {"ok": 1, "structured": None, "text": "nonboolean extension"}, ("extension", {"timestamp": 1}),
                 {"ok": False, "structured": None, "text": "short"}]
    for payload in payloads:
        expected_result = contract.canonical_result_fingerprint(payload)
        native.clear("t")
        first = contract.decode_native_stagnation_verdict(native.observe_authored("t", signature, payload))
        assert not first.last_repeated
        # A prehashed observation matches both native digests byte-for-byte.
        second = native.observe_batch("t", [ToolExecutionRecord("t", 1, expected_signature, expected_result)])
        assert second.status == "repeat_stagnation" and second.last_repeated
        assert second.matched_window == (expected_signature, expected_signature)
    # Default fixed result must never be assembled into an intermediate JSON
    # document. Canonical open values (and arbitrary extension payloads) remain
    # the authored boundary, not an approximation of Python's number spelling.
    original = contract._stable_serialize
    def forbid_whole(value):
        if isinstance(value, dict) and (set(value) == {"ok", "structured", "text"}
                                       or set(value) == {"args", "provider_id", "tool_name"}):
            pytest.fail("native fixed digest built a whole Python JSON envelope")
        return original(value)
    with monkeypatch.context() as patch:
        patch.setattr(contract, "_stable_serialize", forbid_whole)
        native.clear("t")
        value = contract.authored_tool_signature(name, args, provider_id=provider)
        native.observe_authored("t", value, dict(ok=True, text="a" * 16384, structured=None))


def test_authored_stagnation_refuses_invalid_boundary_without_observing(native_module):
    from tests.legacy_host import tool_stagnation as contract
    if not getattr(native_module, "TURN_STAGNATION_AUTHORED_ENABLED", False):
        pytest.skip("native authored digest boundary required")
    binding = native_module.TurnStagnation(2, 4)
    value = ("t", "probe", "", "{}", (True, "null", "body"))
    first = binding.observe_authored(value)
    assert first == (0, (0, False, ()))
    # The opaque fragment contract uses printable canonical ASCII supplied
    # by the facade; a missing or noncanonical text extent is explicit.
    for invalid in (("t", "probe", "", "", value[4]), ("t", "probe", "", "{}", (True, "\n", "body")),
                    ("t", "probe", "", "{}", "雪")):
        assert binding.observe_authored(invalid)[0] == contract.StagnationDigestCode.INVALID_CANONICAL
        assert not binding.repeated("t")
    second = binding.observe_authored(value)
    assert second[0] == 0 and second[1][0] == 1 and second[1][1]
    for invalid in (("t", "probe", "", "{}", (1, "null", "body")), ("t", "probe", "", "{}", (True, "null", 1)),
                    ("t", False, "", "{}", "null")):
        with pytest.raises((TypeError, ValueError, RuntimeError)):
            binding.observe_authored(invalid)


def test_accepted_native_signature_matches_python_canonical_json(native_module):
    """Exercise the no-exception business driver against the Python oracle."""
    import json
    import math
    import os
    from pathlib import Path
    import struct
    import subprocess

    from tests.legacy_host.tool_stagnation import canonical_tool_signature_hash

    if not getattr(native_module, "TURN_STAGNATION_ACCEPTED_ENABLED", False):
        pytest.skip("native accepted digest boundary required")
    build = os.environ.get("PAL_NATIVE_LIVE_DIR")
    driver = Path(build) / "native_turn_guard_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("standalone native parity driver not in installed image")
    rng = random.Random(1723)
    values = [
        0.0, -0.0, 5e-324, -5e-324, 1e-4, 1e-5, 1e15, 1e16,
        1.2345678901234567, 1.7976931348623157e308, 2.2250738585072014e-308,
        -2**63, 2**64 - 1, True, False, None, '雪😀\x7f\x00"\\',
    ]
    for _ in range(8000):
        value = struct.unpack("!d", rng.getrandbits(64).to_bytes(8, "big"))[0]
        if math.isfinite(value):
            values.append(value)
    rows = [
        {},
        {"\U00010000": "b", "\uffff": "a", "z": values[:18], "a": {"\x00": "\n", "": []}},
        {f"key-{i:03d}": [i, str(i)] for i in reversed(range(40))},
        {f"outer-{i:03d}": {f"child-{j:03d}": [i, j] for j in reversed(range(40))}
         for i in reversed(range(30))},
        {f"wide-{i:05d}": i for i in reversed(range(16400))},
    ]
    for i in range(0, len(values), 21):
        rows.append({"z": values[i:i + 21], "a": {"nested": [True, {"\u96ea": 1.0}]}})
    encoded = "".join(
        canonical_tool_signature_hash("probe", args)
        + "\t" + json.dumps(args, ensure_ascii=True, separators=(",", ":")) + "\n"
        for args in rows
    )
    result = subprocess.run([str(driver), "--accepted-parity"], input=encoded, text=True,
                            capture_output=True, check=False, timeout=30)
    assert result.returncode == 0, result.stderr
