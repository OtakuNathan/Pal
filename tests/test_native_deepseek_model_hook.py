"""Drive the model-owned DeepSeek hook through the real native host/shape/HTTP lane."""
from __future__ import annotations

from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading
from pathlib import Path

import pytest

from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import LLMResponseDeltaKind, ThinkingLevel
from pal.llm.native_model_service import (
    NativeComplete, NativeEndpointConfig, NativeFailure, NativeModelHost,
    NativeReasoning, NativeText, NativeTool,
)
from pal.llm.response_hook_contracts import ProviderResponseHookError
from tests.test_llm_response_hooks import (
    _dsml_call, _endpoint, _request, _FramesTransport,
)
from tests.test_native_live_bridge import native_module  # noqa: F401


def frames_for(content, *, streaming, finish="end_turn"):
    if not streaming:
        return [{"id": "offline", "model": "deepseek-v4-flash", "role": "assistant",
                 "content": content, "stop_reason": finish,
                 "usage": {"input_tokens": 4, "output_tokens": 8}}]
    frames = [{"type": "message_start", "message": {
        "id": "offline", "model": "deepseek-v4-flash", "role": "assistant",
        "content": [], "usage": {"input_tokens": 4, "output_tokens": 0},
    }}]
    for i, block in enumerate(content):
        kind = block["type"]
        if kind == "text":
            start, delta = {"type": kind, "text": ""}, "text_delta"
            sequence = ({"type": delta, "text": char} for char in block["text"])
        elif kind == "thinking":
            start, delta = {"type": kind, "thinking": ""}, "thinking_delta"
            sequence = ({"type": delta, "thinking": char} for char in block["thinking"])
        elif kind == "redacted_thinking":
            start, sequence = block, ()
        else:
            start = {**block, "input": {}}
            raw = block["input"] if isinstance(block["input"], str) else json.dumps(block["input"])
            sequence = ({"type": "input_json_delta", "partial_json": char} for char in raw)
        frames.append({"type": "content_block_start", "index": i, "content_block": start})
        frames.extend({"type": "content_block_delta", "index": i, "delta": item} for item in sequence)
        frames.append({"type": "content_block_stop", "index": i})
    frames.extend([
        {"type": "message_delta", "delta": {"stop_reason": finish}, "usage": {"output_tokens": 8}},
        {"type": "message_stop"},
    ])
    return frames


def exchange(native_module, frames, request, *, streaming, assembly="deepseek_assembly", through_binding=False, split_at=0, response_id="hook-response", expect_refused=False, retained=False):
    if not (Path(native_module.__file__).parent / f"pal_model_{assembly}.so").is_file():
        pytest.skip("model image required")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            if streaming:
                body = "".join(f"event: {frame['type']}\ndata: {json.dumps(frame)}\n\n" for frame in frames).encode()
            else:
                body = json.dumps(frames[0]).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if streaming else "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    observations = []
    try:
        config = NativeEndpointConfig(
            "deepseek-endpoint", "deepseek-v4-flash", f"http://127.0.0.1:{server.server_port}/v1",
            "anthropic_messages", "offline", direct=True,
            model_assembly=assembly,
        )
        expected_wire = None
        if through_binding:
            from pal.llm.native_model_invocation import NativeRouteAdmission, NativeRouteReason, _native_config, _admit
            from pal.llm.transport import DirectEndpointTransport
            from pal.llm.prompt_cache import PromptCacheCoordinator
            from pal.shared.json_values import thaw_json
            spec = _endpoint()
            spec.base_url = config.base_url
            binding = DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(spec)
            assert binding.response_hooks.native_assembly == "deepseek_assembly"
            assert NativeRouteAdmission.select(binding, request, shape_policy=True,
                                               root_instructions=True, anthropic_scope=True,
                                               automatic_cache=True) is NativeRouteReason.DIRECT
            config = _native_config(host, binding, request)
            raw = binding.codec.encode(request, binding.context)
            coordinator = PromptCacheCoordinator()
            encoded = coordinator.inject(raw, coordinator.plan(request, binding.context, raw))
            expected_wire = {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}
            if streaming:
                expected_wire["stream"] = True
            _, request, _ = _admit(binding, request, None, stream=streaming, chain=False, split=True,
                                   root_instructions=True, shape_policy=True, anthropic_scope=True)
        left = None
        if split_at:
            host.mount(config)
            left = host.prepare_left("deepseek-endpoint", request.logical_scope_id, request.messages[:split_at])
            request = replace(request, messages=request.messages[split_at:])
        seed = None
        if retained:
            from pal.llm.native_model_service import NativeBudgetLimits
            seed = host.measure_budget("deepseek-endpoint", request.logical_scope_id, "", request,
                                       limits=NativeBudgetLimits(32768, 0, request.policy.max_output_tokens, 0, 0, 0, False, False, False),
                                       retain_generate=True).generation_input
            assert seed is not None
        receipt = host.generate("deepseek-endpoint", request, response_id, stream=streaming,
                                timeout_ms=5000, config=config, expected_wire=None if retained else expected_wire, left=left,
                                generation_input=seed)
        try:
            for _ in range(len(frames) * 3 + 20):
                value = host.next(receipt.stream_id)
                observations.append(value)
                if isinstance(value, (NativeComplete, NativeFailure)):
                    break
            else:
                pytest.fail("native stream never settled")
        finally:
            host.close_stream(receipt.stream_id)
        assert len(seen) == 1
        if expected_wire is not None:
            assert seen == [expected_wire]
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
        if expect_refused:
            assert not seen, "rejected recovery replay reached HTTP"
    return observations


def body(value):
    return {"type": "text", "text": value}


def assert_replay_parity(response, oracle):
    from pal.shared.json_values import thaw_json

    assert response.message.has_certified_native_replay
    assert response.message.replay is not None and oracle.message.replay is not None
    def comparable(value):
        value = thaw_json(value)
        def walk(item):
            if isinstance(item, dict):
                if item.get("type") == "tool_use" and str(item.get("id", "")).startswith("call_ds_"):
                    item["id"] = "synthetic_" + item["id"].rsplit("_", 1)[-1]
                for child in item.values():
                    walk(child)
            elif isinstance(item, list):
                for child in item:
                    walk(child)
        walk(value)
        return value
    assert comparable(response.message.replay.payload) == comparable(oracle.message.replay.payload)
    assert comparable(response.message.replay.source_payload) == comparable(oracle.message.replay.source_payload)


@pytest.mark.parametrize("streaming", [False, True])
@pytest.mark.parametrize("text,thinking", [
    ("ordinary answer", ThinkingLevel.OFF),
    (_dsml_call(), ThinkingLevel.OFF),
    ("visible prefix\n" + _dsml_call(token="｜｜dsml｜｜"), ThinkingLevel.OFF),
    ("a thought</think>visible answer\n" + _dsml_call(), ThinkingLevel.HIGH),
    ("Inline `" + _dsml_call() + "`.", ThinkingLevel.OFF),
    ("```xml\n" + _dsml_call() + "\n```", ThinkingLevel.OFF),
    ("~~~xml\n" + _dsml_call() + "\n~~~", ThinkingLevel.OFF),
    ("    " + _dsml_call().replace("\n", "\n    "), ThinkingLevel.OFF),
    ("> " + _dsml_call().replace("\n", "\n> "), ThinkingLevel.OFF),
    ("`multiline code\n" + _dsml_call() + "\n`", ThinkingLevel.OFF),
    ("```xml\n" + _dsml_call(name="example") + "\n```\nThen:\n" + _dsml_call(), ThinkingLevel.OFF),
])
def test_native_model_hook_matches_python_text_oracle(native_module, streaming, text, thinking):
    request = _request(thinking=thinking)
    frames = frames_for([body(text)], streaming=streaming)
    oracle, updates = ShapeEndpointInvoker(
        credential_resolver=lambda _: "offline", transport=_FramesTransport(frames),
    ).invoke(_endpoint(), request)
    observed = exchange(native_module, frames, request, streaming=streaming)
    assert isinstance(observed[-1], NativeComplete), observed[-1]
    response = observed[-1].response
    assert response.finish_reason == oracle.finish_reason
    assert response.text == oracle.text
    assert response.reasoning_text == oracle.reasoning_text
    assert [(call.name, call.args) for call in response.tool_calls] == [
        (call.name, call.args) for call in oracle.tool_calls
    ]
    assert_replay_parity(response, oracle)
    assert response.usage.input_tokens == oracle.usage.input_tokens
    assert response.usage.output_tokens == oracle.usage.output_tokens
    if streaming and not oracle.tool_calls:
        assert "".join(value.text for value in observed if isinstance(value, NativeText)) == text
    if streaming and oracle.tool_calls:
        safe = "".join(value.text for value in observed if isinstance(value, NativeText))
        assert safe.rstrip() == oracle.text
        tools = [value.call for value in observed if isinstance(value, NativeTool)]
        assert tools == list(response.tool_calls)


@pytest.mark.parametrize("streaming", [False, True])
@pytest.mark.parametrize("raw", [
    {"namespace": "introspection", "top_k": 3},
    _dsml_call(),
    '<｜DSML｜parameter name="x" string="false">{"ok":true}</｜DSML｜parameter>',
])
def test_native_model_hook_normalizes_native_tool_input(native_module, streaming, raw):
    request = _request()
    frames = frames_for([{"type": "tool_use", "id": "native-id", "name": "search_tools", "input": raw}],
                        streaming=streaming, finish="tool_use")
    oracle, _ = ShapeEndpointInvoker(
        credential_resolver=lambda _: "offline", transport=_FramesTransport(frames),
    ).invoke(_endpoint(), request)
    observed = exchange(native_module, frames, request, streaming=streaming)
    assert isinstance(observed[-1], NativeComplete), observed[-1]
    assert observed[-1].response.tool_calls == oracle.tool_calls
    assert_replay_parity(observed[-1].response, oracle)


@pytest.mark.parametrize("streaming", [False, True])
@pytest.mark.parametrize("raw", [
    _dsml_call().split("</｜DSML｜tool_calls>")[0],
    _dsml_call(parameters=(("x", True, "one"), ("x", True, "two"))),
    _dsml_call(parameters=(("x", False, "not-json"),)),
    _dsml_call() + "unexpected trailing text",
])
def test_native_model_hook_refuses_malformed_protocol(native_module, streaming, raw):
    request = _request()
    frames = frames_for([body(raw)], streaming=streaming)
    with pytest.raises(ProviderResponseHookError):
        ShapeEndpointInvoker(
            credential_resolver=lambda _: "offline", transport=_FramesTransport(frames),
        ).invoke(_endpoint(), request)
    observed = exchange(native_module, frames, request, streaming=streaming)
    assert isinstance(observed[-1], NativeFailure)
    assert not any(isinstance(value, (NativeText, NativeTool)) for value in observed)


@pytest.mark.parametrize("streaming", [False, True])
def test_native_model_hook_keeps_length_replay_hidden(native_module, streaming):
    request = _request()
    raw = "prefix\n" + _dsml_call()[:100]
    frames = frames_for([body(raw)], streaming=streaming, finish="max_tokens")
    oracle, _ = ShapeEndpointInvoker(
        credential_resolver=lambda _: "offline", transport=_FramesTransport(frames),
    ).invoke(_endpoint(), request)
    observed = exchange(native_module, frames, request, streaming=streaming)
    assert isinstance(observed[-1], NativeComplete), observed[-1]
    response = observed[-1].response
    assert response.finish_reason == oracle.finish_reason
    assert response.text == oracle.text
    assert response.message.metadata["preserve_replay_for_output_recovery"] is True
    assert response.message.replay.payload == oracle.message.replay.payload


@pytest.mark.parametrize("streaming", [False, True])
def test_default_model_image_never_interprets_dsml(native_module, streaming):
    raw = _dsml_call()
    observed = exchange(native_module, frames_for([body(raw)], streaming=streaming),
                        _request(), streaming=streaming, assembly="default_assembly")
    assert isinstance(observed[-1], NativeComplete), observed[-1]
    assert observed[-1].response.text == raw
    assert not observed[-1].response.tool_calls


@pytest.mark.parametrize("streaming", [False, True])
@pytest.mark.parametrize("content,thinking", [
    ([{"type": "thinking", "thinking": "structured reasoning"}, body("body\n" + _dsml_call())],
     ThinkingLevel.HIGH),
    ([{"type": "redacted_thinking", "data": "opaque"}, body("answer")], ThinkingLevel.OFF),
    ([body("body\n" + _dsml_call(name="different")),
      {"type": "tool_use", "id": "native-id", "name": "search_tools", "input": {"x": 1}}],
     ThinkingLevel.OFF),
    ([body("<｜DSML｜tool_calls>\n"
           "<｜DSML｜invoke name=\"one\"></｜DSML｜invoke>\n"
           "<｜DSML｜invoke name=\"two\"></｜DSML｜invoke>\n"
           "</｜DSML｜tool_calls>")], ThinkingLevel.OFF),
])
def test_native_model_hook_reasoning_and_inventory(native_module, streaming, content, thinking):
    request = _request(thinking=thinking)
    frames = frames_for(content, streaming=streaming)
    oracle, _ = ShapeEndpointInvoker(
        credential_resolver=lambda _: "offline", transport=_FramesTransport(frames),
    ).invoke(_endpoint(), request)
    observed = exchange(native_module, frames, request, streaming=streaming)
    assert isinstance(observed[-1], NativeComplete), observed[-1]
    response = observed[-1].response
    assert response.reasoning_text == oracle.reasoning_text
    assert response.text == oracle.text
    assert response.finish_reason == oracle.finish_reason
    assert [(call.name, call.args) for call in response.tool_calls] == [
        (call.name, call.args) for call in oracle.tool_calls
    ]
    assert_replay_parity(response, oracle)
    if streaming:
        assert [value.call for value in observed if isinstance(value, NativeTool)] == list(response.tool_calls)


@pytest.mark.parametrize("streaming", [False, True])
def test_default_model_image_refuses_nonjson_native_arguments(native_module, streaming):
    frames = frames_for([{"type": "tool_use", "id": "native-id", "name": "search_tools",
                          "input": _dsml_call()}], streaming=streaming, finish="tool_use")
    observed = exchange(native_module, frames, _request(), streaming=streaming, assembly="default_assembly")
    assert isinstance(observed[-1], NativeFailure)
    assert not any(isinstance(value, NativeTool) for value in observed)


def test_bound_deepseek_model_image_owns_two_rounds(native_module):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR, PromptRegionIR
    from pal.shared.tool_protocol import ToolResultIR

    request = replace(_request(thinking=ThinkingLevel.HIGH), logical_scope_id="deepseek-test-scope")
    first = exchange(native_module, frames_for([
        {"type": "thinking", "thinking": "thought"}, body("prefix\n" + _dsml_call()),
    ], streaming=True), request, streaming=True, through_binding=True)
    assert isinstance(first[-1], NativeComplete), first[-1]
    response = first[-1].response
    assert response.message.metadata["protocol_tool_inventory_adapted"] is True
    assert response.message.has_certified_native_replay
    assert response.reasoning_text == "thought"
    call = response.tool_calls[0]
    second_request = replace(request, messages=(
        *(replace(message, prompt_region=PromptRegionIR.SETTLED_HISTORY) for message in request.messages),
        replace(response.message, prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR(call.call_id, call.name, "offline result"),), message_id="result",
                     prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.USER, (TextPartIR("continue"),), message_id="next"),
    ))
    second = exchange(native_module, frames_for([body("done")], streaming=True),
                      second_request, streaming=True, through_binding=True, split_at=3)
    assert isinstance(second[-1], NativeComplete), second[-1]
    assert second[-1].response.text == "done"


def test_native_deepseek_manifest_does_not_replace_custom_hook():
    from pal.llm.native_model_invocation import NativeRouteAdmission, NativeRouteReason
    from pal.llm.response_hooks import ProviderResponseHook, ProviderResponseHookRegistry, EndpointResponseHook
    from pal.llm.transport import DirectEndpointTransport
    from pal.llm.endpoint_components import compile_endpoint_codec

    def custom(_context, updates):
        return updates

    spec = _endpoint()
    transport = DirectEndpointTransport(credential_resolver=lambda _: "offline")
    registries = (
        ProviderResponseHookRegistry({"deepseek": ProviderResponseHook("deepseek", custom)}),
        ProviderResponseHookRegistry(ProviderResponseHookRegistry.builtin().hooks,
                                     {spec.endpoint_id: EndpointResponseHook(spec.endpoint_id, custom)}),
    )
    for registry in registries:
        compiled = compile_endpoint_codec(spec, registry)
        binding = transport.bind(spec, compiled=compiled)
        assert binding.response_hooks.native_assembly is None
        assert NativeRouteAdmission.select(binding, _request(), shape_policy=True,
                                           automatic_cache=True) is NativeRouteReason.EXTENSION


@pytest.mark.parametrize("streaming", [False, True])
def test_production_invoker_does_not_execute_python_deepseek_hook(native_module, monkeypatch, streaming):
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.response_hooks import ProviderResponseHookRegistry
    from pal.llm.transport import DirectEndpointTransport

    frames = frames_for([body("visible\n" + _dsml_call())], streaming=streaming)
    served = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            served.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            data = ("".join(f"event: {frame['type']}\ndata: {json.dumps(frame)}\n\n" for frame in frames).encode()
                    if streaming else json.dumps(frames[0]).encode())
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if streaming else "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)

    def forbidden(*_args, **_kwargs):
        raise AssertionError("native production route executed Python provider code")

    try:
        spec = _endpoint()
        spec.base_url = f"http://127.0.0.1:{server.server_port}/v1"
        spec.supports_streaming = streaming
        original = ProviderResponseHookRegistry.builtin()
        registry = ProviderResponseHookRegistry({
            "deepseek": replace(original.hooks["deepseek"], normalize_updates=forbidden),
        })
        transport = DirectEndpointTransport(credential_resolver=lambda _: "offline")
        monkeypatch.setattr(transport, "frames", forbidden)
        monkeypatch.setattr("pal.llm.replay_acceptance.bind_accepted_replay", forbidden)
        invoker = ShapeEndpointInvoker(
            transport=transport, response_hooks=registry,
            native_model_host=host, native_model_auto=True,
            native_projection_bridge=NativeProjectionBridge(host, direct=True),
        )
        request = _request()
        assert invoker.native_model_for(spec, request)
        response, _ = invoker.invoke(spec, request, stream=streaming)
        assert response.text == "visible"
        assert [call.name for call in response.tool_calls] == ["search_tools"]
        assert len(served) == 1
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("streaming", [False, True])
@pytest.mark.parametrize("retained", [False, True])
def test_native_private_recovery_chain_matches_portable_wire_and_semantics(native_module, streaming, retained):
    from pal.llm.output_recovery import continuation_request, merge_responses

    request = _request()
    raw = "visible prefix\n" + _dsml_call()
    pieces = (raw[:100], raw[100:155], raw[155:])
    native_responses, oracle_responses = [], []
    current, portable_current = request, request
    for index, fragment in enumerate(pieces):
        finish = "end_turn" if index == len(pieces) - 1 else "max_tokens"
        frames = frames_for([body(fragment)], streaming=streaming, finish=finish)
        oracle, _ = ShapeEndpointInvoker(
            credential_resolver=lambda _: "offline", transport=_FramesTransport(frames),
        ).invoke(_endpoint(), portable_current)
        native = exchange(native_module, frames, current, streaming=streaming,
                          through_binding=True, response_id=f"recovery-{index}", retained=retained)
        assert isinstance(native[-1], NativeComplete), native[-1]
        response = native[-1].response
        assert response.finish_reason == oracle.finish_reason
        assert response.text == oracle.text
        assert response.reasoning_text == oracle.reasoning_text
        assert [(x.name, x.args) for x in response.tool_calls] == [(x.name, x.args) for x in oracle.tool_calls]
        assert "DSML" not in "".join(value.text for value in native if isinstance(value, NativeText))
        assert_replay_parity(response, oracle)
        native_responses.append(response)
        oracle_responses.append(oracle)
        if finish == "max_tokens":
            assert response.message.replay.payload == oracle.message.replay.payload
            assert response.message.metadata["preserve_replay_for_output_recovery"] is True
            current = continuation_request(current, response, max_output_tokens=256, attempt=index + 1)
            portable_current = continuation_request(portable_current, oracle, max_output_tokens=256, attempt=index + 1)
    merged, oracle = merge_responses(native_responses), merge_responses(oracle_responses)
    assert merged.text == oracle.text
    assert merged.message.replay is not None and oracle.message.replay is not None
    # Call IDs derive from the accepted response identity rather than a fixture UUID.
    n, o = merged.message.replay.payload["content"], oracle.message.replay.payload["content"]
    assert n[:-1] == o[:-1] and n[-1]["name"] == o[-1]["name"] and n[-1]["input"] == o[-1]["input"]
    assert [(x.name, x.args) for x in merged.tool_calls] == [(x.name, x.args) for x in oracle.tool_calls]
    # The merged history is now ordinary, not a private recovery fragment.
    # A new request with frozen L must prove the merged source/effective
    # replay without re-opening or re-executing its historical call.
    from pal.llm.ir import LLMMessageIR, MessageRole, PromptRegionIR, TextPartIR
    from pal.shared.tool_protocol import ToolResultIR
    call = merged.tool_calls[0]
    next_request = replace(request, logical_scope_id="merged-recovery", messages=(
        *(replace(message, prompt_region=PromptRegionIR.SETTLED_HISTORY) for message in request.messages),
        replace(merged.message, prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR(call.call_id, call.name, "offline result"),),
                     prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.USER, (TextPartIR("continue"),)),
    ))
    next_result = exchange(native_module, frames_for([body("done")], streaming=streaming),
                           next_request, streaming=streaming, through_binding=True, split_at=3)
    assert isinstance(next_result[-1], NativeComplete), next_result[-1]
    assert next_result[-1].response.text == "done"


@pytest.mark.parametrize("mutation", ["tampered_prefix", "missing_instruction", "foreign_endpoint",
                                       "ordinary_replay", "settled_replay", "interrupted_chain"])
def test_native_private_recovery_requires_semantic_and_sequence_proof(native_module, mutation):
    from pal.llm.output_recovery import continuation_request
    from pal.llm.ir import TextPartIR, PromptRegionIR
    from pal.llm.native_model_service import NativeModelError, SubmissionExtent

    request = _request()
    raw = "visible prefix\n" + _dsml_call()[:100]
    first, _ = ShapeEndpointInvoker(
        credential_resolver=lambda _: "offline",
        transport=_FramesTransport(frames_for([body(raw)], streaming=False, finish="max_tokens")),
    ).invoke(_endpoint(), request)
    continued = continuation_request(request, first, max_output_tokens=256, attempt=1)
    messages = list(continued.messages)
    hidden = messages[-2]
    if mutation == "tampered_prefix":
        messages[-2] = replace(hidden, parts=(TextPartIR("wrong accepted text"),))
    elif mutation == "missing_instruction":
        messages.pop()
    elif mutation == "foreign_endpoint":
        messages[-2] = replace(hidden, replay=replace(hidden.replay, endpoint_id="foreign"))
    elif mutation == "ordinary_replay":
        messages[-2] = replace(hidden, parts=(TextPartIR("ordinary"),),
                               replay=replace(hidden.replay, payload={"content": [body("ordinary")]}))
    elif mutation == "settled_replay":
        messages[-2] = replace(hidden, prompt_region=PromptRegionIR.SETTLED_HISTORY)
    else:
        messages[-1] = replace(messages[-1], semantic_kind="")
    invalid = replace(continued, messages=tuple(messages), metadata={})
    with pytest.raises(NativeModelError) as error:
        exchange(native_module, frames_for([body("not reached")], streaming=False),
                 invalid, streaming=False, expect_refused=True)
    assert error.value.failure.extent is SubmissionExtent.NOT_SUBMITTED


def test_production_invoker_private_recovery_stays_native(native_module, monkeypatch):
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.output_recovery import continuation_request, merge_responses
    from pal.llm.response_hooks import ProviderResponseHookRegistry
    from pal.llm.transport import DirectEndpointTransport

    raw = "visible prefix\n" + _dsml_call()
    fragments = (raw[:100], raw[100:155], raw[155:])
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            index = len(seen)
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            data = json.dumps(frames_for([body(fragments[index])], streaming=False,
                            finish="end_turn" if index == 2 else "max_tokens")[0]).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)

    def forbidden(*_args, **_kwargs):
        raise AssertionError("native length recovery executed Python provider code")

    try:
        spec = _endpoint()
        spec.base_url = f"http://127.0.0.1:{server.server_port}/v1"
        spec.supports_streaming = False
        original = ProviderResponseHookRegistry.builtin()
        registry = ProviderResponseHookRegistry({
            "deepseek": replace(original.hooks["deepseek"], normalize_updates=forbidden),
        })
        transport = DirectEndpointTransport(credential_resolver=lambda _: "offline")
        monkeypatch.setattr(transport, "frames", forbidden)
        monkeypatch.setattr("pal.llm.replay_acceptance.bind_accepted_replay", forbidden)
        invoker = ShapeEndpointInvoker(
            transport=transport, response_hooks=registry,
            native_model_host=host, native_model_auto=True,
            native_projection_bridge=NativeProjectionBridge(host, direct=True),
        )
        request = _request()
        responses = []
        for i in range(3):
            assert invoker.native_model_for(spec, request)
            response, _ = invoker.invoke(spec, request)
            responses.append(response)
            if i < 2:
                request = continuation_request(request, response, max_output_tokens=256, attempt=i + 1)
        merged = merge_responses(responses)
        assert len(seen) == 3
        assert merged.text.strip() == "visible prefix"
        assert [call.name for call in merged.tool_calls] == ["search_tools"]
        assert merged.message.replay is not None
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("mutation", ["source_arguments", "effective_arguments", "source_missing", "source_reasoning", "source_arguments_strict"])
def test_adapted_replay_requires_both_source_and_effective_proof(native_module, mutation):
    from pal.llm.ir import LLMMessageIR, MessageRole, ReplayEnvelope, TextPartIR
    from pal.llm.native_model_service import NativeModelError, SubmissionExtent
    from pal.shared.json_values import thaw_json

    request = _request(thinking=ThinkingLevel.OFF if mutation == "source_arguments_strict" else ThinkingLevel.HIGH)
    text = "visible\n" + _dsml_call() if mutation == "source_arguments_strict" else "a thought</think>visible\n" + _dsml_call()
    frames = frames_for([body(text)], streaming=False)
    original, _ = ShapeEndpointInvoker(
        credential_resolver=lambda _: "offline", transport=_FramesTransport(frames),
    ).invoke(_endpoint(), request)
    replay = original.message.replay
    effective, source = thaw_json(replay.payload), thaw_json(replay.source_payload)
    if mutation in {"source_arguments", "source_arguments_strict"}:
        source["content"][0]["text"] = source["content"][0]["text"].replace("introspection", "other")
    elif mutation == "effective_arguments":
        effective["content"][-1]["input"]["namespace"] = "other"
    elif mutation == "source_missing":
        source = None
    else:
        source["content"][0]["text"] = source["content"][0]["text"].replace("a thought", "different thought")
    changed = replace(original.message, parts=tuple(original.message.parts),
                      replay=ReplayEnvelope(replay.wire_shape, replay.endpoint_id, replay.model_id, effective, source))
    invalid = replace(request, messages=(*request.messages, changed,
                                         LLMMessageIR(MessageRole.USER, (TextPartIR("next"),))))
    with pytest.raises(NativeModelError) as error:
        exchange(native_module, frames_for([body("not reached")], streaming=False),
                 invalid, streaming=False, expect_refused=True)
    assert error.value.failure.extent is SubmissionExtent.NOT_SUBMITTED


def test_textual_reasoning_adapted_replay_reprojects_exactly(native_module):
    from pal.llm.ir import LLMMessageIR, MessageRole, PromptRegionIR, TextPartIR
    from pal.shared.tool_protocol import ToolResultIR

    request = _request(thinking=ThinkingLevel.HIGH)
    first_frames = frames_for([body("a thought</think>visible\n" + _dsml_call())], streaming=False)
    first = exchange(native_module, first_frames, request, streaming=False, through_binding=True)
    assert isinstance(first[-1], NativeComplete)
    observed = first[-1].response
    oracle, _ = ShapeEndpointInvoker(
        credential_resolver=lambda _: "offline", transport=_FramesTransport(first_frames),
    ).invoke(_endpoint(), request)
    assert_replay_parity(observed, oracle)
    call = observed.tool_calls[0]
    next_request = replace(request, logical_scope_id="adapted-replay", messages=(
        *(replace(message, prompt_region=PromptRegionIR.SETTLED_HISTORY) for message in request.messages),
        replace(observed.message, prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR(call.call_id, call.name, "offline result"),),
                     prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.USER, (TextPartIR("next"),)),
    ))
    final = exchange(native_module, frames_for([body("done")], streaming=False),
                     next_request, streaming=False, through_binding=True, split_at=3)
    assert isinstance(final[-1], NativeComplete)
    assert final[-1].response.text == "done"


@pytest.mark.parametrize("content,thinking", [
    ([body("visible\n" + _dsml_call(name="mirror")),
      {"type": "tool_use", "id": "native-id", "name": "search_tools", "input": {"x": 1}}], ThinkingLevel.OFF),
    ([{"type": "tool_use", "id": "native-id", "name": "search_tools", "input": _dsml_call()}], ThinkingLevel.OFF),
    ([body("a thought</think>visible answer")], ThinkingLevel.HIGH),
])
def test_native_model_accepted_replay_remains_projectable(native_module, content, thinking):
    from pal.llm.ir import LLMMessageIR, MessageRole, PromptRegionIR, TextPartIR
    from pal.shared.tool_protocol import ToolResultIR

    request = _request(thinking=thinking)
    frames = frames_for(content, streaming=True)
    oracle, _ = ShapeEndpointInvoker(
        credential_resolver=lambda _: "offline", transport=_FramesTransport(frames),
    ).invoke(_endpoint(), request)
    first = exchange(native_module, frames, request, streaming=True, through_binding=True)
    assert isinstance(first[-1], NativeComplete)
    response = first[-1].response
    assert_replay_parity(response, oracle)
    results = tuple(LLMMessageIR(
        MessageRole.TOOL, (ToolResultIR(call.call_id, call.name, "offline result"),),
        prompt_region=PromptRegionIR.SETTLED_HISTORY,
    ) for call in response.tool_calls)
    settled = (
        *(replace(message, prompt_region=PromptRegionIR.SETTLED_HISTORY) for message in request.messages),
        replace(response.message, prompt_region=PromptRegionIR.SETTLED_HISTORY), *results,
    )
    next_request = replace(request, logical_scope_id="model-replay", messages=(
        *settled, LLMMessageIR(MessageRole.USER, (TextPartIR("next"),)),
    ))
    final = exchange(native_module, frames_for([body("done")], streaming=True),
                     next_request, streaming=True, through_binding=True, split_at=len(settled))
    assert isinstance(final[-1], NativeComplete)
    assert final[-1].response.text == "done"
