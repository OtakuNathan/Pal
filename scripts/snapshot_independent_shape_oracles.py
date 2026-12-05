#!/usr/bin/env python3
"""Replay external fixture data through the pinned official offline SDKs."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
from copy import deepcopy

if not __package__:
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from scripts.snapshot_native_sdk_oracles import (
    anthropic_reference, completion_reference, gemini_reference, responses_reference, sse_frames,
)

ROOT = Path(__file__).resolve().parents[1]
CORPUS = ROOT / "tests/fixtures/native_shape_independent"
OUTPUT = CORPUS / "reference_outcomes.json"


def turns(row: dict) -> list[list[dict]]:
    raw = (CORPUS / row["path"]).read_bytes()
    if row["format"] == "sse":
        return [sse_frames(raw)]
    events = [json.loads(line) for line in raw.decode().splitlines() if line.strip() and line.strip() != "[DONE]"]
    result, active = [], []
    for event in events:
        if row["shape"] == "openai_response" and event.get("type") == "response.created" and active:
            result.append(active)
            active = []
        active.append({"event": "", "data": json.dumps(event, ensure_ascii=False)})
    if active:
        result.append(active)
    return result


def independent_gemini_reference(frames):
    events = [json.loads(f["data"]) for f in frames]
    typed = gemini_reference([{"payload": e} for e in events])
    if not all(e["status"] == "typed" for e in typed):
        return {"outcome": "sdk_type_refused", "typed": typed}
    # The public SDK exposes typed events, not a stream accumulator.
    # Reconstruct the documented step cycle independently from Pal.
    steps, active, arguments = [], None, ""
    terminal = None
    for entry in typed:
        event = entry["wire"]
        if event["event_type"] == "step.start":
            assert active is None
            active, arguments = deepcopy(event["step"]), ""
        elif event["event_type"] == "step.delta":
            assert active is not None
            delta = event["delta"]
            kind = delta["type"]
            if kind == "text":
                content = active.setdefault("content", [])
                if not content:
                    content.append({"type": "text", "text": ""})
                content[-1]["text"] += delta["text"]
            elif kind == "thought_signature":
                active["signature"] = delta["signature"]
            elif kind == "thought_summary":
                active.setdefault("summary", []).append(delta["content"])
            elif kind == "arguments_delta":
                arguments += delta.get("arguments", "")
            elif kind == "text_annotation_delta":
                if delta.get("annotations"):
                    active.setdefault("content", [{"type": "text", "text": ""}])[-1].setdefault("annotations", []).extend(delta["annotations"])
            else:
                raise ValueError(f"unreviewed independent Gemini delta {kind}")
        elif event["event_type"] == "step.stop":
            assert active is not None
            if active["type"] == "function_call":
                if arguments:
                    active["arguments"] = json.loads(arguments)
                elif active.get("arguments") is None:
                    active["arguments"] = {}
            steps.append(active)
            active = None
        elif event["event_type"] == "interaction.completed":
            terminal = event["interaction"]
    return {"outcome": "completed", "steps": steps, "interaction": terminal}


def build():
    import anthropic
    import openai
    from google import genai

    manifest = json.loads((CORPUS / "manifest.json").read_text())
    records = {}
    for row in manifest["fixtures"]:
        for index, frames in enumerate(turns(row)):
            key = f"{row['path']}#{index}"
            try:
                if row["shape"] == "openai_response":
                    result = responses_reference([json.loads(f["data"]) for f in frames])
                elif row["shape"] == "openai_completion":
                    result = completion_reference(frames)
                elif row["shape"] == "anthropic_messages":
                    result = anthropic_reference(frames)
                else:
                    result = independent_gemini_reference(frames)
            except (ValueError, TypeError, RuntimeError, AssertionError, KeyError) as exc:
                result = {"outcome": "sdk_refused", "error_type": type(exc).__name__}
            records[key] = result
    return {
        "format": 1,
        "sdk_versions": {"openai": openai.__version__, "anthropic": anthropic.__version__, "google": genai.__version__},
        "source_commits": {key: value["commit"] for key, value in manifest["sources"].items()},
        "cases": records,
    }


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--check", action="store_true")
    args = p.parse_args()
    result = build()
    encoded = json.dumps(result, indent=2, sort_keys=True, ensure_ascii=False) + "\n"
    if args.check:
        if OUTPUT.read_text() != encoded:
            raise SystemExit("independent SDK oracle changed")
    else:
        OUTPUT.write_text(encoded)
    print(f"Independent SDK oracle: {len(result['cases'])} generation cases")
