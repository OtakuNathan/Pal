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
    if getattr(native_module, "MEMORY_REVIEW_STATE_ENABLED", 0) != 1:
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
