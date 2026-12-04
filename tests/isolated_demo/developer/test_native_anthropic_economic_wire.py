"""Actual loaded Anthropic SO, native economic owner and HTTP upload parity."""
from dataclasses import asdict, replace
import json

import pytest

from pal.llm.ir import LLMUsageIR, WireShape
from pal.llm.cache_diagnostics import describe_request, compare_requests
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.shapes.anthropic_messages import AnthropicMessagesCodec
from pal.shared.json_values import thaw_json
from tests.test_prompt_cache_policy import (
    _active_tool_request, _explicit_context, _extend_active_tool_request,
    _next_request, _request,
)
from tests.isolated_demo.developer.test_native_lr_projection import build, entry, exchange, stamp


@pytest.mark.parametrize("gateway", [False, True])
def test_economic_actual_upload_and_frozen_promotion(build, gateway):
    shape = WireShape.ANTHROPIC_MESSAGES
    ctx = _explicit_context(
        shape, "endpoint", "offline",
        provider_id="OpenRouter" if gateway else "Anthropic",
        base_url="https://openrouter.ai/api/v1" if gateway else "https://api.anthropic.com/v1",
        capabilities={"prompt_cache": {"mode": "explicit", "minimum_tokens": 1024}},
    )
    coordinator = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    codec = AnthropicMessagesCodec()
    initial = _request()
    active = _active_tool_request(initial)
    extended = _extend_active_tool_request(active, suffix="two")
    next_request = _next_request(initial)
    sequence = [initial, initial, active, extended, next_request, next_request]
    steps = [
        entry("full", initial),
        entry("seal", replace(initial, messages=initial.messages[2:]),
              segment=initial.messages[:2], left_stamp=stamp(1)),
        entry("reuse", replace(active, messages=active.messages[2:])),
        entry("reuse", replace(extended, messages=extended.messages[2:])),
        entry("extend", replace(next_request, messages=next_request.messages[4:]),
              segment=next_request.messages[2:4], left_stamp=stamp(2)),
        entry("reuse", replace(next_request, messages=next_request.messages[4:])),
    ]
    expected = []
    receipts = []
    descriptions = []
    for request in sequence:
        raw = codec.encode(request, ctx)
        plan = coordinator.plan(request, ctx, raw)
        encoded = coordinator.inject(raw, plan)
        expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
        receipts.append(receipt(raw, plan, encoded))
        descriptions.append(describe_request(request, raw, encoded))
        coordinator.record_success(plan, LLMUsageIR(reported=True),
            applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
    mode = "anthropic-economic-gateway" if gateway else "anthropic-economic"
    metrics, seen = exchange(build, shape, steps, marker=mode)
    assert len(seen) == len(expected)
    for i, (raw, target) in enumerate(zip(seen, expected, strict=True)):
        assert json.loads(raw) == target, i
    for row, want, description in zip(metrics, receipts, descriptions, strict=True):
        assert_receipt(row["anthropic"], want)
        assert_description(row["description"], description)
    assert all(row["admissions"] == 1 for row in metrics)
    assert all(row["chunked"] for row in metrics[1:])
    assert metrics[2]["reused"] > 6000


def receipt(raw, plan, encoded):
    points = [asdict(p) for p in plan.breakpoints]
    spans = {s.message_id: s for s in raw.message_spans}
    facts = []
    for point in points:
        point.pop("path")
        span = spans[point["message_id"]]
        path = span.cache_targets[-1]
        parent = raw.payload[path[0]][path[1]]
        facts.append({"id": span.message_id, "fingerprint": span.cache_prefix_fingerprint,
                      "path": list(path), "tokens": span.estimated_cache_prefix_tokens,
                      "parent": parent.get("type", parent.get("role", "unknown"))})
    return {"plan": {"sequence": plan.plan_sequence, "estimated_prefix_tokens": plan.estimated_prefix_tokens,
                     "anchor": asdict(plan.anchor), "frontier": asdict(plan.frontier), "points": points},
            "facts": facts, "applied": list(encoded.applied_cache_breakpoint_message_ids),
            "context": next((s.estimated_cache_prefix_tokens for s in reversed(raw.message_spans)
                             if s.estimated_cache_prefix_tokens), 0)}


def assert_description(actual, want):
    assert actual["components"] == want["components"]
    assert actual["parameters_hash"] == want["parameters_hash"]
    assert [tuple(unit) for unit in actual["_items"]] == [tuple(unit) for unit in want["_items"]]


def assert_receipt(actual, want):
    assert actual["lookups"][0] <= 2
    assert actual["lookups"][1] <= 2
    assert actual["lookups"][2] == 3
    actual = {key: value for key, value in actual.items() if key != "lookups"}
    actual["plan"].pop("incarnation")
    assert actual == want


@pytest.mark.parametrize("gateway", [False, True])
def test_economic_aux_failure_prepared_close_and_same_scope(build, gateway):
    shape = WireShape.ANTHROPIC_MESSAGES
    ctx = _explicit_context(shape, "endpoint", "offline",
        provider_id="OpenRouter" if gateway else "Anthropic",
        base_url="https://openrouter.ai/api/v1" if gateway else "https://api.anthropic.com/v1",
        capabilities={"prompt_cache": {"mode": "explicit", "minimum_tokens": 1024}})
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    codec = AnthropicMessagesCodec()
    base = _request()
    active = _active_tool_request(base)
    frozen = base.messages[:2]
    mode = "anthropic-economic-gateway" if gateway else "anthropic-economic"
    steps, expected, receipts = [], [], []
    # A prepare advances sequence but must not earn success credit; count
    # reads the raw projection without replacing the generation owner.
    for action, req in [
        ("discard", base), ("fail", base), ("count", base), ("success", base),
        ("success", base), ("count", active), ("success", active), ("success", active),
    ]:
        step = (entry("seal", replace(req, messages=req.messages[2:]), segment=frozen, left_stamp=stamp(1))
                if not steps else entry("count" if action == "count" else "reuse", replace(req, messages=req.messages[2:])))
        raw = codec.encode(req, ctx)
        if action == "count":
            payload = thaw_json(raw.payload)
            payload.pop("max_tokens")
            payload.pop("temperature", None)
            # First count and later count have different bytes.
            expected.append(payload)
            receipts.append(None)
        else:
            plan = co.plan(req, ctx, raw)
            encoded = co.inject(raw, plan)
            receipts.append(receipt(raw, plan, encoded))
            if action == "discard":
                step["discard_prepared"] = True
            else:
                expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
                if action == "fail":
                    step["fail_join"] = True
                else:
                    co.record_success(plan, LLMUsageIR(reported=True),
                        applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
        steps.append(step)
    metrics, seen = exchange(build, shape, steps, marker=mode, fail_at=(0,))
    assert [json.loads(body) for body in seen] == expected
    assert metrics[0]["admissions"] == 0
    for row, want in zip(metrics, receipts, strict=True):
        if want is not None:
            assert_receipt(row["anthropic"], want)
    assert metrics[3]["reused"] > 6000
    assert metrics[6]["reused"] > 6000


@pytest.mark.parametrize("gateway", [False, True])
def test_economic_raw_replay_control_across_every_legal_cut(build, gateway):
    from pal.llm.ir import LLMMessageIR, MessageRole as Role, PromptRegionIR as Region, ReplayEnvelope, TextPartIR
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
    from tests.isolated_demo.developer.test_native_lr_projection import text
    from tests.isolated_demo.developer.test_native_tool_model_service import tool_request

    shape = WireShape.ANTHROPIC_MESSAGES
    ctx = _explicit_context(shape, "endpoint", "offline",
        provider_id="OpenRouter" if gateway else "Anthropic",
        base_url="https://openrouter.ai/api/v1" if gateway else "https://api.anthropic.com/v1",
        capabilities={"prompt_cache": {"mode": "explicit", "minimum_tokens": 1024}})
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    codec = AnthropicMessagesCodec()
    replay_text = 'raw replay 中文 " \\ \n' * 300
    replay = LLMMessageIR(Role.ASSISTANT, (TextPartIR(replay_text),), message_id="replay",
        prompt_region=Region.ACTIVE_HISTORY, replay=ReplayEnvelope(shape, "endpoint", "offline",
            {"content": [{"type": "text", "text": replay_text, "cache_control": {"type": "ephemeral"}}]}))
    head = (text(Role.SYSTEM, "system 中文 " * 600, "s0", region=Region.STABLE_SYSTEM),
            text(Role.DEVELOPER, "second head " * 100, "s1", region=Region.STABLE_SYSTEM),
            text(Role.USER, "old " * 1000, "u0", region=Region.SETTLED_HISTORY),
            text(Role.USER, "active " * 1000, "u1", region=Region.ACTIVE_INPUT))
    calls = LLMMessageIR(Role.ASSISTANT, (ToolCallIR("a", "lookup", {"a": 1}), ToolCallIR("b", "lookup", {})),
                         message_id="calls", prompt_region=Region.ACTIVE_HISTORY)
    results = (LLMMessageIR(Role.TOOL, (ToolResultIR("a", "lookup", "result A " * 300),),
                            message_id="ra", prompt_region=Region.ACTIVE_HISTORY),
               LLMMessageIR(Role.TOOL, (ToolResultIR("b", "lookup", "result B " * 300),),
                            message_id="rb", prompt_region=Region.ACTIVE_HISTORY))
    messages = (*head, calls, *results, replay,
                text(Role.DEVELOPER, "dynamic tail", "dynamic", region=Region.ACTIVE_DYNAMIC))
    steps, expected, receipts, descriptions = [], [], [], []
    # The open tool-call group is intentionally never sealed as L.
    for cut in (1, 2, 3, 4, 7, 8, 9):
        req = replace(tool_request(), messages=messages, logical_scope_id=f"cut:{cut}",
                      request_instructions='root guidance 中文 \n')
        for action in ("full", "seal", "reuse"):
            raw = codec.encode(req, ctx)
            plan = co.plan(req, ctx, raw)
            encoded = co.inject(raw, plan)
            expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
            receipts.append(receipt(raw, plan, encoded))
            descriptions.append(describe_request(req, raw, encoded))
            co.record_success(plan, LLMUsageIR(reported=True),
                applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
            step = entry(action, req if action == "full" else replace(req, messages=messages[cut:]),
                         segment=messages[:cut] if action == "seal" else None,
                         left_stamp=stamp(cut, cut) if action == "seal" else None)
            steps.append(step)
    metrics, seen = exchange(build, shape, steps,
        marker="anthropic-economic-gateway" if gateway else "anthropic-economic")
    assert len(seen) == len(expected)
    for i, (body, target, row, want) in enumerate(zip(seen, expected, metrics, receipts, strict=True)):
        assert json.loads(body) == target, i
        assert_receipt(row["anthropic"], want)
        assert_description(row["description"], descriptions[i])
        assert row["description"]["comparison"] == compare_requests(descriptions[i-1] if i else None, descriptions[i])
    # Must actually cover replacement of a raw replay control with a TTL.
    assert any(b.get("cache_control", {}).get("ttl") == "5m" for r in expected
               for m in r["messages"] for b in m["content"]
               if isinstance(b, dict) and b.get("text") == replay_text)


def test_economic_large_frozen_wire_reuses_marked_sites_and_active_pins(build):
    from pal.llm.ir import MessageRole as Role, PromptRegionIR as Region
    from pal.llm.serde import message_to_payload
    from tests.isolated_demo.developer.test_native_lr_projection import text
    shape = WireShape.ANTHROPIC_MESSAGES
    ctx = _explicit_context(shape, "endpoint", "offline", provider_id="Anthropic",
        base_url="https://api.anthropic.com/v1", capabilities={"prompt_cache": {"mode": "explicit"}})
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    codec = AnthropicMessagesCodec()
    left = (text(Role.SYSTEM, "stable 中文 " * 3000, "system", region=Region.STABLE_SYSTEM),
            text(Role.USER, "frozen history " * 90_000, "old", region=Region.SETTLED_HISTORY),
            text(Role.ASSISTANT, "old answer", "reply", region=Region.SETTLED_HISTORY))
    active = (text(Role.USER, "active history " * 30_000, "active", region=Region.ACTIVE_INPUT),)
    steps, expected, receipts, descriptions = [], [], [], []
    for index in range(5):
        tail = (text(Role.DEVELOPER, f"dynamic {index}", f"d{index}", region=Region.ACTIVE_DYNAMIC),)
        req = replace(_request(), messages=left + active + tail)
        raw = codec.encode(req, ctx)
        plan = co.plan(req, ctx, raw)
        encoded = co.inject(raw, plan)
        expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
        receipts.append(receipt(raw, plan, encoded))
        descriptions.append(describe_request(req, raw, encoded))
        co.record_success(plan, LLMUsageIR(reported=True),
            applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
        step = entry("seal" if not index else "reuse", replace(req, messages=tail),
            segment=left if not index else None, left_stamp=stamp(1) if not index else None)
        if not index:
            step["active_leaves"] = [[message_to_payload(m) for m in active]]
        step["active_order"] = [0]
        steps.append(step)
    metrics, seen = exchange(build, shape, steps, marker="anthropic-economic")
    for body, target, row, want, description in zip(seen, expected, metrics, receipts, descriptions, strict=True):
        assert json.loads(body) == target
        assert_receipt(row["anthropic"], want)
        assert_description(row["description"], description)
    for row in metrics[1:]:
        assert row["reused"] > 1_700_000
        assert row["sealed"] < 4096
    print("Anthropic economic warm local prepare:", [r["prepare_cpu_ns"] for r in metrics[1:]],
          "new bytes:", [r["sealed"] for r in metrics[1:]])


def test_economic_overlapping_streams_current_receipt_only(build):
    shape = WireShape.ANTHROPIC_MESSAGES
    ctx = _explicit_context(shape, "endpoint", "offline", provider_id="Anthropic",
        base_url="https://api.anthropic.com/v1", capabilities={"prompt_cache": {"mode": "explicit"}})
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    codec = AnthropicMessagesCodec()
    req = _active_tool_request(_request())
    frozen = req.messages[:2]
    steps, expected, receipts = [], [], []
    for index in range(4):
        raw = codec.encode(req, ctx)
        plan = co.plan(req, ctx, raw)
        encoded = co.inject(raw, plan)
        expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body), "stream": True})
        receipts.append(receipt(raw, plan, encoded))
        if index:
            co.record_success(plan, LLMUsageIR(reported=True),
                applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
        steps.append(entry("seal" if not index else "reuse", replace(req, messages=req.messages[2:]),
                    segment=frozen if not index else None, left_stamp=stamp(1) if not index else None,
                    streaming=True, defer=not index))
    metrics, seen = exchange(build, shape, steps, marker="anthropic-economic", real_sse=True)
    assert [json.loads(body) for body in seen] == expected
    for row, want in zip(metrics, receipts, strict=True):
        assert_receipt(row["anthropic"], want)


def test_economic_typed_scope_keeps_artifact_turn_and_frontier_epoch_distinct(build):
    shape = WireShape.ANTHROPIC_MESSAGES
    ctx = _explicit_context(shape, "endpoint", "offline", provider_id="Anthropic",
        base_url="https://api.anthropic.com/v1", capabilities={"prompt_cache": {"mode": "explicit"}})
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    codec = AnthropicMessagesCodec()
    base = _active_tool_request(_request())
    steps, expected, receipts = [], [], []
    for metadata in ({"turn_id": "a"}, {"turn_id": "a"}, {"artifact_turn_id": "a"},
                     {"turn_id": "b"}, {"turn_id": "b"}, {"turn_id": "a"}, {"artifact_turn_id": "a"}):
        req = replace(base, metadata=metadata)
        raw = codec.encode(req, ctx)
        plan = co.plan(req, ctx, raw)
        encoded = co.inject(raw, plan)
        receipts.append(receipt(raw, plan, encoded))
        expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
        co.record_success(plan, LLMUsageIR(reported=True),
            applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
        # Production will pass these two typed fields at admission. No
        # Python request metadata enters the native IR value.
        step = entry("full", base)
        step["cache_turn"] = metadata.get("turn_id", metadata.get("artifact_turn_id", ""))
        step["frontier_turn"] = metadata.get("turn_id", "")
        steps.append(step)
    metrics, seen = exchange(build, shape, steps, marker="anthropic-economic")
    assert [json.loads(body) for body in seen] == expected
    for row, want in zip(metrics, receipts, strict=True):
        assert_receipt(row["anthropic"], want)


def test_economic_joined_response_must_be_accepted_before_credit(build):
    shape = WireShape.ANTHROPIC_MESSAGES
    ctx = _explicit_context(shape, "endpoint", "offline", provider_id="Anthropic",
        base_url="https://api.anthropic.com/v1", capabilities={"prompt_cache": {"mode": "explicit"}})
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    codec = AnthropicMessagesCodec()
    req = _active_tool_request(_request())
    steps, expected, receipts = [], [], []
    for index in range(5):
        raw = codec.encode(req, ctx)
        plan = co.plan(req, ctx, raw)
        encoded = co.inject(raw, plan)
        expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body), "stream": True})
        receipts.append(receipt(raw, plan, encoded))
        if index >= 2:
            co.record_success(plan, LLMUsageIR(reported=True),
                applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
        steps.append(entry("full", req, streaming=True))
        if index == 0:
            steps[-1].update(reject_response=True, early_accept_refused=True)
        elif index == 1:
            steps[-1]["cancel_joined"] = True
    metrics, seen = exchange(build, shape, steps, marker="anthropic-economic", real_sse=True)
    assert [json.loads(body) for body in seen] == expected
    for row, want in zip(metrics, receipts, strict=True):
        assert_receipt(row["anthropic"], want)


from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("poll", [False, True])
@pytest.mark.parametrize("retained", [False, True])
def test_live_host_joins_and_accepts_exact_generation_scope(native_module, poll, retained, monkeypatch):
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    import select
    import threading
    from pal.llm.native_model_service import (
        NativeBudgetLimits, NativeComplete, NativeEndpointConfig, NativeFailure, NativeGenerationCacheScope,
        NativeModelError, NativeModelHost,
    )
    from tests.isolated_demo.developer.test_native_lr_projection import response

    if not getattr(native_module, "MODEL_ANTHROPIC_ACCEPTANCE_ENABLED", False):
        pytest.skip("native Anthropic acceptance contract required")
    shape = WireShape.ANTHROPIC_MESSAGES
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            data = json.dumps(response(shape)).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    active_receipt = None
    try:
        config = NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
            shape.value, "economic-acceptance", direct=True,
            options={"anthropic_cache_policy": {"gateway": False, "minimum": 1024, "threshold": 0,
                "read": .1, "anchor_write": 2., "frontier_write": 1.25}})
        host.mount(config)
        ctx = _explicit_context(shape, "endpoint", "offline", provider_id="Anthropic",
            base_url="https://api.anthropic.com/v1", capabilities={"prompt_cache": {"mode": "explicit"}})
        codec = AnthropicMessagesCodec()
        co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
        base = _active_tool_request(_request())
        options = {}
        if retained:
            limits = NativeBudgetLimits(32768, 0, 128, 0, 0, 0, False, False, False)
            measured = host.measure_budget("endpoint", "", "", base, limits=limits, retain_generate=True)
            assert measured.generation_input.source() is base
            options = {"generation_input": measured.generation_input, "config": config}
            monkeypatch.setattr(host, "_request", lambda *_: pytest.fail("retained scope re-encoded prompt"))
        expected = []
        for index, (turn, frontier, accepted) in enumerate([
            ("a", "a", False), ("a", "a", True), ("b", "b", True),
            ("a", "a", True), ("a", "", True),
        ]):
            metadata = {"turn_id": turn} if frontier else {"artifact_turn_id": turn}
            req = replace(base, metadata=metadata)
            raw = codec.encode(req, ctx)
            plan = co.plan(req, ctx, raw)
            encoded = co.inject(raw, plan)
            expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
            receipt = host.generate("endpoint", base, f"response-{index}", stream=False, timeout_ms=3000,
                poll=poll, cache_scope=NativeGenerationCacheScope(turn, frontier), **options)
            active_receipt = receipt
            economic = receipt.anthropic
            assert economic is not None and receipt.markers is None and receipt.wire_description is not None
            assert economic.logical_scope == req.logical_scope_id and economic.turn == turn
            assert economic.sequence == plan.plan_sequence
            for actual, portable in ((economic.anchor, plan.anchor), (economic.frontier, plan.frontier)):
                assert actual.track.name.lower() == portable.name
                assert actual.ttl.wire == portable.ttl and actual.decision.name.lower() == portable.decision
                assert (actual.epoch[0] + ":" + actual.epoch[1] if actual.epoch else "") == portable.epoch_key
                for span, identity, fingerprint, tokens in (
                    (actual.submitted, portable.submitted_message_id, portable.submitted_fingerprint, portable.submitted_prefix_tokens),
                    (actual.target, portable.target_message_id, portable.target_fingerprint, portable.target_prefix_tokens),
                ):
                    assert ((span.message_id, span.fingerprint, span.prefix_tokens) if span else ("", "", 0)) == (identity, fingerprint, tokens)
                assert (actual.target.message_id if actual.candidate else "") == portable.candidate_message_id
                assert (actual.base, actual.delta, actual.projected, actual.net) == (
                    portable.planning_base_tokens, portable.reprocessed_delta_tokens, portable.projected_reprocessed_tokens,
                    portable.estimated_net_tokens)
            assert economic.estimated_prefix_tokens == plan.estimated_prefix_tokens
            assert economic.applied == encoded.applied_cache_breakpoint_message_ids
            want = describe_request(req, raw, encoded)
            assert_description(receipt.wire_description.to_portable(), want)
            assert economic.applied_paths() == want["applied_marker_paths"]
            assert [(p.label.name.lower(), p.ttl.wire, p.span.message_id, p.span.prefix_tokens) for p in economic.points] == [
                (p.label, p.ttl, p.message_id, p.prefix_tokens) for p in plan.breakpoints]
            if index == 0:
                with pytest.raises(NativeModelError):
                    host.accept_stream(receipt.stream_id)  # before physical join
                assert not seen
            for _ in range(100):
                if poll:
                    ticket = host.begin_poll(receipt.stream_id)
                    assert select.select([receipt.poll_fd], [], [], 3)[0]
                    item, error = host.take_poll(receipt.stream_id, ticket)
                    assert error is None
                else:
                    item = host.next(receipt.stream_id)
                assert not isinstance(item, NativeFailure)
                if isinstance(item, NativeComplete):
                    break
            else:
                pytest.fail("native stream did not physically join")
            if poll:
                host.close_poll(receipt.stream_id)
                active_receipt = replace(receipt, poll_fd=None)
            if accepted:
                host.accept_stream(receipt.stream_id)
                co.record_success(plan, LLMUsageIR(reported=True),
                    applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
                with pytest.raises(NativeModelError):
                    host.accept_stream(receipt.stream_id)
            else:
                host.close_stream(receipt.stream_id)
            active_receipt = None
        assert seen == expected
        assert host.shutdown()
    finally:
        if active_receipt is not None:
            if active_receipt.poll_fd is not None:
                host.close_poll(active_receipt.stream_id)
            host.close_stream(active_receipt.stream_id)
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("first_dynamic", [False, True])
def test_economic_diagnostic_last_cacheable_target_survives_frozen_reasoning_seam(build, first_dynamic):
    from pal.llm.ir import LLMMessageIR, MessageRole as Role, PromptRegionIR as Region, ReplayEnvelope, TextPartIR, ReasoningPartIR
    from pal.llm.serde import message_to_payload
    from tests.isolated_demo.developer.test_native_lr_projection import text
    shape = WireShape.ANTHROPIC_MESSAGES
    ctx = _explicit_context(shape, "endpoint", "offline", provider_id="Anthropic",
        base_url="https://api.anthropic.com/v1", capabilities={"prompt_cache": {"mode": "explicit"}})
    codec = AnthropicMessagesCodec()
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    def replay(identity, parts, blocks, region):
        return LLMMessageIR(Role.ASSISTANT, parts, message_id=identity, prompt_region=region,
                           replay=ReplayEnvelope(shape, "endpoint", "offline", {"content": blocks}))
    # Non-cacheable blocks after a text target can span several immutable
    # active leaves. A later region claims the earlier target only.
    stable = text(Role.SYSTEM, "stable " * 1000, "s", region=Region.STABLE_SYSTEM)
    user = text(Role.USER, "question " * 1000, "u", region=Region.ACTIVE_INPUT)
    a = replay("a", (TextPartIR("old answer"), ReasoningPartIR("thought-a")),
        [{"type": "text", "text": "old answer"}, {"type": "thinking", "thinking": "thought-a", "signature": "sig"}],
        Region.ACTIVE_DYNAMIC if first_dynamic else Region.ACTIVE_HISTORY)
    b = replay("b", (ReasoningPartIR("thought-b"),),
        [{"type": "thinking", "thinking": "thought-b", "signature": "sig"}], Region.ACTIVE_HISTORY if first_dynamic else Region.ACTIVE_DYNAMIC)
    c = replay("c", (ReasoningPartIR("thought-c"),),
        [{"type": "thinking", "thinking": "thought-c", "signature": "sig"}], Region.ACTIVE_HISTORY)
    d = replay("d", (TextPartIR("new text"), ReasoningPartIR("thought-d")),
        [{"type": "text", "text": "new text"}, {"type": "thinking", "thinking": "thought-d", "signature": "sig"}],
        Region.ACTIVE_DYNAMIC)
    tail = text(Role.USER, "new question", "tail", region=Region.ACTIVE_INPUT)
    sequence = [(a, b), (a, b, c), (a, b, c, d), (a, b, c, d, tail)]
    steps, expected, descriptions = [], [], []
    for index, active in enumerate(sequence):
        req = replace(_request(), messages=(stable, user, *active))
        raw = codec.encode(req, ctx)
        plan = co.plan(req, ctx, raw)
        marked = co.inject(raw, plan)
        expected.append({**thaw_json(marked.payload), **thaw_json(marked.extra_body)})
        descriptions.append(describe_request(req, raw, marked))
        co.record_success(plan, LLMUsageIR(reported=True), applied_cache_breakpoint_message_ids=marked.applied_cache_breakpoint_message_ids)
        step = entry("seal" if index == 0 else "reuse", replace(req, messages=active[-1:]),
                     segment=(stable, user) if index == 0 else None, left_stamp=stamp(1) if index == 0 else None)
        additions = active[:-1] if not index else active[-2:-1]
        step["active_leaves"] = [[message_to_payload(m)] for m in additions]
        step["active_order"] = list(range(len(active)-1))
        steps.append(step)
    metrics, seen = exchange(build, shape, steps, marker="anthropic-economic")
    assert [json.loads(body) for body in seen] == expected
    for i, (row, want) in enumerate(zip(metrics, descriptions, strict=True)):
        assert_description(row["description"], want)
        assert row["description"]["comparison"] == compare_requests(descriptions[i-1] if i else None, want)
    assert any(unit[0] == "unknown" for unit in descriptions[0]["_items"])


@pytest.mark.parametrize("guidance", ["", "root guidance 中文"])
def test_economic_diagnostics_scope_and_effort_rows(build, guidance):
    from pal.llm.ir import LLMMessageIR, MessageRole as Role, PromptRegionIR as Region, TextPartIR, InstructionScopeIR, ThinkingLevel
    from tests.isolated_demo.developer.test_native_lr_projection import text
    shape = WireShape.ANTHROPIC_MESSAGES
    model = "claude-opus-5-5"
    ctx = _explicit_context(shape, "endpoint", model, provider_id="Anthropic",
        base_url="https://api.anthropic.com", capabilities={"prompt_cache": {"mode": "explicit"}})
    codec = AnthropicMessagesCodec()
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    messages = (
        text(Role.SYSTEM, "stable " * 1000, "s", region=Region.STABLE_SYSTEM),
        text(Role.USER, "question " * 1000, "u", region=Region.ACTIVE_INPUT),
        LLMMessageIR(Role.DEVELOPER, (TextPartIR("one-turn"),), message_id="once",
                     prompt_region=Region.ACTIVE_DYNAMIC, instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE),
        text(Role.ASSISTANT, "reply", "a", region=Region.ACTIVE_HISTORY),
        LLMMessageIR(Role.USER, (TextPartIR("follow-up"),), message_id="effort", prompt_region=Region.ACTIVE_INPUT,
                     metadata={"pal_effort_update": {"endpoint_id": "endpoint", "model_id": model,
                                                   "wire_shape": shape.value, "effort": "high"}}),
        text(Role.DEVELOPER, "dynamic", "d", region=Region.ACTIVE_DYNAMIC),
    )
    req = replace(_request(), messages=messages, request_instructions=guidance,
                  policy=replace(_request().policy, thinking_level=ThinkingLevel.HIGH))
    steps, expected, descriptions = [], [], []
    for cut in range(len(messages)):
        raw = codec.encode(req, ctx)
        plan = co.plan(req, ctx, raw)
        marked = co.inject(raw, plan)
        expected.append({**thaw_json(marked.payload), **thaw_json(marked.extra_body)})
        descriptions.append(describe_request(req, raw, marked))
        co.record_success(plan, LLMUsageIR(reported=True), applied_cache_breakpoint_message_ids=marked.applied_cache_breakpoint_message_ids)
        step = entry("full" if cut == 0 else "seal", replace(req, messages=messages[cut:]),
                     segment=messages[:cut] if cut else None, left_stamp=stamp(cut, cut) if cut else None)
        steps.append(step)
    metrics, seen = exchange(build, shape, steps, marker="anthropic-economic-scoped")
    assert [json.loads(body) for body in seen] == expected
    for i, (row, want) in enumerate(zip(metrics, descriptions, strict=True)):
        assert_description(row["description"], want)
        assert row["description"]["comparison"] == compare_requests(descriptions[i-1] if i else None, want)


def test_economic_diagnostic_root_changes_do_not_reseal_upload_prefix(build):
    from pal.llm.ir import MessageRole as Role, PromptRegionIR as Region, ThinkingLevel
    from pal.shared.tool_protocol import ToolDefinitionIR
    from tests.isolated_demo.developer.test_native_lr_projection import text
    shape = WireShape.ANTHROPIC_MESSAGES
    ctx = _explicit_context(shape, "endpoint", "offline", provider_id="Anthropic",
        base_url="https://api.anthropic.com/v1", capabilities={"prompt_cache": {"mode": "explicit"}})
    codec = AnthropicMessagesCodec()
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    left = (text(Role.SYSTEM, "stable " * 1000, "stable", region=Region.STABLE_SYSTEM), *(
        text(Role.USER if i % 2 == 0 else Role.ASSISTANT, f"row {i} " + "frozen text " * 120, f"m{i}",
             region=Region.SETTLED_HISTORY) for i in range(512)))
    tool = ToolDefinitionIR("lookup", "float formatting", {"type": "object", "properties": {
        "x": {"type": "number", "minimum": -0.0, "maximum": 1e20, "default": 1e-6}}})
    steps, descriptions, expected = [], [], []
    for i, guidance in enumerate(("", "", "root guidance", "root guidance", "", "")):
        tail = (text(Role.USER, "active " * 1000, "active", region=Region.ACTIVE_INPUT),
                text(Role.DEVELOPER, f"reminder {i}", f"d{i}", region=Region.ACTIVE_DYNAMIC))
        policy = replace(_request().policy, thinking_level=ThinkingLevel.HIGH if i >= 4 else None)
        req = replace(_request(), messages=left+tail, tools=(tool,), policy=policy, request_instructions=guidance)
        raw = codec.encode(req, ctx)
        plan = co.plan(req, ctx, raw)
        marked = co.inject(raw, plan)
        expected.append({**thaw_json(marked.payload), **thaw_json(marked.extra_body)})
        descriptions.append(describe_request(req, raw, marked))
        co.record_success(plan, LLMUsageIR(reported=True), applied_cache_breakpoint_message_ids=marked.applied_cache_breakpoint_message_ids)
        steps.append(entry("seal" if i == 0 else "reuse", replace(req, messages=tail),
                           segment=left if i == 0 else None, left_stamp=stamp(1) if i == 0 else None))
    metrics, seen = exchange(build, shape, steps, marker="anthropic-economic")
    assert [json.loads(body) for body in seen] == expected
    for i, (row, want) in enumerate(zip(metrics, descriptions, strict=True)):
        assert_description(row["description"], want)
        assert row["description"]["comparison"] == compare_requests(descriptions[i-1] if i else None, want)
        if i:
            assert row["reused"] > 700_000
            assert row["sealed"] < 12000
    for i in (1, 3, 5):
        assert metrics[i]["description"]["shared"] >= 1024
        assert metrics[i]["description"]["compared"] < 16


@pytest.mark.parametrize("head", ["system", "empty-system", "none"])
def test_economic_diagnostics_fallback_row_and_root_only(build, head):
    from pal.llm.ir import MessageRole as Role, PromptRegionIR as Region
    from tests.isolated_demo.developer.test_native_lr_projection import text
    shape = WireShape.ANTHROPIC_MESSAGES
    ctx = _explicit_context(shape, "endpoint", "offline", provider_id="Anthropic",
        base_url="https://api.anthropic.com/v1", capabilities={"prompt_cache": {"mode": "explicit"}})
    codec = AnthropicMessagesCodec()
    co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
    prefix = () if head == "none" else (text(Role.SYSTEM, "stable " * 1000 if head == "system" else "",
                                            "head", region=Region.STABLE_SYSTEM),)
    steps, descriptions, expected = [], [], []
    for i, guide in enumerate(("", "root only", "root only")):
        req = replace(_request(), messages=prefix, request_instructions=guide)
        raw = codec.encode(req, ctx)
        plan = co.plan(req, ctx, raw)
        marked = co.inject(raw, plan)
        descriptions.append(describe_request(req, raw, marked))
        expected.append({**thaw_json(marked.payload), **thaw_json(marked.extra_body)})
        co.record_success(plan, LLMUsageIR(reported=True), applied_cache_breakpoint_message_ids=marked.applied_cache_breakpoint_message_ids)
        step = entry("full", req) if not prefix else entry("seal" if not i else "reuse", replace(req, messages=()),
            segment=prefix if not i else None, left_stamp=stamp(1) if not i else None)
        steps.append(step)
    metrics, seen = exchange(build, shape, steps, marker="anthropic-economic")
    assert [json.loads(body) for body in seen] == expected
    for i, (row, want) in enumerate(zip(metrics, descriptions, strict=True)):
        assert_description(row["description"], want)
        assert row["description"]["comparison"] == compare_requests(descriptions[i-1] if i else None, want)


def test_economic_typed_receipt_rejects_malformed_scope_and_paths():
    from pal.llm.native_anthropic_evidence import NativeAnthropicEvidence
    from pal.llm.transport_contracts import LLMTransportError
    span = ("s", "a" * 64, 100, 0, (0, 0, None), 1, True, 1)
    anchor = (0, 0, 0, None, None, None, False, 0, 0, 0, 0.)
    frontier = (1, 1, 0, None, None, None, False, 0, 0, 0, 0.)
    point = (0, 0, span)
    good = ("scope", "turn", 1, 1, anchor, frontier, (point,), 100, 100, ("s",), (0, 0, 3))
    assert NativeAnthropicEvidence.read(good).applied_paths() == [
        {"path": ["system", 0, "cache_control"], "message_id": "s", "parent_item_type": "text"}]
    def field(index, value):
        return (*good[:index], value, *good[index+1:])
    unapplied = (*span[:4], None, *span[5:7], 0)
    unavailable = field(6, ((1, 0, unapplied),))
    unavailable = (*unavailable[:9], (), *unavailable[10:])
    assert NativeAnthropicEvidence.read(unavailable).applied_paths() == []

    for bad in (field(2, 0), field(4, frontier), field(6, (point, point)), field(9, ("other",)),
                field(6, ((0, 0, (*span[:4], (0, 0, 4), *span[5:])),)), field(10, (False, 0, 3))):
        with pytest.raises(LLMTransportError, match="invalid native Anthropic economic evidence"):
            NativeAnthropicEvidence.read(bad)


def test_economic_observation_and_settlement_reject_malformed_clock_credit_and_ticket():
    from pal.llm.native_anthropic_evidence import NativeAnthropicEvidence, NativeAnthropicSettlement
    from pal.llm.transport_contracts import LLMTransportError
    empty = (False, 0, 0, 0, 0, 0)
    committed = (True, 100, 0, 1000, 1, 1)
    pending = (0, 0, 0, None, None, None, False, 0, 0, 0, 0.)
    frontier = (1, 1, 0, None, None, None, False, 0, 0, 0, 0.)
    base = ("scope", "turn", 1, 1, pending, frontier, (), 100, 100, (), (0, 0, 3))
    ledger = (1001, 0, empty, empty)
    opened = NativeAnthropicEvidence.read((*base, ledger))
    assert opened.observation is not None and opened.observation.last_success == 0
    receipt = ("scope", "turn", 1, 1, 0, (1001, 1, committed, empty))
    accepted = NativeAnthropicSettlement.read(receipt)
    assert accepted.matches(opened) and accepted.observation.anchor.submitted_prefix_tokens == 100
    offered = NativeAnthropicSettlement.read((*receipt, True, 42))
    assert offered.keepalive_available and offered.keepalive_token == 42
    for malformed in ((*receipt, True, 0), (*receipt, False, 42), (*receipt, True, -1),
                      ("scope", "turn", 1, 1, 1, None, True, 42)):
        with pytest.raises(LLMTransportError, match="settlement evidence"):
            NativeAnthropicSettlement.read(malformed)
    assert NativeAnthropicSettlement.read(("scope", "turn", 1, 1, 1, None)).matches(opened)
    assert not NativeAnthropicSettlement.read(("scope", "turn", 2, 1, 1, None)).matches(opened)
    for wrong in ((1001, 1, empty, empty), (1001, 0, committed, empty),
                  (1001, 0, (False, 1, 0, 0, 0, 0), empty)):
        with pytest.raises(LLMTransportError, match="economic evidence"):
            NativeAnthropicEvidence.read((*base, wrong))
    for wrong in ((*receipt[:4], 1, receipt[5]), (*receipt[:4], 0, None),
                  (*receipt[:5], (999, 1, committed, empty)),
                  (*receipt[:5], (1001, 0, committed, empty)),
                  (*receipt[:5], (1001, 1, (True, 100, 0, 1000, 2, 1), empty))):
        with pytest.raises(LLMTransportError, match="settlement evidence"):
            NativeAnthropicSettlement.read(wrong)
