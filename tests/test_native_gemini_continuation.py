"""Native model-policy lineage and exact same-endpoint stale-parent replay."""
from __future__ import annotations

from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, PromptRegionIR, TextPartIR, WireShape
from pal.llm.native_model_service import NativeActivity, NativeComplete, NativeEndpointConfig, NativeFailure, NativeModelHost
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext
from pal.shared.json_values import thaw_json
from pal.shared.tool_protocol import ToolDefinitionIR
from tests.test_native_live_bridge import native_module  # noqa: F401


def message(role, text, region=PromptRegionIR.UNSPECIFIED):
    return LLMMessageIR(role, (TextPartIR(text),), prompt_region=region)


def initial_request():
    return LLMRequestIR((
        message(MessageRole.SYSTEM, "stable instructions", PromptRegionIR.STABLE_SYSTEM),
        message(MessageRole.USER, "first question"),
    ), (), GenerationPolicyIR(128), logical_scope_id="scope")


def result(identity, parent=None):
    value = {"id": identity, "model": "gemini-fixture", "status": "completed",
             "steps": [{"type": "model_output", "content": [{"type": "text", "text": "answer"}]}],
             "usage": {"total_input_tokens": 12, "total_output_tokens": 4}}
    if parent is not None:
        value["previous_interaction_id"] = parent
    return value


class Loopback:
    def __init__(self, replies, streaming):
        self.seen = []
        self.replies = list(replies)
        self.streaming = streaming
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_POST(self):
                raw = self.rfile.read(int(self.headers["Content-Length"]))
                payload = json.loads(raw)
                index = len(fixture.seen)
                fixture.seen.append((payload, len(raw)))
                if index >= len(fixture.replies):
                    self.send_error(500)
                    return
                status, value = fixture.replies[index]
                is_sse = fixture.streaming and status == 200
                data = json.dumps(value).encode()
                if is_sse:
                    frames = value if isinstance(value, list) else [value]
                    data = b"".join(b"data: " + json.dumps(frame).encode() + b"\n\n" for frame in frames)
                self.send_response(status)
                self.send_header("Content-Type", "text/event-stream" if is_sse else "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    @property
    def url(self):
        return f"http://127.0.0.1:{self.server.server_port}/v1"

    def close(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(2)


def config(fixture):
    return NativeEndpointConfig(
        "gemini", "gemini-fixture", fixture.url, "gemini_interactions", "fixture",
        options={"store": True, "instructions": True}, direct=True,
        model_assembly="gemini_assembly",
    )


def portable_wire(request, streaming):
    codec = codec_for_shape(WireShape.GEMINI_INTERACTIONS)
    context = ShapeContext(WireShape.GEMINI_INTERACTIONS, "gemini", "gemini-fixture")
    value = thaw_json(codec.encode(request, context).payload)
    if streaming:
        value["stream"] = True
    return value


def exchange(host, binding, request, identity, streaming, freeze=0, retained=False, context=None):
    left = None
    if freeze:
        host.mount(binding)
        left = host.prepare_left(binding.endpoint_id, request.logical_scope_id, request.messages[:freeze])
        request = replace(request, messages=request.messages[freeze:])
    seed = None
    if retained:
        from pal.llm.native_model_service import NativeBudgetLimits
        host.mount(binding)
        seed = host.measure_budget(
            binding.endpoint_id, request.logical_scope_id, "", request,
            limits=NativeBudgetLimits(32768, 0, request.policy.max_output_tokens, 0, 0, 0, False, False, False),
            retain_generate=True).generation_input
        assert seed is not None
    receipt = host.generate(binding.endpoint_id, request, identity, stream=streaming, timeout_ms=3000,
                            config=binding, left=left, generation_input=seed, context=context)
    heads = []
    try:
        for _ in range(100):
            event = host.next(receipt.stream_id)
            if isinstance(event, NativeActivity) and event.http_status is not None:
                heads.append((event.http_status, event.wire_bytes, event.previous_parent))
            elif isinstance(event, (NativeComplete, NativeFailure)):
                return event, heads
        pytest.fail("native interaction did not settle")
    finally:
        host.close_stream(receipt.stream_id)


def followup(request, response, frozen):
    # There is a settled item *after* the matched parent in the same
    # frozen chunk. The selected suffix begins at an interior byte offset.
    prefix = tuple(replace(m, prompt_region=PromptRegionIR.STABLE_SYSTEM if m.role is MessageRole.SYSTEM
                           else PromptRegionIR.SETTLED_HISTORY) for m in request.messages)
    return replace(request, messages=(
        *prefix, replace(response.message, prompt_region=PromptRegionIR.SETTLED_HISTORY),
        message(MessageRole.USER, "settled after parent", PromptRegionIR.SETTLED_HISTORY),
        message(MessageRole.USER, "next question", PromptRegionIR.ACTIVE_INPUT),
    ))


@pytest.mark.parametrize("streaming", [False, True])
@pytest.mark.parametrize("frozen", [False, True])
@pytest.mark.parametrize("stale", [False, True])
def test_native_gemini_exact_parent_suffix_and_stale_replay(native_module, streaming, frozen, stale):
    replies = [(200, result("p1"))]
    if stale:
        replies.append((404, {"error": {"status": "NOT_FOUND", "message": "Requested entity was not found."}}))
    replies.append((200, result("p2", None if stale else "p1")))
    fixture = Loopback(replies, streaming)
    host = NativeModelHost(native_module)
    try:
        binding = config(fixture)
        first = initial_request()
        raw, heads = exchange(host, binding, first, "r1", streaming)
        assert isinstance(raw, NativeComplete), raw
        assert heads == [(200, fixture.seen[0][1], False)]
        assert fixture.seen[0][0] == portable_wire(first, streaming)
        second = followup(first, raw.response, frozen)
        settled_count = len(second.messages) - 1 if frozen else 0
        raw, heads = exchange(host, binding, second, "r2", streaming, freeze=settled_count)
        assert isinstance(raw, NativeComplete), raw
        full = portable_wire(second, streaming)
        extent = len(portable_wire(first, streaming)["input"]) + 1
        chained = {**full, "input": full["input"][extent:], "previous_interaction_id": "p1"}
        assert fixture.seen[1][0] == chained
        if stale:
            assert len(fixture.seen) == 3 and fixture.seen[2][0] == full
            assert heads == [(404, fixture.seen[1][1], True), (200, fixture.seen[2][1], False)]
        else:
            assert len(fixture.seen) == 2
            assert heads == [(200, fixture.seen[1][1], True)]
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("changed", ["system", "prefix", "tools", "scope", "replay_source", "generation"])
def test_native_gemini_parent_requires_exact_root_scope_and_input(native_module, changed):
    fixture = Loopback([(200, result("p1")), (200, result("p2"))], False)
    host = NativeModelHost(native_module)
    try:
        binding = config(fixture)
        initial = initial_request()
        raw, _ = exchange(host, binding, initial, "r1", False)
        assert isinstance(raw, NativeComplete)
        second = followup(initial, raw.response, True)
        if changed == "system":
            second = replace(second, messages=(replace(second.messages[0], parts=(TextPartIR("changed system"),)), *second.messages[1:]))
        elif changed == "prefix":
            second = replace(second, messages=(second.messages[0], replace(second.messages[1], parts=(TextPartIR("changed prefix"),)), *second.messages[2:]))
        elif changed == "tools":
            second = replace(second, tools=(ToolDefinitionIR("fixture", "fixture tool", {"type": "object"}),))
        elif changed == "scope":
            second = replace(second, logical_scope_id="different")
        elif changed == "replay_source":
            m = second.messages[2]
            changed_msg = replace(m, parts=tuple(m.parts), replay=replace(m.replay, source_payload=thaw_json(m.replay.payload)))
            second = replace(second, messages=(*second.messages[:2], changed_msg, *second.messages[3:]))
        else:
            binding = replace(binding, headers=(("x-fixture-generation", "changed"),))
        raw, heads = exchange(host, binding, second, "r2", False, freeze=len(second.messages)-1)
        assert isinstance(raw, NativeComplete), raw
        assert fixture.seen[1][0] == portable_wire(second, False)
        assert heads == [(200, fixture.seen[1][1], False)]
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("reply", [
    (404, {"error": {"status": "NOT_FOUND", "message": "different resource not found"}}),
    (500, {"error": {"status": "NOT_FOUND", "message": "previous interaction expired"}}),
    (200, result("p2", "unrelated")),
])
def test_native_gemini_does_not_retry_unproved_parent_rejection(native_module, reply):
    fixture = Loopback([(200, result("p1")), reply], False)
    host = NativeModelHost(native_module)
    try:
        binding = config(fixture)
        initial = initial_request()
        first, _ = exchange(host, binding, initial, "r1", False)
        assert isinstance(first, NativeComplete)
        rejected, _ = exchange(host, binding, followup(initial, first.response, False), "r2", False)
        assert isinstance(rejected, NativeFailure)
        assert len(fixture.seen) == 2 and fixture.seen[1][0]["previous_interaction_id"] == "p1"
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("streaming", [False, True])
def test_production_gemini_continuation_never_calls_portable_lineage(native_module, monkeypatch, streaming):
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.response_lineage import ResponseLineage
    from pal.llm.transport import DirectEndpointTransport
    from pal.llm.shapes.gemini import GeminiInteractionsCodec
    from tests.test_model_switch import endpoint

    fixture = Loopback([
        (200, result("p1")),
        (404, {"error": {"status": "NOT_FOUND", "message": "Requested entity was not found."}}),
        (200, result("p2")),
        (200, result("p3")),
    ], streaming)
    host = NativeModelHost(native_module)
    try:
        spec = endpoint("fixture", "gemini-fixture", provider="google", transport="http",
                        wire_shape="gemini_interactions", base_url=fixture.url,
                        capabilities_blob={"continuation_mode": "auto", "prompt_cache": {"enabled": False}},
                        thinking_levels_blob=["off"], default_thinking_level="off")
        attempts = []
        invoker = ShapeEndpointInvoker(
            transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
            native_model_host=host, native_model_auto=True,
            native_projection_bridge=NativeProjectionBridge(host, direct=True), attempt_sink=attempts.append,
        )
        first = initial_request()
        first_wire = portable_wire(first, streaming)
        oracle = ResponseLineage()

        def forbidden(*args, **kwargs):
            pytest.fail("production native Gemini cannot use Python wire or lineage")

        with monkeypatch.context() as patch:
            patch.setattr(invoker.transport, "frames", forbidden)
            patch.setattr(invoker.lineage, "match", forbidden)
            patch.setattr(invoker.lineage, "remember", forbidden)
            patch.setattr(GeminiInteractionsCodec, "encode", forbidden)
            assert invoker.native_direct_for(spec, first)
            one, _ = invoker.invoke(spec, first, stream=streaming, timeout_seconds=4)
            assert one.provider_generation_id == "p1"
            second = followup(first, one, True)
            assert invoker.native_direct_for(spec, second)
            two, _ = invoker.invoke(spec, second, stream=streaming, timeout_seconds=4)
            assert two.provider_generation_id == "p2"
            # A known stale parent cannot be selected again, even when
            # the original accepted prefix remains in a different branch.
            third = replace(second, messages=(*second.messages[:-1], message(MessageRole.USER, "different branch")))
            three, _ = invoker.invoke(spec, third, stream=streaming, timeout_seconds=4)
            assert three.provider_generation_id == "p3"

        second_wire = portable_wire(second, streaming)
        oracle.remember("scope", one.message.message_id, "p1", first_wire,
                        thaw_json(one.message.replay.payload["steps"]))
        prefix = oracle.match("scope", second.messages, second_wire)
        assert prefix is not None and prefix.response_id == "p1"
        assert fixture.seen[0][0] == first_wire
        assert fixture.seen[1][0] == {**second_wire, "input": second_wire["input"][prefix.length:],
                                     "previous_interaction_id": "p1"}
        assert fixture.seen[2][0] == second_wire
        assert fixture.seen[3][0] == portable_wire(third, streaming)
        assert len(attempts) == 3
        recent = invoker.prompt_cache.snapshot()["recent_attempts"]
        assert recent[-2]["wire_sends"] == [
            {"mode": "previous_id", "bytes": fixture.seen[1][1]},
            {"mode": "full", "bytes": fixture.seen[2][1]},
        ]
    finally:
        host.close()
        fixture.close()


def test_native_gemini_stale_retry_is_one_shot_even_if_full_replay_returns_not_found(native_module):
    stale = (404, {"error": {"status": "NOT_FOUND", "message": "Requested entity was not found."}})
    fixture = Loopback([(200, result("p1")), stale, stale], False)
    host = NativeModelHost(native_module)
    try:
        binding = config(fixture)
        initial = initial_request()
        first, _ = exchange(host, binding, initial, "r1", False)
        assert isinstance(first, NativeComplete)
        second = followup(initial, first.response, True)
        rejected, heads = exchange(host, binding, second, "r2", False, freeze=len(second.messages) - 1)
        assert isinstance(rejected, NativeFailure)
        assert len(fixture.seen) == 3
        assert fixture.seen[1][0]["previous_interaction_id"] == "p1"
        assert fixture.seen[2][0] == portable_wire(second, False)
        assert heads == [(404, fixture.seen[1][1], True), (404, fixture.seen[2][1], False)]
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("streaming", [False, True])
def test_native_gemini_parent_from_retained_budget_input(native_module, streaming):
    fixture = Loopback([(200, result("p1")), (200, result("p2", "p1"))], streaming)
    host = NativeModelHost(native_module)
    try:
        binding = config(fixture)
        initial = initial_request()
        first, _ = exchange(host, binding, initial, "r1", streaming, retained=True)
        assert isinstance(first, NativeComplete)
        second = followup(initial, first.response, False)
        complete, _ = exchange(host, binding, second, "r2", streaming, retained=True)
        assert isinstance(complete, NativeComplete)
        full = portable_wire(second, streaming)
        extent = len(portable_wire(initial, streaming)["input"]) + 1
        assert fixture.seen[1][0] == {**full, "input": full["input"][extent:], "previous_interaction_id": "p1"}
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("retained", [False, True])
def test_native_generation_context_compact_never_remembers_parent(native_module, retained):
    from pal.llm.native_model_service import NativeGenerationContext, NativeGenerationPurpose

    fixture = Loopback([(200, result("p1")), (200, result("p2", "p1")), (200, result("p3", "p1"))], False)
    host = NativeModelHost(native_module)
    try:
        binding = config(fixture)
        initial = replace(initial_request(), logical_scope_id="")
        normal = NativeGenerationContext(legacy_scope="legacy")
        compact = NativeGenerationContext(NativeGenerationPurpose.SEMANTIC_COMPACTION, "legacy")
        first, _ = exchange(host, binding, initial, "r1", False, retained=retained, context=normal)
        assert isinstance(first, NativeComplete)
        second = followup(initial, first.response, False)
        two, _ = exchange(host, binding, second, "r2", False, retained=retained, context=compact)
        assert isinstance(two, NativeComplete)
        third = followup(second, two.response, False)
        three, _ = exchange(host, binding, third, "r3", False, retained=retained, context=normal)
        assert isinstance(three, NativeComplete)
        assert fixture.seen[0][0] == portable_wire(initial, False)
        cut = len(portable_wire(initial, False)["input"]) + 1
        for request, seen in ((second, fixture.seen[1][0]), (third, fixture.seen[2][0])):
            full = portable_wire(request, False)
            assert seen == {**full, "input": full["input"][cut:], "previous_interaction_id": "p1"}
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("canonical", [False, True])
def test_production_gemini_typed_purpose_and_scope(native_module, monkeypatch, canonical):
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.transport import DirectEndpointTransport
    from pal.llm.shapes.gemini import GeminiInteractionsCodec
    from tests.test_model_switch import endpoint

    fixture = Loopback([(200, result("p1")), (200, result("p2", "p1")), (200, result("p3", "p1"))], False)
    host = NativeModelHost(native_module)
    try:
        spec = endpoint("fixture", "gemini-fixture", provider="google", transport="http",
                        wire_shape="gemini_interactions", base_url=fixture.url,
                        capabilities_blob={"continuation_mode": "auto", "prompt_cache": {"enabled": False}},
                        thinking_levels_blob=["off"], default_thinking_level="off")
        invoker = ShapeEndpointInvoker(
            transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
            native_model_host=host, native_model_auto=True,
            native_projection_bridge=NativeProjectionBridge(host, direct=True),
        )
        first = replace(initial_request(), logical_scope_id="canonical" if canonical else "",
                        metadata={"prompt_cache_scope_id": "legacy"})

        def forbidden(*args, **kwargs):
            pytest.fail("typed generation context cannot use Python provider wire or lineage")

        with monkeypatch.context() as patch:
            patch.setattr(invoker.transport, "frames", forbidden)
            patch.setattr(invoker.lineage, "match", forbidden)
            patch.setattr(invoker.lineage, "remember", forbidden)
            patch.setattr(GeminiInteractionsCodec, "encode", forbidden)
            assert invoker.native_direct_for(spec, first)
            one, _ = invoker.invoke(spec, first, timeout_seconds=4)
            second = replace(followup(first, one, False), metadata={
                "purpose": "memory_compaction_engine",
                "prompt_cache_scope_id": "ignored" if canonical else "legacy",
            })
            assert invoker.native_direct_for(spec, second)
            two, _ = invoker.invoke(spec, second, timeout_seconds=4)
            third = replace(followup(second, two, False), metadata=first.metadata)
            assert invoker.native_direct_for(spec, third)
            three, _ = invoker.invoke(spec, third, timeout_seconds=4)
            assert three.provider_generation_id == "p3"

        cut = len(portable_wire(first, False)["input"]) + 1
        assert len(fixture.seen) == 3
        for request, seen in ((second, fixture.seen[1][0]), (third, fixture.seen[2][0])):
            full = portable_wire(request, False)
            assert seen == {**full, "input": full["input"][cut:], "previous_interaction_id": "p1"}
    finally:
        host.close()
        fixture.close()
