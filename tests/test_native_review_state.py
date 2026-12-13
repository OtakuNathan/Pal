"""Native memory-review reducer parity and fail-closed human decisions."""
from __future__ import annotations

import copy
import json
import random

import pytest

from pal.control.contracts import ControlRoute
from pal.memory.native_review_state import NativeReviewStatePolicy
from pal.memory.proposals import normalize_memory_candidates
from pal.memory.review_state import PortableReviewStatePolicy
from tests.test_native_live_bridge import native_module  # noqa: F401


FACT = {"kind": "FACT", "title": "One", "summary": "Body", "source_excerpt": "Source"}
CASE = {**FACT, "kind": "case", "title": "Two",
        "star": {"situation": "s", "task": "t", "action": "a", "result": "r"}}
ROUTE = ControlRoute("local", "socket", {"chat_id": 1, "thread_id": "2", "user_id": "u", "session_id": "a"})
DIGEST = "a" * 64


@pytest.fixture
def native_policy(native_module):
    if getattr(native_module, "MEMORY_REVIEW_STATE_ENABLED", 0) != 5:
        pytest.skip("native review state requires the full history image")
    return NativeReviewStatePolicy(native_module)


def stage(policy, source=None, candidates=None):
    return policy.create("batch", "provider", source or {}, ROUTE, candidates if candidates is not None else [FACT, CASE],
                         normalize_memory_candidates, legacy=False)


def test_native_review_owner_facts_match_portable(native_policy):
    legacy = PortableReviewStatePolicy()
    targets = [
        {"chat_id": 1, "thread_id": "2", "user_id": "u"},
        {"chat_id": "1", "thread_id": 2, "user_id": "u"},
        {"chat_id": 1, "thread_id": "2"},
        {"chat_id": 0, "thread_id": None, "user_id": False},
        {"chat_id": True, "thread_id": "2", "user_id": "u"},
    ]

    def result(policy, state, route):
        try:
            policy.check_owner(state, route)
            return "ok"
        except ValueError as error:
            return str(error)

    for old in targets:
        saved = stage(legacy)
        saved["route"]["reply_target"] = old
        for new in targets:
            incoming = ControlRoute("local", "socket", new)
            assert result(native_policy, saved, incoming) == result(legacy, saved, incoming)
        for incoming in (None, ControlRoute("other", "socket", old)):
            assert result(native_policy, saved, incoming) == result(legacy, saved, incoming)


@pytest.mark.parametrize("seed", range(5))
def test_native_review_state_matches_legacy_sequence(native_policy, seed):
    rng = random.Random(seed)
    legacy = PortableReviewStatePolicy()

    def restart():
        source = {"normalization_diagnostics": rng.choice(([], ["source"], {"key": True}, "中🌈")),
                  "task_id": "task"}
        raw = [None, FACT, CASE]
        left = stage(legacy, source, raw)
        right = stage(native_policy, source, raw)
        assert left == right
        assert json.dumps(left, ensure_ascii=False) == json.dumps(right, ensure_ascii=False)
        return left, right

    left, right = restart()

    def attempt(policy, state, args):
        try:
            return policy.apply(copy.deepcopy(state), args)
        except ValueError as error:
            return str(error)

    values = ["a\r\na\u2028中文\u0085b\x1c b", "new title", "", "\u3000", None, 1, "x\0中"]
    for _ in range(240):
        if left["status"] == "completed" and rng.randrange(3) == 0:
            left, right = restart()
        elif left["status"] == "authorized" and rng.randrange(4) == 0:
            result = {"status": "error", "results": [], "metadata": {"reason": "fixture"}}
            if rng.getrandbits(1):
                left = legacy.fail(left, "failed", result)
                right = native_policy.fail(right, "failed", result)
            else:
                left = legacy.finish(left, ["fact:1"], {"status": "ok"})
                right = native_policy.finish(right, ["fact:1"], {"status": "ok"})
        elif rng.randrange(8) == 0:
            left = legacy.resume(left, ROUTE)
            right = native_policy.resume(right, ROUTE)
        else:
            args = {"revision": str(left["revision"]) if rng.randrange(5) else "stale",
                    "decision": rng.choice(("accept", "skip", "save", "view", "edit", "field", "overview",
                                            "submit", "retry", "unknown")),
                    "candidate_id": rng.choice(("c1", "c2", "absent")),
                    "field": rng.choice(("title", "summary", "topics", "situation", "result", "invalid")),
                    "input_values": {"value": rng.choice(values)}}
            l = attempt(legacy, left, args)
            r = attempt(native_policy, right, args)
            assert l == r, args
            if isinstance(l, str):
                continue
            left, right = l.state, r.state
            if l.submit:
                accepted = sum(item["decision"] == "accepted" for item in left["drafts"])
                digest = DIGEST if accepted else ""
                left = legacy.submit(left, args, accepted, digest)
                right = native_policy.submit(right, args, accepted, digest)
        assert left == right
        assert json.dumps(left, ensure_ascii=False) == json.dumps(right, ensure_ascii=False)
        assert legacy.requests(left) == native_policy.requests(right)


def test_native_review_exact_submission_guard_and_malformed_state(native_policy):
    state = stage(native_policy, candidates=[FACT])
    with pytest.raises(ValueError, match="not received final submission authorization"):
        native_policy.check_submission(state, DIGEST)
    with pytest.raises(ValueError, match="Mark every candidate"):
        native_policy.apply(state, {"revision": 1, "decision": "submit"})
    state = native_policy.apply(state, {"revision": 1, "decision": "accept", "candidate_id": "c1"}).state
    args = {"revision": 2, "decision": "submit"}
    assert native_policy.apply(state, args).submit
    with pytest.raises(RuntimeError, match="invalid durable"):
        native_policy.submit(state, args, 0, "")
    with pytest.raises(RuntimeError, match="invalid durable"):
        native_policy.submit(state, args, 1, "not-a-hash")
    authorized = native_policy.submit(state, args, 1, DIGEST)
    native_policy.check_submission(authorized, DIGEST)
    with pytest.raises(ValueError, match="not received final submission authorization"):
        native_policy.check_submission(authorized, "b" * 64)
    failed = native_policy.fail(authorized, "fixture", {"status": "error"})
    with pytest.raises(ValueError, match="not received final submission authorization"):
        native_policy.check_submission(failed, DIGEST)
    with pytest.raises(RuntimeError, match="invalid durable"):
        native_policy.finish(state, ["fact:1"])
    with pytest.raises(RuntimeError, match="invalid durable"):
        native_policy.apply({**state, "revision": "not-an-integer"}, args)


@pytest.mark.parametrize("source", [
    {},
    {"task_id": "master", "source_kind": "bunshin", "source_label": "中文🌈"},
    {"task_id": "", "source_kind": "compact"},
    {"task_id": 17, "weight": 1e-7, "other": [-0.0, True, None, 0.1]},
    {"task_id": True},
])
def test_native_review_request_projection_retains_provider_digest(native_policy, source):
    from dataclasses import asdict
    from pal.memory.mutations import content_hash

    portable = PortableReviewStatePolicy()
    state = stage(portable, source, [
        {**FACT, "task_id": "candidate-task", "canonical_key": "key", "topics": ["one", "二"]},
        CASE, {**FACT, "title": "skip"}, {**FACT, "title": "pending"},
    ])
    for draft in state["drafts"][:2]:
        draft["decision"] = "accepted"
    state["drafts"][0]["edited"] = True
    state["drafts"][2]["decision"] = "skipped"
    expected = portable.requests(state)
    batch = native_policy.request_batch(state)
    actual = batch.requests
    assert batch.digest == content_hash([asdict(row) for row in actual])
    assert actual == expected
    assert content_hash([asdict(row) for row in actual]) == content_hash([asdict(row) for row in expected])
    assert [row.mutation_id for row in actual] == ["batch:c1", "batch:c2"]
    # Both owners must accept a persisted authorization created by the other.
    state["drafts"][3]["decision"] = "skipped"
    args = {"revision": 1, "decision": "submit"}
    digest = content_hash([asdict(row) for row in actual])
    for author, reader in ((portable, native_policy), (native_policy, portable)):
        authorized = author.submit(copy.deepcopy(state), args, len(actual), digest)
        reader.check_submission(authorized, content_hash([asdict(row) for row in reader.requests(authorized)]))


def test_native_review_request_missing_authoritative_task_refused(native_policy):
    state = stage(PortableReviewStatePolicy(), {"source_kind": "bunshin"}, [{**FACT, "task_id": "candidate-task"}])
    state["drafts"][0]["decision"] = "accepted"
    with pytest.raises(ValueError, match="no authoritative Task binding"):
        native_policy.requests(state)
    state["source"]["task_id"] = "authoritative"
    state["drafts"][0]["content"]["canonical_key"] = {"invalid": True}
    with pytest.raises(RuntimeError, match="invalid durable"):
        native_policy.requests(state)


def test_native_review_pending_selection_preserves_durable_order(native_policy):
    portable = PortableReviewStatePolicy()
    candidates = [stage(portable) for _ in range(5)]
    for i, state in enumerate(candidates):
        state["batch_id"] = str(i)
    candidates[0]["status"] = "completed"
    candidates[1]["route"]["endpoint_id"] = "other"
    candidates[2]["route"]["reply_target"]["user_id"] = "other"
    for order in (candidates, candidates[::-1], candidates[1:3] + candidates[:1]):
        for incoming in (ROUTE, None, ControlRoute("other", "socket", ROUTE.reply_target)):
            try:
                expected = portable.select_pending(order, incoming)
            except ValueError:
                with pytest.raises(ValueError, match="No pending memory proposals"):
                    native_policy.select_pending(order, incoming)
            else:
                assert native_policy.select_pending(order, incoming) is expected


def test_native_review_panel_and_callback_payloads_match_portable(native_policy):
    portable = PortableReviewStatePolicy()
    review = stage(portable, {"source_label": "中文 source 🌈", "task_id": "parent"}, [
        None, {**FACT, "why_durable": "Durable", "topics": ["a", "二"], "task_id": "local"}, CASE])
    accepted = portable.apply(copy.deepcopy(review), {"revision": 1, "decision": "accept", "candidate_id": "c1"}).state
    marked = portable.apply(copy.deepcopy(accepted), {"revision": 2, "decision": "skip", "candidate_id": "c2"}).state
    authorized = portable.submit(copy.deepcopy(marked), {"revision": 3, "decision": "submit"}, 1, DIGEST)
    failed = portable.fail(copy.deepcopy(authorized), "old diagnostic", {
        "status": "error", "metadata": {"error": "PermissionError: rejected", "token": "not-for-display"}})
    completed = portable.finish(copy.deepcopy(authorized), ["ref"])
    invalidated = {**completed, "result": {"invalidated": True}}
    for state in [review, accepted, marked, authorized, failed, completed, invalidated]:
        for view, candidate, field in [
            ("overview", "", ""), ("view", "c1", ""), ("view", "c2", ""),
            ("edit", "c1", ""), ("edit", "c2", ""), ("field", "c1", "topics"),
            ("field", "c2", "situation"), ("field", "c2", "title"),
            ("field", "c1", "result"), ("field", "missing", "summary"),
            ("unknown", "c2", ""), ("view", "missing", ""),
        ]:
            for opening in (True, False):
                for banner in ("", "User-facing banner"):
                    kwargs = dict(view=view, candidate_id=candidate, field=field, opening=opening, banner=banner)
                    assert native_policy.delivery(state, ROUTE, **kwargs) == portable.delivery(state, ROUTE, **kwargs)


def test_native_review_receipt_recovery_checks_exact_digest(native_policy):
    portable = PortableReviewStatePolicy()
    state = stage(portable, candidates=[FACT])
    assert not native_policy.should_reconcile(state)
    state = portable.apply(state, {"revision": 1, "decision": "accept", "candidate_id": "c1"}).state
    state = portable.submit(state, {"revision": 2, "decision": "submit"}, 1, DIGEST)
    for value in (state, portable.fail(copy.deepcopy(state), "unknown outcome", {"status": "error"})):
        assert native_policy.should_reconcile(value)
        assert native_policy.matches_provider(value, "provider")
        assert not native_policy.matches_provider(value, None)
        assert not native_policy.matches_provider(value, "replacement")
        with pytest.raises(ValueError, match="receipt does not match"):
            native_policy.reconcile(value, DIGEST, "b" * 64, "not json")
        result = native_policy.reconcile(value, DIGEST, DIGEST, '["ref"]')
        assert result == portable.reconcile(copy.deepcopy(value), DIGEST, DIGEST, '["ref"]')
        assert not native_policy.should_reconcile(result)

def test_native_review_request_digest_matches_python_numeric_and_unicode_corpus(native_policy):
    import math
    import random
    import struct
    from dataclasses import asdict
    from pal.memory.mutations import content_hash

    randomizer = random.Random(2101)
    floats = [-0.0, 0.0, 1e-4, 1e-5, 1e15, 1e16, 5e-324, 1.7976931348623157e308]
    for _ in range(4000):
        value = struct.unpack(">d", randomizer.getrandbits(64).to_bytes(8, "big"))[0]
        if math.isfinite(value):
            floats.append(value)
    # Batches keep the existing bounded review payload and compare the
    # canonical bytes of the actual projected DTO, not an approximate float.
    for offset in range(0, len(floats), 64):
        source = {"z": floats[offset:offset+64], "é": {"😀": 18446744073709551615,
                  "a": -9223372036854775808, "中": "\t\n\r\b\f\x00\x1f\"\\",
                  "a\x7f": True}, "空": None}
        state = stage(PortableReviewStatePolicy(), source)
        state["drafts"][0]["decision"] = "accepted"
        batch = native_policy.request_batch(state)
        assert batch.digest == content_hash([asdict(row) for row in batch.requests])
        assert batch.digest == PortableReviewStatePolicy().request_batch(state).digest


def test_native_review_source_opaque_integers_preserve_every_transition(native_policy):
    portable = PortableReviewStatePolicy()
    from dataclasses import asdict
    from pal.memory.mutations import content_hash

    source = {"source_kind": "compact", "task_id": "real-task",
              "source_dependencies": [{"reference": "local", "opaque": 2**180 + 17}],
              "nested": {"😀": [None, 2**100 + 1, -(2**127 + 3)], "zero": -0.0},
              "normalization_diagnostics": ["fixture"]}
    state = stage(native_policy, source, [FACT])
    expected = stage(portable, source, [FACT])
    assert state == expected
    for policy in (native_policy, portable):
        state = policy.apply(state, {"revision": state["revision"], "decision": "save",
                                     "candidate_id": "c1", "field": "title",
                                     "input_values": {"value": "修改"}}).state
        assert state["source"] == source
    state = native_policy.resume(state, ROUTE)
    state = native_policy.apply(state, {"revision": state["revision"], "decision": "accept",
                                       "candidate_id": "c1"}).state
    batch = native_policy.request_batch(state)
    assert batch.requests[0].payload["source"] == source
    assert batch.digest == portable.request_batch(state).digest
    assert batch.digest == content_hash([asdict(row) for row in batch.requests])
    authorized = native_policy.submit(state, {"revision": state["revision"], "decision": "submit"},
                                      len(batch.requests), batch.digest)
    portable.check_submission(authorized, portable.request_batch(authorized).digest)
    native_policy.check_submission(authorized, batch.digest)
    provider_result = {"status": "error", "metadata": {"counter": 2**145 + 9}}
    failed = native_policy.fail(authorized, "fixture", provider_result)
    assert failed["source"] == source
    assert failed["result"]["provider_result"] == provider_result
    assert native_policy.resume(failed, ROUTE)["result"]["provider_result"] == provider_result
    completed = native_policy.reconcile(failed, batch.digest, batch.digest, '["ref"]')
    assert completed["source"] == source
    assert completed["result"]["references"] == ["ref"]
    assert "provider_result" not in completed["result"]
    final_result = {**provider_result, "status": "ok", "payload": source}
    finished = native_policy.finish(authorized, ["ref"], final_result)
    assert finished["result"]["provider_result"] == final_result
    assert native_policy.resume(finished, ROUTE)["result"]["provider_result"] == final_result


def test_native_review_source_keeps_strict_authority_and_duplicate_refusals(native_policy):
    # Opaque values do not change the existing typed binding domain.
    state = stage(PortableReviewStatePolicy(), {"task_id": 2**100 + 1})
    state["drafts"][0]["decision"] = "accepted"
    with pytest.raises(RuntimeError, match="invalid durable"):
        native_policy.request_batch(state)
    # An ambiguous nested object cannot silently alter a durable record.
    state = stage(PortableReviewStatePolicy(), {"opaque": {"key": 1}})
    state["drafts"][0]["decision"] = "accepted"
    raw = json.dumps(state, separators=(",", ":")).replace('"key":1', '"key":1,"key":2')
    receipt = native_policy._owner.requests(raw, "")
    assert receipt[0] != 0 and receipt[2:] == ("", "", False, ())


@pytest.mark.parametrize("source,required,refs", [
    ({}, False, ()),
    ({"source_dependencies": None}, True, ()),
    ({"source_dependencies": {"opaque": 2**180 + 19}, "memory_refs": ["fact:一", "fact:二", "fact:一"]},
     True, ("fact:一", "fact:二", "fact:一")),
])
def test_review_batch_carries_provider_source_contract(native_policy, source, required, refs):
    portable = PortableReviewStatePolicy()
    state = stage(portable, source, [FACT])
    state["drafts"][0]["decision"] = "accepted"
    batch = native_policy.request_batch(state)
    assert batch == portable.request_batch(state)
    assert batch.requires_source_validation is required
    assert batch.source_refs == refs
    assert batch.requests[0].payload["source"] == source


@pytest.mark.parametrize("refs", [None, "fact:one", {"fact:one": True}, [1], [2**140]])
def test_malformed_review_source_references_refused(native_policy, refs):
    portable = PortableReviewStatePolicy()
    state = stage(portable, {"memory_refs": refs}, [FACT])
    state["drafts"][0]["decision"] = "accepted"
    for policy in (portable, native_policy):
        with pytest.raises(RuntimeError, match="invalid durable"):
            policy.request_batch(state)
