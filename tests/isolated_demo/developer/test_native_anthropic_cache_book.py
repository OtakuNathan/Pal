"""Native Anthropic economics owner versus the existing portable planner.

Span facts in this test are the Python oracle's exact encoded facts, not a
production data path. The native book's lookup interface will be implemented
by the retained native Anthropic shape index.
"""
from __future__ import annotations

from dataclasses import asdict, replace
import json
import os
from pathlib import Path
import random
import subprocess

import pytest

from pal.llm.ir import LLMMessageIR, LLMUsageIR, MessageRole, MessageState, PromptRegionIR, TextPartIR, WireShape
from pal.llm.prompt_cache import PromptCacheCoordinator, _capability_float, _capability_int
from pal.llm.shapes.anthropic_messages import AnthropicMessagesCodec
from tests.test_prompt_cache_policy import _active_tool_request, _explicit_context, _extend_active_tool_request, _next_request, _request


@pytest.fixture
def driver():
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("native Anthropic cache book build not supplied")
    path = Path(build) / "native_anthropic_cache_book_driver"
    if not path.is_file():
        pytest.skip("native Anthropic cache book driver not built")
    return path


def execute(driver, steps, **limits):
    result = subprocess.run([str(driver)], input=json.dumps({"steps": steps, **limits}), text=True, capture_output=True, timeout=30)
    assert result.returncode == 0, result.stderr
    return json.loads(result.stdout)


def context(gateway=False, **economics):
    return _explicit_context(WireShape.ANTHROPIC_MESSAGES, "anthropic", "anthropic/claude-sonnet-4" if gateway else "claude-sonnet-4",
        provider_id="OpenRouter" if gateway else "Anthropic", base_url="https://openrouter.ai/api/v1" if gateway else "https://api.anthropic.com/v1",
        capabilities={"prompt_cache": {"mode": "explicit", **economics}})


def span_facts(request, raw):
    regions = {r: i for i, r in enumerate((PromptRegionIR.UNSPECIFIED, PromptRegionIR.STABLE_SYSTEM,
        PromptRegionIR.SETTLED_HISTORY, PromptRegionIR.ACTIVE_INPUT, PromptRegionIR.ACTIVE_HISTORY, PromptRegionIR.ACTIVE_DYNAMIC))}
    spans = {s.message_id: s for s in raw.message_spans}
    return [{"message_id": m.message_id, "fingerprint": spans[m.message_id].cache_prefix_fingerprint,
             "tokens": spans[m.message_id].estimated_cache_prefix_tokens, "position": i, "region": regions[m.prompt_region],
             "complete": m.state is MessageState.COMPLETE, "path": spans[m.message_id].cache_targets[-1] if spans[m.message_id].cache_targets else None}
            for i, m in enumerate(request.messages) if m.message_id in spans]


def state(track):
    return {key: getattr(track, key) for key in ("submitted_message_id", "submitted_fingerprint", "submitted_prefix_tokens",
        "submitted_sequence", "last_recorded_sequence", "accumulated_reprocessed_tokens")}


class Trace:
    def __init__(self, ctx, threshold=0, minimum=1024):
        self.ctx = ctx
        self.co = PromptCacheCoordinator(rolling_net_threshold_tokens=threshold, minimum_prefix_tokens=minimum)
        self.economics = {"minimum": _capability_int(ctx.capabilities, "minimum_tokens", minimum),
            "threshold": _capability_int(ctx.capabilities, "net_threshold_tokens", threshold),
            "read": _capability_float(ctx.capabilities, "read_multiplier", .1),
            "anchor_write": _capability_float(ctx.capabilities, "anchor_write_multiplier", 2.),
            "frontier_write": _capability_float(ctx.capabilities, "frontier_write_multiplier", _capability_float(ctx.capabilities,"write_multiplier",1.25))}
        self.steps, self.expected = [], []
        self.plans = {}
        self.decisions = set()

    def snapshot(self, plan):
        stats = self.co._stats[plan.scope_key]
        return {"sequence": stats.next_plan_sequence, "last_success": max(0, stats.observed_sequence), "anchor": state(stats.anchor),
                "frontier": state(stats.frontier), "anchor_base_fingerprint": stats.anchor_base_fingerprint, "frontier_epoch": stats.frontier_epoch}

    def prepare(self, req):
        raw = AnthropicMessagesCodec().encode(req, self.ctx)
        plan = self.co.plan(req, self.ctx, raw)
        ticket = str(len(self.plans))
        actual = self.co.inject(raw, plan)
        self.plans[ticket] = (plan, actual.applied_cache_breakpoint_message_ids)
        self.steps.append({"action": "prepare", "ticket": ticket, "scope": req.logical_scope_id or "default",
            "turn": str(req.metadata.get("turn_id") or req.metadata.get("artifact_turn_id") or ""), "frontier_turn": str(req.metadata.get("turn_id", "")),
            "now": len(self.steps)+1,"spans": span_facts(req, raw), "economics": self.economics})
        expected = {"sequence": plan.plan_sequence, "estimated_prefix_tokens": plan.estimated_prefix_tokens,
                    "anchor": asdict(plan.anchor), "frontier": asdict(plan.frontier), "points": [asdict(p) for p in plan.breakpoints]}
        for point in expected["points"]:
            assert point.pop("path") == ()
        self.decisions.update((plan.anchor.decision, plan.frontier.decision))
        self.expected.append({"plan": expected, "snapshot": self.snapshot(plan)})
        return ticket, plan

    def admit(self, ticket):
        plan, _ = self.plans[ticket]
        self.steps.append({"action": "admit", "ticket": ticket})
        self.expected.append({"settlement": "accepted", "snapshot": self.snapshot(plan)})

    def success(self, ticket, omit=(), *, stale=False):
        plan, actual = self.plans[ticket]
        applied = tuple(i for i in actual if i not in omit)
        self.co.record_success(plan, LLMUsageIR(reported=True), applied_cache_breakpoint_message_ids=applied)
        self.steps.append({"action": "success", "ticket": ticket, "now": len(self.steps)+1, "applied": applied})
        self.expected.append({"settlement": "stale" if stale else "accepted", "snapshot": self.snapshot(plan)})

    def fail(self, ticket):
        plan, _ = self.plans[ticket]
        self.steps.append({"action": "fail", "ticket": ticket})
        self.expected.append({"settlement": "accepted", "snapshot": self.snapshot(plan)})

    def turn(self, req, omit=(), failure=False):
        ticket, plan = self.prepare(req)
        self.admit(ticket)
        self.fail(ticket) if failure else self.success(ticket, omit)
        return plan

    def compare(self, driver):
        result = execute(driver, self.steps)
        for index, (actual, expected) in enumerate(zip(result, self.expected, strict=True)):
            if "plan" in expected:
                assert actual["lookups"][0] <= 2 and actual["lookups"][1] <= 2 and actual["lookups"][2] == 3
                actual["plan"].pop("incarnation")
            actual["snapshot"].pop("incarnation")
            assert {key: actual[key] for key in expected} == expected, index
        return result


@pytest.mark.parametrize("gateway", [False, True])
@pytest.mark.parametrize("threshold", [0, 1024, 4096])
def test_anthropic_economic_owner_matches_portable_trace(driver, gateway, threshold):
    trace = Trace(context(gateway), threshold)
    initial = _request()
    trace.turn(initial, failure=True)
    for _ in range(6):
        trace.turn(initial)
    # Equal bytes under a new message ID transfer the submitted identity.
    renamed = replace(initial, messages=tuple(replace(m, message_id=m.message_id+"-rename") if m.prompt_region is PromptRegionIR.ACTIVE_INPUT else m for m in initial.messages))
    trace.turn(renamed)
    first = _active_tool_request(renamed, suffix="a")
    trace.turn(first)
    trace.turn(first, omit=tuple(m.message_id for m in first.messages if m.prompt_region is PromptRegionIR.ACTIVE_HISTORY))
    trace.turn(_extend_active_tool_request(first, suffix="b"))
    # A newer prepare supersedes a submitted request even if the older succeeds first.
    old, _ = trace.prepare(first); trace.admit(old)
    new, _ = trace.prepare(_extend_active_tool_request(first, suffix="c")); trace.admit(new)
    trace.success(old, stale=True); trace.success(new)
    trace.turn(_next_request(renamed))
    changed = replace(initial, messages=(replace(initial.messages[0], parts=(TextPartIR("changed stable" * 300),)), *initial.messages[1:]))
    trace.turn(changed)
    trace.turn(replace(initial, metadata={"turn_id": "new-turn"}))
    results = trace.compare(driver)
    assert "economic_batching" in trace.decisions
    assert any(row.get("lookups", [0, 0])[1] for row in results if "lookups" in row)


def test_anthropic_four_slot_order_and_incomplete_frontier(driver):
    trace = Trace(context())
    first = _request()
    trace.turn(first); trace.turn(first)
    second = replace(_active_tool_request(_request(), suffix="turn-two"), messages=(
        first.messages[0], first.messages[1], replace(first.messages[2], prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("settled reply " * 900),), prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.USER, (TextPartIR("turn two " * 900),), prompt_region=PromptRegionIR.ACTIVE_INPUT),
        *_active_tool_request(_request(), suffix="turn-two").messages[3:]))
    trace.turn(second)
    extended = _extend_active_tool_request(second, suffix="turn-two-more")
    plan = trace.turn(extended)
    assert plan.frontier.decision == "slot_deferred"
    assert [p.label for p in plan.breakpoints] == ["stable", "anchor_submitted", "anchor_candidate", "frontier_submitted"]
    trace.turn(replace(extended, messages=(*extended.messages, LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("incomplete"),),
        prompt_region=PromptRegionIR.ACTIVE_HISTORY, state=MessageState.INCOMPLETE))))
    trace.compare(driver)


@pytest.mark.parametrize("seed", [9, 27, 71])
def test_anthropic_randomized_economic_trace(driver, seed):
    rng = random.Random(seed)
    trace = Trace(context(minimum_tokens=16, net_threshold_tokens=20, read_multiplier=.15, anchor_write_multiplier=1.7, frontier_write_multiplier=1.25))
    current = _request()
    for step in range(50):
        action = rng.randrange(7)
        if action == 0:
            current = _next_request(current)
        elif action == 1:
            current = _request()
        elif action == 2:
            current = _active_tool_request(_request(), suffix=str(step))
        elif action == 3:
            current = replace(current, messages=(*current.messages, LLMMessageIR(MessageRole.USER, (TextPartIR("x" * rng.randrange(1, 1000)),),
                prompt_region=PromptRegionIR.ACTIVE_HISTORY)))
        elif action == 4:
            current = replace(current, metadata={"turn_id": str(rng.randrange(3))})
        else:
            current = replace(current, messages=tuple(replace(m, message_id=m.message_id+"r") for m in current.messages))
        trace.turn(current, failure=rng.randrange(5)==0)
    trace.compare(driver)


def test_anthropic_scope_replacement_and_typed_refusals(driver):
    # Generate once to retain exact IDs, rather than matching separate fixtures.
    req = _request(); raw = AnthropicMessagesCodec().encode(req, context())
    facts = span_facts(req, raw)
    def prepare(ticket, now, scope="s", **extra):
        return {"action":"prepare","ticket":ticket,"now":now,"scope":scope,"turn":"t","spans":facts,
                "economics":{"minimum":1,"threshold":0,"anchor_write":1},**extra}
    steps = [prepare("a",1), {"action":"success","ticket":"a","now":2,"applied":[]},
             {"action":"admit","ticket":"a"}, prepare("b",3,refuse=True),
             {"action":"success","ticket":"a","now":4,"applied":["not-on-wire"]},
             {"action":"accept","ticket":"a","now":4,"applied":[facts[0]["message_id"]]},
             {"action":"success","ticket":"a","now":5,"applied":[]},
             prepare("c",6), {"action":"admit","ticket":"c"},
             prepare("other",7,scope="other"), prepare("reopened",8),
             {"action":"admit","ticket":"c"}, {"action":"admit","ticket":"reopened"},
             {"action":"retire","scope":"s","turn":"t"}, {"action":"success","ticket":"reopened","now":9,"applied":[]}]
    rows = execute(driver,steps,maximum=1,ttl_ms=20)
    assert rows[1]["settlement"] == "wrong_phase"
    assert rows[3]["failure"] == "fixture span refusal" and rows[3]["snapshot"] == rows[2]["snapshot"]
    assert rows[4]["settlement"] == "invalid_receipt" and rows[4]["snapshot"] == rows[3]["snapshot"]
    assert rows[5]["settlement"] == "accepted" and rows[6]["settlement"] == "stale"
    assert rows[10]["plan"]["sequence"] == 1 and rows[10]["plan"]["incarnation"] != rows[7]["plan"]["incarnation"]
    assert rows[11]["settlement"] == "stale" and rows[12]["settlement"] == "accepted"
    assert rows[13]["retired"] and rows[14]["settlement"] == "stale"


def test_anthropic_refused_prepare_preserves_prior_accounting_after_partial_lookup(driver):
    req = _active_tool_request(_request(), suffix="old")
    raw = AnthropicMessagesCodec().encode(req, context())
    facts = span_facts(req, raw)
    options = {"minimum": 1, "threshold": 0, "anchor_write": 1, "frontier_write": 1}
    initial = {"action": "prepare", "ticket": "a", "scope": "s", "now": 1, "spans": facts, "economics": options}
    a = next(f for f in facts if f["region"] == 3)
    f = next(f for f in reversed(facts) if f["region"] == 4)
    changed = [dict(x, message_id=x["message_id"]+"-renamed") if x["message_id"] == a["message_id"] else x for x in facts]
    steps = [initial, {"action": "admit", "ticket": "a"}, {"action": "success", "ticket": "a", "now": 2,
        "applied": [facts[0]["message_id"], a["message_id"], f["message_id"]]},
        {**initial, "ticket": "b", "now": 3, "spans": changed, "refuse_id": f["message_id"]},
        # A further invalid economic option must likewise not publish state.
        {**initial, "ticket": "c", "now": 3, "economics": {**options, "read": -1}},
        {**initial, "ticket": "d", "now": 4}]
    rows = execute(driver, steps)
    assert rows[2]["settlement"] == "accepted"
    # The candidate has already resolved the renamed anchor when the
    # frontier resolver refuses. The authoritative scope must not change.
    assert rows[3]["failure"] == "fixture span refusal" and rows[3]["snapshot"] == rows[2]["snapshot"]
    assert rows[3]["lookups"][:2] == [2, 1]
    assert rows[4]["failure"] == "invalid Anthropic economic policy" and rows[4]["snapshot"] == rows[3]["snapshot"]
    assert rows[5]["plan"]["sequence"] == rows[2]["snapshot"]["sequence"] + 1


def test_anthropic_ttl_retirement_and_unapplied_candidates(driver):
    trace = Trace(context(minimum_tokens=1, net_threshold_tokens=0, anchor_write_multiplier=1.0))
    req = _request()
    first, plan = trace.prepare(req); trace.admit(first)
    assert plan.anchor.candidate_message_id
    trace.success(first, omit=(plan.anchor.candidate_message_id,))
    next_plan = trace.turn(req)
    assert next_plan.anchor.projected_reprocessed_tokens > next_plan.anchor.reprocessed_delta_tokens
    trace.compare(driver)
    facts = span_facts(req, AnthropicMessagesCodec().encode(req, context()))
    first = {"action":"prepare","ticket":"a","scope":"a","turn":"t","now":1,"spans":facts}
    rows = execute(driver,[first, {"action":"admit","ticket":"a"}, {**first,"scope":"b","ticket":"b","now":22},
        {"action":"success","ticket":"a","now":23,"applied":[]}, {**first,"ticket":"c","now":24}], maximum=4,ttl_ms=20)
    assert rows[2]["scope_count"] == 1 and rows[3]["settlement"] == "stale"
    assert rows[4]["plan"]["sequence"] == 1 and rows[4]["plan"]["incarnation"] != rows[0]["plan"]["incarnation"]


def test_anthropic_unrepresentable_credit_refuses_without_advancing_sequence(driver):
    maximum = (1 << 64) - 1
    fact = {"message_id":"a","fingerprint":"a"*64,"tokens":maximum,"position":0,"region":3,
            "complete":True,"path":["messages",0,"content",0]}
    first = {"action":"prepare","ticket":"first","scope":"s","turn":"t","now":1,"spans":[fact]}
    rows = execute(driver,[first,{"action":"admit","ticket":"first"},{"action":"success","ticket":"first","now":2,"applied":[]},
        {**first,"ticket":"overflow","now":3}])
    assert rows[0]["plan"]["anchor"]["decision"] == "economic_batching"
    assert rows[2]["snapshot"]["anchor"]["accumulated_reprocessed_tokens"] == maximum
    assert rows[3]["failure"] == "Anthropic economic token extent"
    assert rows[3]["snapshot"] == rows[2]["snapshot"]


def test_physical_join_is_not_cache_acceptance(driver):
    req = _request()
    facts = span_facts(req, AnthropicMessagesCodec().encode(req, context()))
    first = {"action": "prepare", "ticket": "a", "scope": "s", "turn": "t", "now": 1,
             "spans": facts, "economics": {"minimum": 1, "threshold": 0, "read": .1,
                                          "anchor_write": 1., "frontier_write": 1.25}}
    applied = [facts[0]["message_id"], facts[2]["message_id"]]
    rows = execute(driver, [
        first, {"action": "admit", "ticket": "a"},
        {"action": "accept", "ticket": "a", "applied": applied, "now": 2},
        {"action": "join", "ticket": "a"}, {"action": "fail", "ticket": "a"},
        {**first, "ticket": "b", "now": 3}, {"action": "admit", "ticket": "b"},
        {"action": "join", "ticket": "b"},
        {"action": "accept", "ticket": "b", "applied": applied, "now": 4},
        {"action": "accept", "ticket": "b", "applied": applied, "now": 5},
    ])
    assert rows[2]["settlement"] == "wrong_phase"
    assert rows[3]["settlement"] == "accepted"
    assert rows[3]["snapshot"] == rows[1]["snapshot"] == rows[4]["snapshot"]
    assert rows[7]["snapshot"] == rows[6]["snapshot"]
    assert rows[8]["settlement"] == "accepted"
    assert rows[8]["snapshot"]["anchor"]["submitted_message_id"] == facts[2]["message_id"]
    assert rows[9]["settlement"] == "stale"


def test_joined_ticket_superseded_by_new_prepare_cannot_earn_credit(driver):
    req = _request()
    facts = span_facts(req, AnthropicMessagesCodec().encode(req, context()))
    first = {"action": "prepare", "ticket": "a", "scope": "s", "turn": "t", "now": 1,
             "spans": facts, "economics": {"minimum": 1, "threshold": 0, "anchor_write": 1.}}
    applied = [facts[0]["message_id"], facts[2]["message_id"]]
    rows = execute(driver, [
        first, {"action": "admit", "ticket": "a"}, {"action": "join", "ticket": "a"},
        {**first, "ticket": "b", "now": 2},
        {"action": "accept", "ticket": "a", "now": 3, "applied": applied},
        {"action": "fail", "ticket": "a"},
        {"action": "admit", "ticket": "b"}, {"action": "join", "ticket": "b"},
        {"action": "accept", "ticket": "b", "now": 4, "applied": applied},
    ])
    assert rows[4]["settlement"] == "stale" and rows[5]["settlement"] == "stale"
    assert rows[3]["snapshot"] == rows[4]["snapshot"] == rows[5]["snapshot"]
    assert rows[8]["snapshot"]["anchor"]["submitted_message_id"] == facts[2]["message_id"]
