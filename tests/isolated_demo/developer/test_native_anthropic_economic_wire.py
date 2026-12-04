"""Actual loaded Anthropic SO, native economic owner and HTTP upload parity."""
from dataclasses import asdict, replace
import json

import pytest

from pal.llm.ir import LLMUsageIR, WireShape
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
    for request in sequence:
        raw = codec.encode(request, ctx)
        plan = coordinator.plan(request, ctx, raw)
        encoded = coordinator.inject(raw, plan)
        expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
        receipts.append(receipt(raw, plan, encoded))
        coordinator.record_success(plan, LLMUsageIR(reported=True),
            applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
    mode = "anthropic-economic-gateway" if gateway else "anthropic-economic"
    metrics, seen = exchange(build, shape, steps, marker=mode)
    assert len(seen) == len(expected)
    for i, (raw, target) in enumerate(zip(seen, expected, strict=True)):
        assert json.loads(raw) == target, i
    for row, want in zip(metrics, receipts, strict=True):
        assert_receipt(row["anthropic"], want)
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
        facts.append({"id": span.message_id, "fingerprint": span.cache_prefix_fingerprint,
                      "path": list(span.cache_targets[-1]), "tokens": span.estimated_cache_prefix_tokens})
    return {"plan": {"sequence": plan.plan_sequence, "estimated_prefix_tokens": plan.estimated_prefix_tokens,
                     "anchor": asdict(plan.anchor), "frontier": asdict(plan.frontier), "points": points},
            "facts": facts, "applied": list(encoded.applied_cache_breakpoint_message_ids),
            "context": next((s.estimated_cache_prefix_tokens for s in reversed(raw.message_spans)
                             if s.estimated_cache_prefix_tokens), 0)}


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
    steps, expected, receipts = [], [], []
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
    steps, expected, receipts = [], [], []
    for index in range(5):
        tail = (text(Role.DEVELOPER, f"dynamic {index}", f"d{index}", region=Region.ACTIVE_DYNAMIC),)
        req = replace(_request(), messages=left + active + tail)
        raw = codec.encode(req, ctx)
        plan = co.plan(req, ctx, raw)
        encoded = co.inject(raw, plan)
        expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
        receipts.append(receipt(raw, plan, encoded))
        co.record_success(plan, LLMUsageIR(reported=True),
            applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
        step = entry("seal" if not index else "reuse", replace(req, messages=tail),
            segment=left if not index else None, left_stamp=stamp(1) if not index else None)
        if not index:
            step["active_leaves"] = [[message_to_payload(m) for m in active]]
        step["active_order"] = [0]
        steps.append(step)
    metrics, seen = exchange(build, shape, steps, marker="anthropic-economic")
    for body, target, row, want in zip(seen, expected, metrics, receipts, strict=True):
        assert json.loads(body) == target
        assert_receipt(row["anthropic"], want)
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
            if accepted:
                host.accept_stream(receipt.stream_id)
                co.record_success(plan, LLMUsageIR(reported=True),
                    applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
                with pytest.raises(NativeModelError):
                    host.accept_stream(receipt.stream_id)
            else:
                host.close_stream(receipt.stream_id)
        assert seen == expected
        assert host.shutdown()
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
