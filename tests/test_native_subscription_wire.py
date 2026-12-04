"""Independent subscription wire-policy image, with a portable codec oracle."""
from dataclasses import replace

import pytest

from pal.llm.ir import LLMMessageIR, MessageRole, PromptRegionIR, TextPartIR
from pal.llm.native_model_service import NativeComplete, NativeEndpointConfig, NativeFailure, NativeModelError, NativeModelHost, SubmissionExtent
from pal.llm.shapes.base import _JSONFrame
from pal.llm.shapes.openai_response import OpenAIResponseCodec
from pal.shared.json_values import thaw_json
from pal.shared.tool_protocol import ToolResultIR
from tests.test_chatgpt_subscription import context, request
from tests.test_chatgpt_websocket import _completed
from tests.test_native_gemini_continuation import Loopback, exchange
from tests.test_native_live_bridge import native_module  # noqa: F401


def config(fixture, *, assembly="chatgpt_assembly", options=None):
    return NativeEndpointConfig("chatgpt", "account-model", fixture.url, "openai_response", "fixture",
        options=options if options is not None else {"send_temperature": True, "send_store": True, "send_include": True},
        direct=True, model_assembly=assembly)


def tool_reply(namespace="pal"):
    value = _completed()
    value["response"]["output"] = [{"type": "function_call", "id": "tool-item", "call_id": "c1",
                                    "name": "probe", "arguments": "{}", "namespace": namespace}]
    return value


def portable(request):
    return {**thaw_json(OpenAIResponseCodec().encode(request, context()).payload), "stream": True}


@pytest.mark.parametrize("frozen", [False, True])
@pytest.mark.parametrize("namespace", ["pal", None])
def test_subscription_request_and_namespace_replay_match_codec(native_module, frozen, namespace):
    fixture = Loopback([(200, tool_reply(namespace)), (200, _completed())], True)
    host = NativeModelHost(native_module)
    try:
        binding = config(fixture)
        authored = request()
        first = replace(authored, logical_scope_id="scope", messages=(
            replace(authored.messages[0], prompt_region=PromptRegionIR.STABLE_SYSTEM),
            replace(authored.messages[1], prompt_region=PromptRegionIR.ACTIVE_INPUT),
        ))
        reply, _ = exchange(host, binding, first, "r1", True)
        assert isinstance(reply, NativeComplete), reply
        oracle = list(OpenAIResponseCodec().decode([_JSONFrame(0, tool_reply(namespace))], context()))[-1].response
        assert reply.response.message.tool_calls == oracle.message.tool_calls
        assert thaw_json(reply.response.message.replay.payload) == thaw_json(oracle.message.replay.payload)
        assert reply.response.finish_reason == oracle.finish_reason
        second = replace(first, messages=(
            first.messages[0], replace(first.messages[1], prompt_region=PromptRegionIR.SETTLED_HISTORY),
            replace(reply.response.message, prompt_region=PromptRegionIR.SETTLED_HISTORY),
            LLMMessageIR(MessageRole.TOOL, (ToolResultIR("c1", "probe", "ok"),), prompt_region=PromptRegionIR.SETTLED_HISTORY),
            LLMMessageIR(MessageRole.USER, (TextPartIR("next"),), prompt_region=PromptRegionIR.ACTIVE_INPUT),
        ))
        done, _ = exchange(host, binding, second, "r2", True, freeze=len(second.messages)-1 if frozen else 0)
        assert isinstance(done, NativeComplete), done
        assert fixture.seen[0][0] == portable(first)
        assert fixture.seen[1][0] == portable(second)
        wire = fixture.seen[1][0]
        assert wire["input"][0]["role"] == "developer"
        assert wire["tools"][0]["type"] == "namespace" and wire["tools"][0]["name"] == "pal"
        assert wire["input"][2]["namespace"] == "pal"
        assert wire["store"] is False and "temperature" not in wire and "max_output_tokens" not in wire
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("assembly,reply", [
    ("chatgpt_assembly", tool_reply("untrusted")),
    ("chatgpt_assembly", {"type": "response.incomplete", "response": {"status": "incomplete", "output": []}}),
    ("chatgpt_assembly", _completed()["response"]),
    ("default_assembly", tool_reply("pal")),
])
def test_subscription_terminal_and_namespace_are_model_owned(native_module, assembly, reply):
    fixture = Loopback([(200, reply)], True)
    host = NativeModelHost(native_module)
    try:
        result, _ = exchange(host, config(fixture, assembly=assembly), request(), "r1", True)
        assert isinstance(result, NativeFailure), result
        assert result.extent is SubmissionExtent.SUBMITTED
        assert len(fixture.seen) == 1
    finally:
        host.close()
        fixture.close()


def test_subscription_nonstream_refuses_before_wire(native_module):
    fixture = Loopback([], False)
    host = NativeModelHost(native_module)
    try:
        with pytest.raises(NativeModelError) as failure:
            exchange(host, config(fixture), request(), "r", False)
        assert failure.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert not fixture.seen
    finally:
        host.close()
        fixture.close()



@pytest.mark.parametrize("foreign_at", [None, "added", "done", "terminal"])
@pytest.mark.parametrize("argument_delta", [False, True])
def test_subscription_stream_namespace_guard_at_every_boundary(native_module, foreign_at, argument_delta):
    complete = tool_reply("untrusted" if foreign_at == "terminal" else "pal")
    # The lower frame decoder may stage private tool observations, but no
    # terminal success can escape after any unbound namespace.
    closed = {**complete["response"]["output"][0], "namespace": "untrusted" if foreign_at == "done" else "pal"}
    opened = {**closed, "arguments": "", "namespace": "untrusted" if foreign_at == "added" else "pal"}
    frames = [
        {"type": "response.created", "response": {"id": "response-test", "status": "in_progress"}},
        {"type": "response.output_item.added", "output_index": 0, "item": opened},
        *([{"type": "response.function_call_arguments.delta", "output_index": 0, "delta": "{}"}] if argument_delta else []),
        {"type": "response.output_item.done", "output_index": 0, "item": closed},
        complete,
    ]
    fixture = Loopback([(200, frames)], True)
    host = NativeModelHost(native_module)
    try:
        result, _ = exchange(host, config(fixture), request(), "r1", True)
        if foreign_at is None:
            assert isinstance(result, NativeComplete), result
            assert result.response.message.tool_calls[0].name == "probe"
            assert thaw_json(result.response.message.replay.payload) == {"output": complete["response"]["output"]}
        else:
            assert isinstance(result, NativeFailure), result
            assert result.extent is SubmissionExtent.SUBMITTED
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("terminal", ["incomplete", "missing", "failed"])
def test_subscription_never_accepts_tool_without_successful_terminal(native_module, terminal):
    item = tool_reply()["response"]["output"][0]
    frames = [
        {"type": "response.created", "response": {"id": "response-test", "status": "in_progress"}},
        {"type": "response.output_item.added", "output_index": 0, "item": {**item, "arguments": ""}},
        {"type": "response.output_item.done", "output_index": 0, "item": item},
    ]
    if terminal != "missing":
        frames.append({"type": "response." + terminal, "response": {"status": terminal, "output": [item]}})
    fixture = Loopback([(200, frames)], True)
    host = NativeModelHost(native_module)
    try:
        result, _ = exchange(host, config(fixture), request(), "r", True)
        assert isinstance(result, NativeFailure), result
        assert result.extent is SubmissionExtent.SUBMITTED
    finally:
        host.close()
        fixture.close()
