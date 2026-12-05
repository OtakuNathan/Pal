#!/usr/bin/env python3
"""Run pinned official SDK accumulators on the imported offline test data.

Run with official SDK source checkout(s) and dependencies on PYTHONPATH;
no API client, network, credential, or tool execution is used. Tests in
ordinary CI consume the checked-in result, so SDK changes cannot silently
move the oracle. --check validates the strict source-version result.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
CORPUS = ROOT / "tests/fixtures/native_shape_sdk"
OUTPUT = CORPUS / "sdk_reference_outcomes.json"


def sse_frames(raw: bytes) -> list[dict[str, str]]:
    event = ""
    data: list[str] = []
    frames = []
    for line in raw.decode("utf-8").splitlines() + [""]:
        if not line:
            if data:
                frames.append({"event": event, "data": "\n".join(data)})
            event, data = "", []
        elif not line.startswith(":"):
            field, _, value = line.partition(":")
            value = value.removeprefix(" ")
            if field == "event":
                event = value
            elif field == "data":
                data.append(value)
    return frames


def strip_sdk_fields(value: Any) -> Any:
    if isinstance(value, dict):
        return {key: strip_sdk_fields(child) for key, child in value.items()
                if key not in {"parsed", "parsed_arguments", "parsed_output"}}
    if isinstance(value, list):
        return [strip_sdk_fields(child) for child in value]
    return value


def completion_reference(frames):
    from openai import LengthFinishReasonError
    from openai.types.chat import ChatCompletionChunk
    from openai.lib.streaming.chat import ChatCompletionStreamState

    state = ChatCompletionStreamState()
    try:
        for frame in frames:
            if frame["data"] != "[DONE]":
                state.handle_chunk(ChatCompletionChunk.model_validate_json(frame["data"]))
        value = state.get_final_completion()
        outcome = "completed"
    except LengthFinishReasonError as exc:
        # The SDK raises but preserves the authoritative truncated message.
        value = exc.completion
        outcome = "length"
    data = strip_sdk_fields(value.model_dump(mode="json", exclude_unset=True))
    return {"outcome": outcome, "choices": data["choices"], "usage": data.get("usage")}


def anthropic_reference(frames):
    from anthropic.types.raw_message_stream_event import RawMessageStreamEvent
    from anthropic.lib.streaming._messages import accumulate_event
    from pydantic import TypeAdapter

    adapter = TypeAdapter(RawMessageStreamEvent)
    snapshot = None
    buffers: dict[int, bytes] = {}
    for frame in frames:
        value = json.loads(frame["data"])
        if value["type"] in ("ping", "future_event"):
            continue
        # Official SDK pass-through test includes an orphan block-stop
        # before the initial message, which does not mutate its snapshot.
        if snapshot is None and value["type"] != "message_start":
            continue
        event = adapter.validate_python(value)
        snapshot = accumulate_event(event=event, current_snapshot=snapshot, json_bufs=buffers)
    if snapshot is None:
        return {"outcome": "no_message"}
    data = strip_sdk_fields(snapshot.model_dump(mode="json", exclude_unset=True))
    return {"outcome": "completed", "message": data}


def responses_reference(frames):
    from openai import omit, _models
    from openai.lib.streaming.responses import _responses

    state = _responses.ResponseStreamState(input_tools=omit, text_format=omit)
    terminal = None
    for raw in frames:
        # Match the SDK's non-strict wire event construction used by the
        # upstream tests, not a new Pydantic strictness policy.
        event = _models.construct_type(type_=_responses.RawResponseStreamEvent, value=raw)
        for emitted in state.handle_event(event):
            if emitted.type == "response.completed":
                terminal = emitted.response
    if terminal is None:
        return {"outcome": "no_terminal"}
    return {"outcome": "completed",
            "response": strip_sdk_fields(terminal.model_dump(mode="json", exclude_unset=True)),
            "output_text": terminal.output_text}


def gemini_reference(frames):
    from google.genai import interactions
    from pydantic import TypeAdapter, ValidationError

    adapter = TypeAdapter(interactions.InteractionSSEEvent)
    records = []
    for frame in frames:
        try:
            event = adapter.validate_python(frame["payload"])
            records.append({"status": "typed", "class": type(event).__name__,
                            "wire": event.model_dump(mode="json", exclude_unset=True)})
        except ValidationError:
            records.append({"status": "rejected", "event_type": frame["payload"].get("event_type")})
    return records



def receipt_edge_cases():
    """Synthetic variations derived from official accumulator semantics.

    Not upstream raw recordings; each is submitted to the exact SDK parser
    and accumulator. No request, model call or tool execution is involved.
    """
    header = {"id": "fixture", "model": "fixture", "created": 1, "object": "chat.completion.chunk"}
    def chunk(delta, finish=None):
        return {**header, "choices": [{"index": 0, "delta": delta, "finish_reason": finish}]}

    completion = [
        chunk({"role": "assistant", "tool_calls": [{"index": 0, "id": "call-fixture", "type": "function",
                                                  "function": {"name": "echo", "arguments": "{"}}]}),
        chunk({"tool_calls": [{"index": 0, "function": {"name": "echo", "arguments": "}"}}]}),
        chunk({}, "tool_calls"),
    ]
    anthropic = [
        {"type": "message_start", "message": {"type": "message", "id": "fixture", "model": "fixture",
            "role": "assistant", "content": [], "usage": {"input_tokens": 5, "output_tokens": 0}}},
        {"type": "content_block_start", "index": 0,
         "content_block": {"type": "thinking", "thinking": "initial-", "signature": "initial-receipt"}},
        {"type": "content_block_delta", "index": 0, "delta": {"type": "thinking_delta", "thinking": "thought"}},
        {"type": "content_block_delta", "index": 0, "delta": {"type": "signature_delta", "signature": "final-receipt"}},
        {"type": "content_block_stop", "index": 0},
        {"type": "content_block_start", "index": 1, "content_block": {"type": "text", "text": "initial-"}},
        {"type": "content_block_delta", "index": 1, "delta": {"type": "text_delta", "text": "answer"}},
        {"type": "content_block_stop", "index": 1},
        {"type": "message_delta", "delta": {"stop_reason": "end_turn", "stop_sequence": None}, "usage": {"output_tokens": 4}},
        {"type": "message_stop"},
    ]
    def frames(values):
        return [{"event": "", "data": json.dumps(value)} for value in values]
    from copy import deepcopy
    response_cases = json.loads((CORPUS / "openai/responses_sdk_cases.json").read_text())["cases"]
    source = next(c["frames"] for c in response_cases if c["id"] == "commentary-plain-supplied-commentary")
    exact = deepcopy(source)
    exact[0]["response"]["status"] = "in_progress"
    del exact[-2]  # final message output_item.done omitted, exact terminal exists
    formatted = deepcopy(source)
    formatted[0]["response"]["status"] = "in_progress"
    call_index = next(i for i, e in enumerate(formatted)
                      if e["type"] == "response.output_item.added" and e["item"]["type"] == "function_call")
    call = formatted[call_index]["item"]
    call["arguments"] = ""
    keys = {"output_index": formatted[call_index]["output_index"], "item_id": call["id"]}
    formatted[call_index+1:call_index+1] = [
        {"type": "response.function_call_arguments.delta", **keys, "delta": '{"a":1, "b":2}'},
        {"type": "response.function_call_arguments.done", **keys, "arguments": '{"b":2,"a":1}'},
    ]
    formatted[call_index+3]["item"]["arguments"] = '{"a": 1, "b": 2}'
    formatted[-1]["response"]["output"][1]["arguments"] = '{"b": 2, "a": 1}'
    for index, frame in enumerate(formatted):
        frame["sequence_number"] = index
    terminal_tool = deepcopy(formatted[:call_index+3] + [formatted[-1]])
    terminal_tool[-1]["response"]["output"] = terminal_tool[-1]["response"]["output"][:2]
    google_cases = json.loads((CORPUS / "google/official_sse_examples.json").read_text())["cases"]
    google = [deepcopy(f["payload"]) for f in google_cases[0]["frames"]]
    signature_delta = next(i for i, e in enumerate(google) if e["event_type"] == "step.delta")
    google[signature_delta:signature_delta] = [
        {"event_type": "step.delta", "index": 0, "delta": {"type": "thought_summary"}},
        {"event_type": "step.delta", "index": 0, "delta": {"type": "thought_signature"}},
    ]
    google.insert(-2, {"event_type": "step.delta", "index": 1, "delta": {"type": "text_annotation_delta"}})
    google[-1:-1] = [
        {"event_type": "step.start", "index": 2,
         "step": {"type": "function_call", "name": "fixture", "id": "call-fixture", "arguments": {}}},
        {"event_type": "step.delta", "index": 2, "delta": {"type": "arguments_delta"}},
        {"event_type": "step.delta", "index": 2, "delta": {"type": "arguments_delta", "arguments": "{}"}},
        {"event_type": "step.stop", "index": 2},
    ]
    google[-1]["interaction"]["status"] = "requires_action"
    return {
        "completion_repeated_name_fragment": ("openai_completion", frames(completion) + [{"event": "", "data": "[DONE]"}]),
        "anthropic_initial_block_and_signature_receipt": ("anthropic_messages", frames(anthropic)),
        "responses_terminal_exact_message": ("openai_response", frames(exact)),
        "responses_reformatted_arguments": ("openai_response", frames(formatted)),
        "responses_terminal_exact_tool": ("openai_response", frames(terminal_tool)),
        "gemini_optional_delta_payloads": ("gemini_interactions", frames(google)),
    }

def build() -> dict:
    import openai
    import anthropic
    from google import genai

    manifest = json.loads((CORPUS / "manifest.json").read_text())
    records = {}
    for case in manifest["cases"]:
        if case["kind"] not in {"sse", "fallback_profile"}:
            continue
        raw = (CORPUS / case["path"]).read_bytes()
        assert hashlib.sha256(raw).hexdigest() == case["sha256"]
        try:
            frames = sse_frames(raw)
            result = (completion_reference(frames) if case["shape"] == "openai_completion"
                      else anthropic_reference(frames))
        except (ValueError, TypeError) as exc:
            # A malformed fixture or a beta-only block has a distinct
            # reference rejection. Do not include raw error payload text.
            result = {"outcome": "rejected", "error_type": type(exc).__name__}
        records[case["id"]] = result
    response_cases = {}
    source = json.loads((CORPUS / "openai/responses_sdk_cases.json").read_text())
    for case in source["cases"]:
        response_cases[case["id"]] = responses_reference(case["frames"])
    gemini_cases = {}
    source = json.loads((CORPUS / "google/official_sse_examples.json").read_text())
    for case in source["cases"]:
        gemini_cases[case["id"]] = gemini_reference(case["frames"])
    edge_cases = {}
    for name, (shape, frames) in receipt_edge_cases().items():
        if shape == "openai_response":
            oracle = responses_reference([json.loads(frame["data"]) for frame in frames])
        elif shape == "openai_completion":
            oracle = completion_reference(frames)
        elif shape == "gemini_interactions":
            oracle = gemini_reference([{"payload": json.loads(frame["data"])} for frame in frames])
        else:
            oracle = anthropic_reference(frames)
        edge_cases[name] = {"shape": shape, "reference": oracle}
    return {"format": 1,
            "receipt_edge_cases": edge_cases,
            "sdk_versions": {"openai": openai.__version__, "anthropic": anthropic.__version__,
                             "google": genai.__version__},
            "source_commits": {name: manifest["sources"][name]["commit"] for name in ("openai", "anthropic", "google")},
            "cases": records, "responses_cases": response_cases, "gemini_cases": gemini_cases}


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--check", action="store_true")
    args = p.parse_args()
    result = build()
    value = json.dumps(result, ensure_ascii=False, indent=2, sort_keys=True) + "\n"
    if args.check:
        if OUTPUT.read_text() != value:
            raise SystemExit("SDK reference differs")
    else:
        OUTPUT.write_text(value)
    print("SDK reference cases:", len(result["cases"]), result["sdk_versions"])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
