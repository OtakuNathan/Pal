"""Actual native semantic checkpoint policy stays differential with the portable host."""
from __future__ import annotations

from dataclasses import replace
import json

import pytest

from pal.llm.compaction_engine import CompactionClockKind, CompactionSnapshot
from pal.llm.continuity_compaction import CONTINUITY_FIELDS
from pal.llm.native_compact_policy import NativePalCompactionPolicy, bind_native_compaction_policy
from pal.llm.resident_compaction import PalCompactionPolicy
from pal.memory.contracts import L1TranscriptMessage
from tests.test_native_live_bridge import native_module  # noqa: F401


def checkpoint():
    return {"schema": "pal.compaction.continuity.v1", "kind": "pal", "summary": {"summary": " 继续 ,} \\ \n"},
            "continuity": {key: ["fact🙂"] if key in {"state", "references"} else [] for key in CONTINUITY_FIELDS},
            "retained_result_refs": ["ref", "ref", "second"],
            "memory_candidates": [None, {"kind": "FACT", "title": "Useful", "summary": "evidence", "source_excerpt": "context",
                "topics": ["one", " one ", "two"], "ignored": True}]}


def snapshot():
    first = {"snapshot_id": "ref", "path": "/tmp/stale", "size_bytes": 5}
    latest = {"snapshot_id": "ref", "path": "/tmp/latest", "size_bytes": 6}
    second = {"snapshot_id": "second", "path": "/tmp/second", "size_bytes": 7}
    return CompactionSnapshot(4000, 1000, CompactionClockKind.USER_TURN, 1, memory_items=((
        L1TranscriptMessage("tool", "first", payload={"result_snapshots": [first]}),
        L1TranscriptMessage("tool", "last", payload={"_pal_result_state": {"snapshot_refs": [latest, second]}}),),))


@pytest.fixture
def native_policy(native_module):
    if not getattr(native_module, "COMPACT_CHECKPOINT_ENABLED", False):
        pytest.skip("native checkpoint policy required")
    selected = bind_native_compaction_policy(native_module)
    assert type(selected) is NativePalCompactionPolicy
    return selected


@pytest.mark.parametrize("wrapper", ["plain", "fence", "prefix", "trailing", "unicode", "comma"])
def test_native_checkpoint_value_and_render_parity(native_policy, wrapper):
    raw = json.dumps(checkpoint(), ensure_ascii=False)
    if wrapper == "fence": raw = "\ufeff```json\n" + raw + "\n```"
    elif wrapper == "prefix": raw = "Here is the checkpoint:\n" + raw
    elif wrapper == "trailing": raw += "\nDone."
    elif wrapper == "unicode": raw = "\u3000" + raw + "\u3000"
    elif wrapper == "comma": raw = raw[:-1] + ",}"
    old = PalCompactionPolicy().validate_checkpoint(raw, snapshot())
    new = native_policy.validate_checkpoint(raw, snapshot())
    assert replace(new, touched_at="") == replace(old, touched_at="")
    assert list(new.payload) == list(old.payload)
    assert new.payload["result_snapshots"][0]["path"] == "/tmp/latest"


@pytest.mark.parametrize("change", [
    {"retained_result_refs": None}, {"retained_result_refs": ["missing"]},
    {"schema": "other"}, {"kind": "bunshin"}, {"summary": []}, {"summary": {}},
    {"summary": {"summary": "\u3000"}}, {"summary": {"summary": "ok", "extra": True}},
    {"continuity": {"state": []}}, {"continuity": {key: [1] for key in CONTINUITY_FIELDS}},
    {"z_extra": True, "a_extra": False},
])
def test_native_checkpoint_exact_refusal(native_policy, change):
    raw = json.dumps({**checkpoint(), **change}, ensure_ascii=False)
    with pytest.raises(ValueError) as expected:
        PalCompactionPolicy().validate_checkpoint(raw, snapshot())
    with pytest.raises(ValueError) as actual:
        native_policy.validate_checkpoint(raw, snapshot())
    assert str(actual.value) == str(expected.value)


@pytest.mark.parametrize("raw", ["", "[]", "{} {}", '{"duplicate":1,"duplicate":2}', '{"x":NaN}',
                                  '{"x":[1,2}', '```json', 'prefix without object'])
def test_native_checkpoint_wrapper_and_json_failures(native_policy, raw):
    with pytest.raises(ValueError) as expected:
        PalCompactionPolicy().validate_checkpoint(raw, snapshot())
    with pytest.raises(ValueError) as actual:
        native_policy.validate_checkpoint(raw, snapshot())
    assert str(actual.value) == str(expected.value)


def test_native_checkpoint_generated_differential_cases(native_policy):
    import random

    rng = random.Random(107)
    portable = PalCompactionPolicy()
    captured = snapshot()
    values = [None, False, True, 1, 23.5, "", "　", "next🙂", [], [None], {},
              {"x": "value,}"}, ["ref", "missing"]]

    def outcome(policy, raw):
        try:
            return ("ok", replace(policy.validate_checkpoint(raw, captured), touched_at=""))
        except ValueError as error:
            return ("invalid", str(error))

    for _ in range(300):
        value = checkpoint()
        for _ in range(rng.randrange(3)):
            value[rng.choice([*value, "extra"])] = rng.choice(values)
        if rng.randrange(4) == 0:
            value.pop(rng.choice(list(value)), None)
        if rng.randrange(5) == 0:
            value["memory_candidates"] = [rng.choice(values) for _ in range(rng.randrange(8))]
        raw = json.dumps(value, ensure_ascii=bool(rng.randrange(2)))
        if rng.randrange(3) == 0:
            raw = raw[:-1] + ",}"
        if rng.randrange(7) == 0:
            raw += " {}"
        wrap = rng.choice([lambda text: text, lambda text: "\ufeff```json\n" + text + "\n```",
                           lambda text: "text:\n" + text, lambda text: "　" + text + "　",
                           lambda text: text + " done"])
        raw = wrap(raw)
        assert outcome(native_policy, raw) == outcome(portable, raw), raw
