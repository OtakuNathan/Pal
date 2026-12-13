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



@pytest.fixture
def native_candidate_module(native_module):
    if getattr(native_module, "MEMORY_CANDIDATE_NORMALIZER_ENABLED", 0) != 1:
        pytest.skip("native memory candidate normalization requires the full history image")
    return native_module

def test_native_candidate_normalization_matches_independent_legacy(native_candidate_module):
    native_module = native_candidate_module
    import random
    from pal.memory.native_proposals import NativeMemoryCandidateNormalizer
    from pal.memory.proposals import normalize_memory_candidates

    native = NativeMemoryCandidateNormalizer(native_module)
    rng = random.Random(7194)
    fact = {"kind": " FACT ", "title": "Title", "summary": "Body", "source_excerpt": "Excerpt",
            "topics": [" a ", "a", "\u3000", "中文", "中文"], "why_durable": None}
    case = {**fact, "kind": " CASE ", "star": {"result": "Result", "situation": "Situation",
                                             "action": "Action", "task": "Task", "unused": "removed"}}
    random_values = [None, False, True, 0, -0.0, 1, 3.4, "", "\u3000", "x\0中", [], {}, ["a"], [1],
                     {"x": "y"}, {"situation": "s", "task": "t", "action": "a", "result": "r"}]
    fields = (*fact.keys(), "confidence", "task_id", "search_text", "canonical_key", "star", "extra")
    fixed = [None, False, {}, "text", [], [fact], [case], [None, {"kind": []}, {"kind": {}}, fact, case],
             [{**fact, "source_excerpt": 0, "search_text": "fallback"}],
             [{**fact, "topics": " \u2003 first  \u3000"}]]
    for value in fixed:
        for limit in (None, 0, -1, 1, 5):
            actual = native(value, limit=limit)
            expected = normalize_memory_candidates(value, limit=limit)
            assert actual == expected
            assert json.dumps(actual, ensure_ascii=False) == json.dumps(expected, ensure_ascii=False)

    def candidate():
        if rng.randrange(6) == 0:
            return rng.choice(random_values)
        value = dict(rng.choice((fact, case)))
        for _ in range(rng.randrange(5)):
            key = rng.choice(fields)
            if rng.randrange(4) == 0:
                value.pop(key, None)
            else:
                value[key] = rng.choice(random_values)
        entries = list(value.items())
        rng.shuffle(entries)
        return dict(entries)

    for _ in range(1200):
        value = [candidate() for _ in range(rng.randrange(11))]
        limit = rng.choice((None, 0, 1, 3, 5, -1))
        actual = native(value, limit=limit)
        expected = normalize_memory_candidates(value, limit=limit)
        assert actual == expected, (value, limit)
        assert json.dumps(actual, ensure_ascii=False) == json.dumps(expected, ensure_ascii=False)


def test_native_proposal_binding_refuses_old_abi_and_malformed_input(native_candidate_module):
    native_module = native_candidate_module
    from types import ModuleType
    from pal.memory.native_proposals import NativeMemoryCandidateNormalizer

    old = ModuleType("old")
    old.COMPACT_CHECKPOINT_ENABLED = 1
    with pytest.raises(RuntimeError, match="semantic checkpoint contract unavailable"):
        bind_native_compaction_policy(old)
    with pytest.raises(RuntimeError, match="normalizer unavailable"):
        NativeMemoryCandidateNormalizer(old)
    owner = native_module.MemoryCandidateNormalizer(1)
    assert owner.normalize('{"x":1,"x":2}', True, 5)[0] == 1
    assert owner.normalize("[", True, 5)[0] == 1
    assert native_module.MemoryCandidateNormalizer(999).normalize("[]", True, 5)[0] == 2
    native = NativeMemoryCandidateNormalizer(native_module)
    for non_json in (("tuple",), [{"topics": ("tuple",)}], [{1: "non-string key"}]):
        with pytest.raises(ValueError, match="must be a JSON value"):
            native(non_json)


def test_native_review_stage_uses_same_normalizer_as_checkpoint(native_candidate_module):
    native_module = native_candidate_module
    from pal.control.contracts import ControlRoute
    from pal.memory.native_proposals import NativeMemoryCandidateNormalizer
    from pal.memory.proposals import MemoryProposalBatch
    from pal.memory.service import MemoryService

    native = NativeMemoryCandidateNormalizer(native_module)
    memory = MemoryService(memory_candidate_normalizer=native, l2_store=None)
    legacy = MemoryService()
    route = ControlRoute("local", "socket", {"session_id": "review"})
    raw = checkpoint()["memory_candidates"]
    batch = MemoryProposalBatch("fixture", tuple([None, *raw, *raw, *raw, *raw, *raw, *raw]), {})
    left = legacy.reviews.stage(batch, route)
    right = memory.reviews.stage(batch, route)
    assert right == left
    assert memory.reviews.normalizer is native
    assert memory.borrow_context().memory_candidate_normalizer is native
    uncapped = MemoryProposalBatch("uncapped", batch.candidates, batch.source)
    left = legacy.reviews.stage(uncapped, route, legacy=True)
    right = memory.reviews.stage(uncapped, route, legacy=True)
    assert right == left
    assert len(right["drafts"]) == 6


def test_actual_native_bootstrap_review_normalizes_in_cpp(native_candidate_module, tmp_path, monkeypatch):
    native_module = native_candidate_module
    import asyncio
    from tests.legacy_host.service import compose_runtime
    from pal.control.contracts import ControlRoute
    from tests.legacy_host.native_profile import _PILOTS
    from pal.memory.native_proposals import NativeMemoryCandidateNormalizer
    from pal.memory.proposals import MemoryProposalBatch
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)

    async def run():
        wizard = WizardService()
        root = wizard.provision_stub_runtime(tmp_path / "runtime")
        handle = compose_runtime(wizard=wizard, registration=root.registration,
                                 database=root.database, native_core=True)
        try:
            memory = handle.memory_service
            assert isinstance(memory.memory_candidate_normalizer, NativeMemoryCandidateNormalizer)
            from pal.memory.native_review_store import NativeReviewStore
            review = memory.reviews
            assert isinstance(review.store, NativeReviewStore)
            assert review.normalizer is memory.memory_candidate_normalizer
            from pal.memory.native_review_state import NativeReviewStatePolicy
            policy = review.state_policy
            assert isinstance(policy, NativeReviewStatePolicy)
            normalizer = review.normalizer
            owner = review.store._owner
            calls = []

            class Observed:
                def coordinate(self, command, facet):
                    calls.append((command[0], command[8]))
                    return owner.coordinate(command, facet)

                def __getattr__(self, name):
                    return getattr(owner, name)

            class ForbiddenNormalizer:
                def normalize(self, *args):
                    pytest.fail("native review staged candidate normalization in Python")

            class ForbiddenPolicy:
                def create(self, *args):
                    pytest.fail("native review re-entered Python stage orchestration")

            review.store._owner = Observed()
            policy._owner = ForbiddenPolicy()
            normalizer._owner = ForbiddenNormalizer()
            route = ControlRoute("local", "socket", {"session_id": "fixture"})
            candidates = checkpoint()["memory_candidates"]
            with monkeypatch.context() as guard:
                guard.setattr(memory.review_storage, "connection",
                              lambda **_: pytest.fail("native review entered portable catalog connection"))
                staged = review.stage(MemoryProposalBatch("native-review", tuple([None, *candidates]), {}), route)
            assert calls == [(0, False)]
            assert staged["status"] == "reviewing"
            assert len(staged["drafts"]) == 1
            assert staged["diagnostics"] == ["memory_candidates[0]:invalid_object", "memory_candidates[1]:invalid_object",
                                             "memory_candidates[2]:extra_fields_removed"]
            assert staged["authorization"] == ""
        finally:
            await handle.stop_async()
        assert review.store._owner is None

    asyncio.run(run())
