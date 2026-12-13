"""Native tool/Reasoning values, exact replay, and queued receipt cancellation.

All model exchanges are local fixtures; no actual tool is invoked.
"""
from __future__ import annotations

from dataclasses import replace
from copy import deepcopy
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import threading

import pytest

from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, MessageRole, ReasoningPartIR, ThinkingLevel, WireShape
from pal.llm.serde import request_to_payload, response_from_payload, response_to_payload
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext, _JSONFrame
from pal.shared.tool_protocol import ToolCallIR, ToolDefinitionIR, ToolResultIR
from tests.isolated_demo.developer.test_native_model_service import request

TOOL_NAMES = ("lookup", "inspect")
CALLS = (
    {"call_id": "call-a", "name": "lookup", "arguments": {"x": 1}},
    {"call_id": "call-b", "name": "inspect", "arguments": {"note": "继续"}},
)


def tool_request():
    base = request()
    return replace(base, messages=(*base.messages,
        LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("prev", "lookup", {"x": 0}),), message_id="previous-call"),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR("prev", "lookup", "previous unavailable", ok=False, status="error"),),
                     message_id="previous-result"),
    ), tools=(
        ToolDefinitionIR("lookup", "lookup fixture", {"type": "object", "properties": {"x": {"type": "integer"}},
                          "if": {"required": ["x"]}, "then": {"properties": {"x": {"minimum": 0}}}}),
        ToolDefinitionIR("inspect", "inspect fixture", {"type": "object", "properties": {"if": {"type": "string"}}}),
    ), policy=GenerationPolicyIR(4096, .2, ThinkingLevel.MEDIUM))


def full_response(anthropic):
    if anthropic:
        return {"id": "tool-generation", "model": "offline", "type": "message", "role": "assistant",
                "content": [{"type": "thinking", "thinking": "think more", "signature": "sig-finished"},
                            {"type": "text", "text": "working"},
                            *({"type": "tool_use", "id": call["call_id"], "name": call["name"], "input": call["arguments"]}
                              for call in CALLS)], "stop_reason": "tool_use",
                "usage": {"input_tokens": 20, "output_tokens": 6}}
    return {"id": "tool-generation", "model": "offline", "choices": [{"index": 0,
            "message": {"role": "assistant", "reasoning_content": "think more", "content": "working",
                        "tool_calls": [{"id": call["call_id"], "type": "function",
                                        "function": {"name": call["name"], "arguments": json.dumps(call["arguments"], ensure_ascii=False)}}
                                       for call in CALLS]}, "finish_reason": "tool_calls"}],
            "usage": {"prompt_tokens": 20, "completion_tokens": 6}}


def event_frames(anthropic):
    if anthropic:
        result = [
            {"type": "message_start", "message": {"id": "tool-generation", "model": "offline", "role": "assistant",
                                                 "content": [], "usage": {"input_tokens": 20, "output_tokens": 0}}},
            {"type": "content_block_start", "index": 0, "content_block": {"type": "thinking", "thinking": "", "signature": ""}},
            {"type": "content_block_delta", "index": 0, "delta": {"type": "thinking_delta", "thinking": "think "}},
            {"type": "content_block_delta", "index": 0, "delta": {"type": "thinking_delta", "thinking": "more"}},
            {"type": "content_block_delta", "index": 0, "delta": {"type": "signature_delta", "signature": "sig-finished"}},
            {"type": "content_block_stop", "index": 0},
            {"type": "content_block_start", "index": 1, "content_block": {"type": "text", "text": ""}},
            {"type": "content_block_delta", "index": 1, "delta": {"type": "text_delta", "text": "working"}},
            {"type": "content_block_stop", "index": 1},
        ]
        for index, call in enumerate(CALLS, 2):
            raw = json.dumps(call["arguments"], ensure_ascii=False)
            result.extend([
                {"type": "content_block_start", "index": index,
                 "content_block": {"type": "tool_use", "id": call["call_id"], "name": call["name"], "input": {}}},
                {"type": "content_block_delta", "index": index, "delta": {"type": "input_json_delta", "partial_json": raw[:4]}},
                {"type": "content_block_delta", "index": index, "delta": {"type": "input_json_delta", "partial_json": raw[4:]}},
                {"type": "content_block_stop", "index": index},
            ])
        result += [{"type": "message_delta", "delta": {"stop_reason": "tool_use"}, "usage": {"output_tokens": 6}},
                   {"type": "message_stop"}]
        return result
    return [
        {"id": "tool-generation", "model": "offline", "choices": [{"index": 0, "delta": {"role": "assistant", "reasoning_content": "think ", "content": None}}]},
        {"choices": [{"index": 0, "delta": {"reasoning_content": "more", "content": "working"}}]},
        {"choices": [{"index": 0, "delta": {"tool_calls": [
            {"index": 0, "id": "call-a", "type": "function", "function": {"name": "look", "arguments": '{"x": '}},
            {"index": 1, "id": "call-b", "type": "function", "function": {"name": "inspect", "arguments": '{"note": '}},
        ]}}]},
        {"choices": [{"index": 0, "delta": {"tool_calls": [
            {"index": 0, "function": {"name": "up", "arguments": "1}"}},
            {"id": "call-b", "function": {"arguments": '"继续"}'}},
        ]}}]},
        {"choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}]},
        {"choices": [], "usage": {"prompt_tokens": 20, "completion_tokens": 6}},
    ]


def item_full(shape):
    if shape == WireShape.GEMINI_INTERACTIONS:
        return {"id": "tool-generation", "model": "offline", "status": "requires_action",
                "steps": [{"type": "thought", "summary": [{"type": "text", "text": "think "}, {"type": "text", "text": "more"}],
                           "signature": "sig-finished"},
                          {"type": "model_output", "content": [{"type": "text", "text": "working"}]},
                          *({"type": "function_call", "id": call["call_id"], "name": call["name"], "arguments": call["arguments"]}
                            for call in CALLS)],
                "usage": {"total_input_tokens": 20, "total_output_tokens": 6}}
    return {"id": "tool-generation", "model": "offline", "status": "completed",
            "output": [{"type": "reasoning", "id": "reason-item", "summary": [{"type": "summary_text", "text": "think more"}],
                        "encrypted_content": "opaque-provider-evidence"},
                       {"type": "message", "id": "text-item", "role": "assistant", "status": "completed",
                        "content": [{"type": "output_text", "text": "working", "annotations": []}]},
                       *({"type": "function_call", "id": f"item-{index}", "call_id": call["call_id"], "name": call["name"],
                          "arguments": json.dumps(call["arguments"], ensure_ascii=False), "status": "completed"}
                         for index, call in enumerate(CALLS))],
            "usage": {"input_tokens": 20, "output_tokens": 6}}


def item_frames(shape):
    full = item_full(shape)
    if shape == WireShape.GEMINI_INTERACTIONS:
        result = [{"event_type": "interaction.created", "interaction": {"id": "tool-generation", "model": "offline",
                   "status": "in_progress", "usage": {"total_input_tokens": 20}}},
                  {"event_type": "step.start", "index": 0, "step": {"type": "thought"}},
                  {"event_type": "step.delta", "index": 0, "delta": {"type": "thought_summary", "content": {"type": "text", "text": "think "}}},
                  {"event_type": "step.delta", "index": 0, "delta": {"type": "thought_summary", "content": {"type": "text", "text": "more"}}},
                  {"event_type": "step.delta", "index": 0, "delta": {"type": "thought_signature", "signature": "sig-finished"}},
                  {"event_type": "step.stop", "index": 0},
                  {"event_type": "step.start", "index": 1, "step": {"type": "model_output"}},
                  {"event_type": "step.delta", "index": 1, "delta": {"type": "text", "text": "working"}},
                  {"event_type": "step.stop", "index": 1}]
        for index, call in enumerate(CALLS, 2):
            raw = json.dumps(call["arguments"], ensure_ascii=False)
            result.extend([
                {"event_type": "step.start", "index": index, "step": {"type": "function_call", "id": call["call_id"], "name": call["name"]}},
                {"event_type": "step.delta", "index": index, "delta": {"type": "arguments_delta", "arguments": raw[:4]}},
                {"event_type": "step.delta", "index": index, "delta": {"type": "arguments_delta", "arguments": raw[4:]}},
                {"event_type": "step.stop", "index": index},
            ])
        full["usage"] = {"total_output_tokens": 6}
        return result + [{"event_type": "interaction.completed", "interaction": full}]
    result = [{"type": "response.created", "response": {"id": "tool-generation", "model": "offline", "status": "in_progress",
               "output": [], "usage": {"input_tokens": 20}}}]
    items = full["output"]
    for index, item in enumerate(items):
        prefix = {"output_index": index, "item_id": item["id"]}
        if item["type"] == "reasoning":
            part = item["summary"][0]; block = {**prefix, "summary_index": 0}
            result.extend([
                {"type": "response.output_item.added", "output_index": index, "item": {"type": "reasoning", "id": item["id"], "summary": []}},
                {"type": "response.reasoning_summary_part.added", **block, "part": {**part, "text": ""}},
                {"type": "response.reasoning_summary_text.delta", **block, "delta": "think "},
                {"type": "response.reasoning_summary_text.delta", **block, "delta": "more"},
                {"type": "response.reasoning_summary_text.done", **block, "text": "think more"},
                {"type": "response.reasoning_summary_part.done", **block, "part": part},
            ])
        elif item["type"] == "message":
            part = item["content"][0]; block = {**prefix, "content_index": 0}
            result.extend([
                {"type": "response.output_item.added", "output_index": index, "item": {**item, "status": "in_progress", "content": []}},
                {"type": "response.content_part.added", **block, "part": {**part, "text": ""}},
                {"type": "response.output_text.delta", **block, "delta": "working"},
                {"type": "response.output_text.done", **block, "text": "working"},
                {"type": "response.content_part.done", **block, "part": part},
            ])
        else:
            raw = item["arguments"]
            result.extend([
                {"type": "response.output_item.added", "output_index": index, "item": {**item, "status": "in_progress", "arguments": ""}},
                {"type": "response.function_call_arguments.delta", **prefix, "delta": raw[:4]},
                {"type": "response.function_call_arguments.delta", **prefix, "delta": raw[4:]},
                {"type": "response.function_call_arguments.done", **prefix, "arguments": raw},
            ])
        result.append({"type": "response.output_item.done", **prefix, "item": item})
    full["usage"] = {"output_tokens": 6}
    return result + [{"type": "response.completed", "response": full}]


def follow_response(shape):
    if shape == WireShape.GEMINI_INTERACTIONS:
        return {"status": "completed", "steps": [{"type": "model_output", "content": [{"type": "text", "text": "done"}]}]}
    if shape == WireShape.OPENAI_RESPONSE:
        return {"status": "completed", "output": [{"type": "message", "role": "assistant", "content": [{"type": "output_text", "text": "done"}]}]}
    if shape == WireShape.ANTHROPIC_MESSAGES:
        return {"role": "assistant", "content": [{"type": "text", "text": "done"}], "stop_reason": "end_turn"}
    return {"choices": [{"message": {"role": "assistant", "content": "done"}, "finish_reason": "stop"}]}


@pytest.fixture
def build():
    if not (root := os.environ.get("PAL_NATIVE_MODEL_BUILD")):
        pytest.skip("native model module build not supplied")
    return Path(root).resolve()


@pytest.mark.parametrize("shape,case", [
    (shape, case) for shape in WireShape
    for case in ("success", "nonstream", "json", "cancel_queued", "arguments_malformed", "identity_malformed", "refused")
] + [(shape, "success_extensions") for shape in WireShape if shape != WireShape.OPENAI_RESPONSE
] + [(WireShape.OPENAI_COMPLETION, "length"), (WireShape.ANTHROPIC_MESSAGES, "signature_malformed"),
     (WireShape.ANTHROPIC_MESSAGES, "truncated_malformed"), (WireShape.OPENAI_RESPONSE, "final_item_malformed"),
     (WireShape.GEMINI_INTERACTIONS, "final_item_malformed"), (WireShape.ANTHROPIC_MESSAGES, "redacted"),
     (WireShape.OPENAI_RESPONSE, "opaque_only"), (WireShape.GEMINI_INTERACTIONS, "opaque_only")])
def test_native_tool_round(build, shape, case):
    anthropic = shape == WireShape.ANTHROPIC_MESSAGES
    completion = shape == WireShape.OPENAI_COMPLETION
    gemini = shape == WireShape.GEMINI_INTERACTIONS
    item_shape = not (anthropic or completion)
    seen = []
    release = threading.Event()
    observed_frames = []
    req = tool_request()
    if case == "refused":
        # A provider-specific reasoning value without its signed/native
        # replay must not be synthesized into an outbound request.
        req = replace(req, messages=(*req.messages,
            LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("unbound reasoning"),), message_id="unbound")))

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            assert self.headers["X-Arbitrary"] == "one"
            if case in {"json", "nonstream", "redacted", "opaque_only"} or len(seen) > 1:
                value = (item_full(shape) if item_shape else full_response(anthropic)) if len(seen) == 1 else follow_response(shape)
                if len(seen) == 1:
                    if case == "redacted":
                        value["content"][0] = {"type": "redacted_thinking", "data": "opaque-provider-block"}
                    elif case == "opaque_only":
                        value["steps" if gemini else "output"][0].pop("summary")
                    observed_frames.append(value)
                data = json.dumps(value, ensure_ascii=False).encode()
                self.send_response(200); self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data))); self.end_headers()
                self.wfile.write(data); return
            assert body.get("stream") and self.headers["Accept"] == "text/event-stream"
            frames = item_frames(shape) if item_shape else event_frames(anthropic)
            if case == "success_extensions":
                # Empty unknown delta features remain harmless, while replay
                # retains Completion's admitted extras (including null).
                if completion:
                    frames[0]["choices"][0]["delta"].update(
                        {"extension_array": [], "extension_null": None,
                         "extension_object": {}})
                    frames[1]["choices"][0]["delta"]["extension_array"] = []
                else:
                    for event in frames:
                        if isinstance(event.get("delta"), dict):
                            event["delta"].update(
                                {"extension_array": [], "extension_null": None,
                                 "extension_object": {}})
                for event in frames:
                    event["uninterpreted_envelope"] = {"nested": [None, True, {"value": "🌱"}]}
                # The field-name matcher must not rely on insertion order.
                frames = [dict(reversed(tuple(event.items()))) for event in frames]
            elif case == "arguments_malformed":
                if gemini:
                    deltas = [f for f in frames if f.get("delta", {}).get("type") == "arguments_delta"]
                    deltas[0]["delta"]["arguments"], deltas[1]["delta"]["arguments"] = '{"x": 1, "x":', '2}'
                elif shape == WireShape.OPENAI_RESPONSE:
                    deltas = [f for f in frames if f.get("type") == "response.function_call_arguments.delta"]
                    deltas[0]["delta"], deltas[1]["delta"] = '{"x": 1, "x":', '2}'
                elif anthropic:
                    deltas = [f["delta"] for f in frames if f.get("delta", {}).get("type") == "input_json_delta"]
                    deltas[0]["partial_json"], deltas[1]["partial_json"] = '{"x": 1, "x":', '2}'
                else:
                    frames[3]["choices"][0]["delta"]["tool_calls"][0]["function"]["arguments"] = '1, "x": 2}'
            elif case == "identity_malformed":
                if gemini:
                    calls = [f["step"] for f in frames if f.get("event_type") == "step.start" and f["step"]["type"] == "function_call"]
                    calls[1]["id"] = "call-a"
                elif shape == WireShape.OPENAI_RESPONSE:
                    delta = next(f for f in frames if f.get("type") == "response.function_call_arguments.delta")
                    delta["item_id"] = "changed-item"
                elif anthropic:
                    calls = [f["content_block"] for f in frames if f.get("content_block", {}).get("type") == "tool_use"]
                    calls[1]["id"] = "call-a"
                else:
                    frames[3]["choices"][0]["delta"]["tool_calls"][0]["id"] = "changed-id"
            elif case == "signature_malformed":
                frames = [frame for frame in frames if frame.get("delta", {}).get("type") != "signature_delta"]
            elif case == "truncated_malformed":
                # Stop after the first tool argument fragment, before block closure.
                index = next(i for i, f in enumerate(frames) if f.get("delta", {}).get("type") == "input_json_delta")
                frames = frames[:index + 1]
            elif case == "length":
                frames[3]["choices"][0]["delta"]["tool_calls"][0]["function"]["arguments"] = '1'
                frames[4]["choices"][0]["finish_reason"] = "length"
            elif case == "final_item_malformed":
                if gemini:
                    frames[-1]["interaction"]["steps"][-1]["arguments"] = {"changed": True}
                else:
                    frames[-1]["response"] = deepcopy(frames[-1]["response"])
                    frames[-1]["response"]["output"][-1]["arguments"] = '{"changed":true}'
            observed_frames.extend(frames)
            data = [f"data: {json.dumps(frame, ensure_ascii=False)}\n\n".encode() for frame in frames]
            if completion:
                data.append(b"data: [DONE]\n\n")
            hold = case != "truncated_malformed"
            self.send_response(200); self.send_header("Content-Type", "text/event-stream")
            if hold:
                self.send_header("Transfer-Encoding", "chunked")
            else:
                self.send_header("Content-Length", str(sum(map(len, data))))
            self.end_headers()
            try:
                for frame in data:
                    for i in range(0, len(frame), 19):
                        part = frame[i:i+19]
                        self.wfile.write(f"{len(part):x}\r\n".encode() + part + b"\r\n" if hold else part)
                    self.wfile.flush()
                if hold:
                    release.wait(12); self.wfile.write(b"0\r\n\r\n")
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
    try:
        result = subprocess.run([str(build / "native_model_tool_driver"), str(build / f"pal_model_{shape.value}.so"),
                                 shape.value, f"http://127.0.0.1:{server.server_port}/v1",
                                 "success" if case == "success_extensions" else case],
                                input=json.dumps(request_to_payload(req)), text=True, capture_output=True, timeout=15)
        assert result.returncode == 0, (result.stdout, result.stderr)
        output = json.loads(result.stdout)
        if case == "refused":
            assert not seen and output["response"] is None
            return
        codec = codec_for_shape(shape)
        context = ShapeContext(shape, "endpoint", "offline")
        wanted = codec.encode(req, context).payload
        if case != "nonstream":
            wanted["stream"] = True
            if completion:
                wanted["stream_options"] = {"include_usage": True}
        assert seen[0] == wanted
        if case == "cancel_queued":
            assert output["response"] is None and len(seen) == 1
            assert [o["tool"] for o in output["observations"] if "tool" in o] == list(CALLS[:1])
            # The call's same-frame queued receipt, and all later calls,
            # are withdrawn on cancellation.
            assert not any(o.get("commit", {}).get("kind") == "tool_call" for o in output["observations"])
            return
        if case.endswith("_malformed"):
            assert output["response"] is None and len(seen) == 1
            if case == "arguments_malformed":
                assert not any("tool" in o for o in output["observations"])
            return
        response = output["response"]
        if case == "length":
            assert len(seen) == 2 and response["finish_reason"] == "length"
            assert seen[1]["messages"][-1] == response["message"]["replay"]["payload"]["message"]
            assert "tool_calls" not in seen[1]["messages"][-1]
            assert not any(part["kind"] == "tool_call" for part in response["message"]["parts"])
            assert "tool_calls" in response["message"]["replay"]["source_payload"]["message"]
            assert "tool_calls" not in response["message"]["replay"]["payload"]["message"]
            assert not any("tool" in o for o in output["observations"])
            return
        assert len(seen) == 2 and response["finish_reason"] == "tool_calls"
        reference = response_to_payload(list(codec.decode(
            [_JSONFrame(i, frame) for i, frame in enumerate(observed_frames)], context))[-1].response)
        if anthropic or gemini:
            local = reference["message"]["message_id"]
            for commit in reference["message"]["metadata"]["committed_items"]:
                commit["item_id"] = commit["item_id"].replace(local + ":", "tool-message:", 1)
        for field in ("parts", "replay", "state", "metadata"):
            assert response["message"][field] == reference["message"][field]
        for field in ("input_tokens", "output_tokens", "input_accounting"):
            assert response["usage"][field] == reference["usage"][field]
        follow = response_from_payload(response)
        next_req = replace(req, messages=(*req.messages, follow.message,
            LLMMessageIR(MessageRole.TOOL, tuple(ToolResultIR(call.call_id, call.name, "offline result") for call in follow.message.tool_calls),
                         message_id="results")))
        assert seen[1] == codec.encode(next_req, context).payload
        if case in {"json", "nonstream", "redacted", "opaque_only"}:
            assert not output["observations"]
        else:
            assert [o["tool"] for o in output["observations"] if "tool" in o] == list(CALLS)
            assert [o["reasoning"] for o in output["observations"] if "reasoning" in o] == ["think ", "more"]
            if not completion:
                assert [o["commit"]["call_id"] for o in output["observations"] if o.get("commit", {}).get("kind") == "tool_call"] == ["call-a", "call-b"]
    finally:
        release.set(); server.shutdown(); server.server_close(); thread.join(2)


from tests.test_native_live_bridge import native_module  # noqa: E402,F401


@pytest.mark.parametrize("shape", list(WireShape))
def test_host_preview_pins_match_streamed_shape_parts(native_module, shape, monkeypatch):
    from pal.llm.ir import NativePreviewParts, NativeReplayPayload, NativeTerminalParts, TextPartIR
    from pal.llm.native_model_service import (
        NativeActivity, NativeComplete, NativeEndpointConfig, NativeItem,
        NativeModelHost, NativeReasoning, NativeText, NativeTool, read_native_preview,
    )

    if not getattr(native_module, "MODEL_RESPONSE_PIN_ENABLED", False):
        pytest.skip("typed native model response/preview required")
    text_reads = []
    if hasattr(native_module, "read_response_text"):
        raw_terminal = []
        interpret = NativeModelHost._observation

        def observe(value):
            if value[0] in (14, 15):
                raw_terminal.append(value[1])
            return interpret(value)

        monkeypatch.setattr(NativeModelHost, "_observation", staticmethod(observe))
        original_read = native_module.read_response_text

        def read_text(pin, reasoning, extent):
            text_reads.append(reasoning)
            return original_read(pin, reasoning, extent)

        monkeypatch.setattr(native_module, "read_response_text", read_text)
    completion = shape == WireShape.OPENAI_COMPLETION
    anthropic = shape == WireShape.ANTHROPIC_MESSAGES
    frames = event_frames(anthropic) if completion or anthropic else item_frames(shape)
    if anthropic:
        arguments = {"键\0": [None, True, False, -9223372036854775808, 18446744073709551615,
                              -0.0, 1.25, {"note": "继续\0🙂"}]}
        deltas = [frame["delta"] for frame in frames if frame.get("index") == 2
                  and frame.get("delta", {}).get("type") == "input_json_delta"]
        raw = json.dumps(arguments, ensure_ascii=False)
        deltas[0]["partial_json"], deltas[1]["partial_json"] = raw[:8], raw[8:]
    wire = b"".join(f"data: {json.dumps(frame, ensure_ascii=False)}\n\n".encode() for frame in frames)
    if completion:
        wire += b"data: [DONE]\n\n"

    received = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            received.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(wire)))
            self.end_headers()
            self.wfile.write(wire)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    expected, snapshots, calls, commitments = [], [], [], []
    try:
        config = NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                      shape.value, "preview", direct=True)
        host.mount(config)
        req = tool_request()
        if getattr(native_module, "FROZEN_MODEL_TOOLS_ENABLED", False):
            from pal.shared.json_values import thaw_json
            from pal.shared.tool_protocol import NativeFrozenTools
            tools = tuple(sorted(req.tools, key=lambda tool: tool.name))
            rows = tuple((tool.name, "schema", json.dumps({"type": "function", "function": {
                "name": tool.name, "description": tool.description, "input_schema": thaw_json(tool.input_schema),
            }})) for tool in tools)
            status, diagnostic, pin = native_module.FrozenToolSurface(rows).model_tools()
            assert status == 0 and pin is not None, diagnostic
            req = replace(req, tools=tools, native_tools=NativeFrozenTools(tools, pin))
        receipt = host.generate("endpoint", req, "tool-message", stream=True, timeout_ms=3000)
        for _ in range(200):
            observation = host.next(receipt.stream_id)
            if isinstance(observation, NativeActivity):
                continue
            if isinstance(observation, NativeComplete):
                terminal = observation.response
                assert terminal.message.native_response_pin is not None
                assert terminal.message.has_certified_native_replay
                assert type(terminal.message.parts) is NativeTerminalParts
                assert not terminal.message.parts.materialized
                assert type(terminal.message.replay.payload) is NativeReplayPayload
                assert not terminal.message.replay.payload.materialized
                host.close_stream(receipt.stream_id)
                break
            if isinstance(observation, NativeText):
                if expected and isinstance(expected[-1], TextPartIR):
                    expected[-1] = TextPartIR(expected[-1].text + observation.text)
                else:
                    expected.append(TextPartIR(observation.text))
            elif isinstance(observation, NativeReasoning):
                if expected and isinstance(expected[-1], ReasoningPartIR) and expected[-1].redacted == observation.redacted:
                    expected[-1] = ReasoningPartIR(expected[-1].text + observation.text, observation.redacted)
                else:
                    expected.append(ReasoningPartIR(observation.text, observation.redacted))
            elif isinstance(observation, NativeTool):
                calls.append(observation.call)
                expected.append(observation.call)
            elif isinstance(observation, NativeItem):
                commitments.append(observation.item_id)
                if observation.tool_call_id is not None:
                    assert observation.tool_call_id in {call.call_id for call in calls}
            else:
                raise AssertionError(f"unexpected observation: {observation}")
            assert observation.pin is not None and observation.preview is not None
            preview = NativePreviewParts(observation.preview, read_native_preview)
            assert preview.receipt.sequence == len(snapshots) + 1
            assert len(preview) == len(expected) and not preview.materialized
            snapshots.append((preview, tuple(expected)))
        else:
            raise AssertionError("native tool stream did not complete")
        wanted = codec_for_shape(shape).encode(req, ShapeContext(shape, "endpoint", "offline")).payload
        wanted["stream"] = True
        if completion:
            wanted["stream_options"] = {"include_usage": True}
        assert received == [wanted]
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)

    assert len(snapshots) >= 5
    assert [call.call_id for call in calls] == ["call-a", "call-b"]
    parts = terminal.message.parts
    assert type(parts) is NativeTerminalParts and not parts.materialized
    assert "NativeTerminalParts" in repr(parts) and not parts.materialized
    assert len(parts) == len(expected)
    assert terminal.message.tool_call_ids == ("call-a", "call-b") and terminal.message.has_tool_calls
    assert text_reads == []
    answer = "".join(p.text for p in expected if isinstance(p, TextPartIR))
    reasoning = "".join(p.text for p in expected if isinstance(p, ReasoningPartIR))
    if getattr(native_module, "TERMINAL_ANSWER_CLASSIFICATION_ENABLED", False):
        assert terminal.message.has_nonblank_answer == bool(answer.strip())
        assert text_reads == []
    assert terminal.message.text == answer
    assert terminal.message.text == answer
    if hasattr(native_module, "read_response_text"):
        assert text_reads == [False]
    assert terminal.message.reasoning_text == reasoning
    assert terminal.message.reasoning_text == reasoning
    if hasattr(native_module, "read_response_text"):
        assert text_reads == [False, True]
        raw, handle, identity, indexed = raw_terminal.pop()
        count, answer_bytes, reasoning_bytes, locators = indexed[:4]
        if getattr(native_module, "TERMINAL_ANSWER_CLASSIFICATION_ENABLED", False):
            from pal.llm.transport_contracts import LLMTransportError
            assert indexed[4] is bool(answer.strip())
            old = interpret((14, (raw, handle, identity, indexed[:4])))
            assert old.response.message.has_nonblank_answer == bool(answer.strip())
            with pytest.raises(LLMTransportError, match="answer classification"):
                interpret((15, (raw, handle, identity, (*indexed[:4], None))))
        assert answer_bytes == len(answer.encode()) and reasoning_bytes == len(reasoning.encode())
        eager = interpret((5, (raw, handle, identity, (count, answer, reasoning, locators))))
        assert eager.response.message.text == answer and eager.response.message.reasoning_text == reasoning
        with pytest.raises(ValueError, match="terminal text extent"):
            interpret((14, (raw, handle, identity, (count, True, reasoning_bytes, locators))))
        with pytest.raises(ValueError, match="terminal parts receipt"):
            interpret((5, (raw, handle, identity, (count, answer_bytes, reasoning_bytes, locators))))
        pin = terminal.message.native_response_pin
        assert original_read(pin.handle, False, len(answer.encode()) + 1)[0] != 0
        assert original_read(None, True, 0)[0] != 0
        assert original_read(pin.handle, 1, 0)[0] != 0
    assert parts.call_view.materialized_count == 0
    if getattr(native_module, "NATIVE_BATCH_PIN_ENABLED", False):
        import asyncio
        from tests.legacy_host.native_bridge import NativeResidentBridge
        from tests.test_native_live_bridge import AsyncOwner, until

        async def run_batch(typed=None, stale=False):
            class PinOwner(AsyncOwner):
                async def execute_effect(self, operation, args):
                    if operation == "accept" and not any(op == "accept" for op, _ in self.operations):
                        self.operations.append((operation, args))
                        if typed is not None:
                            return {"status": "ok", "kind": "native_accepted", "reference": "999" if stale else args[4],
                                    "response_pin": terminal.message.native_response_pin, "stream_active": False}
                        return {"status": "ok", "kind": "native_batch", "batch": "90",
                                "response_pin": terminal.message.native_response_pin, "mid_text": "91"}
                    return await super().execute_effect(operation, args)

            owner = PinOwner()
            bridge = NativeResidentBridge(owner)
            if typed is not None:
                bridge._typed_notices = typed
            try:
                assert bridge.post_user("batch", "offline", "binding") == "queued"
                await until(bridge, lambda snapshot: snapshot["phase"] == "idle" and bool(owner.operations))
                if stale:
                    assert not any(op in {"present_update", "invoke", "reply"} for op, _ in owner.operations)
                    assert owner.operations[-1][1][-2:] == ["aborted", "fault:schema:accept"]
                    return
                if typed is not None:
                    delivered, = (args[-1] for op, args in owner.operations if op == "present_update")
                    if typed:
                        handle, size = delivered
                        assert native_module.read_accepted_output(handle, size, False) == (0, "", answer, "tool_calls")
                    else:
                        assert delivered == [answer, "tool_calls"]
                assert [args[-1] for op, args in owner.operations if op == "invoke"] == ["call-a", "call-b"]
                assert [op for op, _ in owner.operations] == ["open", "preflight", "generate", "accept",
                    "present_update", "invoke", "invoke", "seal_round", "preflight", "generate", "accept",
                    "seal_round", "reply", "close_turn"]
            finally:
                assert (await asyncio.wait_for(bridge.close(), 5))["clean"] is (not stale)
        asyncio.run(run_batch())
        if getattr(native_module, "NATIVE_ACCEPTED_OUTPUT_ENABLED", False):
            asyncio.run(run_batch(typed=True))
            asyncio.run(run_batch(typed=False))
            asyncio.run(run_batch(typed=True, stale=True))
        assert not parts.materialized and parts.call_view.materialized_count == 0
    if hasattr(native_module, "read_response_tool_value"):
        pin = terminal.message.native_response_pin
        locator = parts.receipt.calls[0]
        legacy = json.loads(native_module.read_response_tool_call(pin.handle, locator.part_index, locator.call_id)[2])
        fields = pin.read_tool_value(locator.part_index, locator.call_id)
        assert fields == (legacy["name"], legacy["arguments"])
        if anthropic:
            assert json.dumps(fields[1], ensure_ascii=False) == json.dumps(arguments, ensure_ascii=False)
            fields[1].clear()
            assert pin.read_tool_value(locator.part_index, locator.call_id)[1] == arguments
        with pytest.raises(RuntimeError, match="identity changed"):
            pin.read_tool_value(locator.part_index, "other-call")
        with pytest.raises(RuntimeError, match="locator"):
            pin.read_tool_value(terminal.message.parts.receipt.part_count, locator.call_id)
        import pal.foundation.native_ir_pin as pins
        with monkeypatch.context() as patch:
            patch.setattr(pins, "_tool_value_reader", lambda: None)
            assert pin.read_tool_value(locator.part_index, locator.call_id) == (legacy["name"], legacy["arguments"])
    assert parts.call_view[0] == calls[0]
    assert parts.call_view.materialized_count == 1 and not parts.materialized
    assert native_module.read_response_tool_call(terminal.message.native_response_pin.handle,
        parts.receipt.calls[0].part_index, "wrong")[0] != 0
    assert tuple(parts) == tuple(expected) and parts.materialized
    if not completion:
        assert commitments
    for preview, parts in snapshots:
        assert not preview.materialized
        assert tuple(preview) == parts
    from pal.foundation.fd_lease import _require_detached_value
    _require_detached_value(terminal.message)
    assert not terminal.message.replay.payload.materialized
    assert "NativeReplayPayload" in repr(terminal.message.replay.payload)
    assert not terminal.message.replay.payload.materialized
    assert native_module.read_response_replay(terminal.message.native_response_pin.handle, True)[0] != 0
    if hasattr(native_module, "response_replay_contains"):
        from pal.llm.compaction import is_native_window
        payload = terminal.message.replay.payload
        assert not is_native_window(terminal.message)
        assert "missing\0field" not in payload and "不存在" not in payload and "\ud800" not in payload
        assert not payload.materialized
        with pytest.raises(RuntimeError, match="missing native response replay source"):
            terminal.message.native_response_pin.response_replay_contains(True, "field")
        with monkeypatch.context() as patch:
            patch.setattr(native_module, "response_replay_contains", lambda *_: (1, "broken", None))
            with pytest.raises(RuntimeError, match="broken"):
                is_native_window(terminal.message)
        legacy_view = NativeReplayPayload(payload.receipt, False)
        with monkeypatch.context() as patch:
            patch.delattr(native_module, "response_replay_contains")
            assert "absent" not in legacy_view and legacy_view.materialized
        with pytest.raises(TypeError):
            [] in legacy_view
        assert not payload.materialized
    replay = response_to_payload(terminal)["message"]["replay"]
    context = ShapeContext(shape, "endpoint", "offline")
    reference = response_to_payload(list(codec_for_shape(shape).decode(
        [_JSONFrame(i, frame) for i, frame in enumerate(frames)], context))[-1].response)
    assert replay == reference["message"]["replay"]
    assert terminal.message.replay.payload.materialized
    from pal.llm.context_budget import message_fingerprint
    portable_message = response_from_payload(response_to_payload(terminal)).message
    assert message_fingerprint(terminal.message) == message_fingerprint(portable_message)
    authored_no_replay = replace(terminal.message, replay=None)
    assert message_fingerprint(authored_no_replay) == message_fingerprint(replace(portable_message, replay=None))
    rebound = replace(terminal.message.replay, endpoint_id="other")
    from pal.llm.ir import NativeReplayPayload
    assert type(rebound.payload) is not NativeReplayPayload and rebound.payload == terminal.message.replay.payload
    authored_rebind = replace(terminal.message, replay=rebound)
    assert authored_rebind.native_response_pin is None and not authored_rebind.has_certified_native_replay
    altered = replace(terminal.message, message_id="authored")
    assert altered.native_response_pin is None and not altered.has_certified_native_replay


@pytest.mark.parametrize("case", ["completion_length_source", "gemini_missing_arguments", "gemini_null_arguments"])
def test_native_terminal_replay_proof_preserves_source_evidence(native_module, case):
    from pal.llm.ir import NativeReplayPayload
    from pal.llm.native_model_service import NativeActivity, NativeComplete, NativeEndpointConfig, NativeModelHost
    from pal.llm.replay_acceptance import bind_accepted_replay
    from pal.llm.response_blocks import materialize_replay
    from pal.shared.json_values import thaw_json

    if case == "completion_length_source":
        shape = WireShape.OPENAI_COMPLETION
        frames = event_frames(False)
        frames[3]["choices"][0]["delta"]["tool_calls"][0]["function"]["arguments"] = "1"
        frames[4]["choices"][0]["finish_reason"] = "length"
        wire = b"".join(f"data: {json.dumps(frame)}\n\n".encode() for frame in frames) + b"data: [DONE]\n\n"
        content_type = "text/event-stream"
    else:
        shape = WireShape.GEMINI_INTERACTIONS
        step = {"type": "function_call", "id": "call-a", "name": "lookup"}
        if case == "gemini_null_arguments":
            step["arguments"] = None
        wire = json.dumps({"id": "g", "status": "requires_action", "steps": [step]}).encode()
        content_type = "application/json"

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(wire)))
            self.end_headers()
            self.wfile.write(wire)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        host.mount(NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                       shape.value, "terminal-proof", direct=True))
        stream = host.generate("endpoint", tool_request(), "assistant", stream=case == "completion_length_source", timeout_ms=3000)
        for _ in range(200):
            observation = host.next(stream.stream_id)
            if isinstance(observation, NativeComplete):
                terminal = observation.response
                host.close_stream(stream.stream_id)
                break
        else:
            raise AssertionError("native terminal not received")
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)

    message = terminal.message
    replay = message.replay
    assert replay is not None and message.native_response_pin is not None
    if hasattr(native_module, "response_replay_contains"):
        for source, mapping in ((False, replay.payload), (True, replay.source_payload)):
            assert not mapping.materialized
            reference_keys = json.loads(message.native_response_pin.read_response_replay(source)).keys()
            assert all(key in mapping for key in reference_keys)
            assert "absent" not in mapping and not mapping.materialized
    if case == "completion_length_source":
        assert message.has_certified_native_replay
        assert type(replay.payload) is NativeReplayPayload and type(replay.source_payload) is NativeReplayPayload
        assert not replay.payload.materialized and not replay.source_payload.materialized
        source = thaw_json(replay.source_payload)
        assert "tool_calls" in source["message"] and not replay.payload.materialized
        assert "tool_calls" not in thaw_json(replay.payload)["message"]
    else:
        # Missing Gemini arguments are normalized by the shape itself,
        # retaining the exact original input as source evidence.
        assert message.has_certified_native_replay
        assert type(replay.payload) is NativeReplayPayload and type(replay.source_payload) is NativeReplayPayload
        assert not replay.payload.materialized and not replay.source_payload.materialized
        # Compare the previous native draft + Python acceptance, which
        # preserves raw missing/null wire arguments as source. The bare
        # portable decoder normalizes missing arguments without source
        # evidence and refuses explicit null; those preexisting differences
        # are not hidden by changing the accepted native result.
        from pal.llm.ir import ReplayEnvelope
        from pal.llm.decode_contracts import ShapeDecodeError
        if case == "gemini_null_arguments":
            with pytest.raises(ShapeDecodeError):
                list(codec_for_shape(shape).decode(
                    [_JSONFrame(0, json.loads(wire))], ShapeContext(shape, "endpoint", "offline")))
        else:
            portable = list(codec_for_shape(shape).decode(
                [_JSONFrame(0, json.loads(wire))], ShapeContext(shape, "endpoint", "offline")))[-1].response.message
            assert thaw_json(replay.payload) == thaw_json(portable.replay.payload)
        reference = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("call-a", "lookup", {}),),
            message_id="assistant", replay=ReplayEnvelope(shape, "endpoint", "offline",
            {"steps": json.loads(wire)["steps"]}))
        accepted = bind_accepted_replay(reference, materialize_replay(reference.replay, reference.tool_calls), provider_id="fixture")
        assert thaw_json(replay.payload) == thaw_json(accepted.replay.payload)
        assert thaw_json(replay.source_payload) == thaw_json(accepted.replay.source_payload)
        assert replay.payload["steps"][0]["arguments"] == {}
        if case == "gemini_null_arguments":
            assert replay.source_payload["steps"][0]["arguments"] is None
        else:
            assert "arguments" not in replay.source_payload["steps"][0]
