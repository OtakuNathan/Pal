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
    return {"format": 1,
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
