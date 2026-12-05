"""Independent public wire recordings; offline, no provider or tool invocation."""
from __future__ import annotations

import hashlib
import json
import subprocess

import pytest

from scripts.snapshot_independent_shape_oracles import CORPUS, turns
from tests.isolated_demo.developer.test_native_sdk_protocol import (
    assert_anthropic, assert_completion, driver, wire_modes,
)

MANIFEST = json.loads((CORPUS / "manifest.json").read_text())
REFERENCE = json.loads((CORPUS / "reference_outcomes.json").read_text())
CASES = [(row, index, frames) for row in MANIFEST["fixtures"]
         for index, frames in enumerate(turns(row))]
REFUSALS = {
    "vercel/openai_response/openai-phase.1.jsonl#0":
        (6, "responses final block text mismatch"),
    "vercel/openai_response/github-copilot-id-rotation.1.jsonl#0":
        (6, "provider generation id changed inside stream"),
    "vercel/openai_response/openai-error.1.jsonl#0": (5, ""),
}


def key(case):
    return f"{case[0]['path']}#{case[1]}"


def run_independent(driver, row, frames, stateless=None):
    if stateless is None:
        stateless = row["stateless"]
    process = subprocess.run([str(driver), "--sdk-fixture", row["shape"],
                              *(["stateless"] if stateless else [])],
                             input=json.dumps(frames), text=True, capture_output=True, timeout=15)
    assert process.returncode == 0, process.stderr
    return json.loads(process.stdout)


def test_independent_provenance():
    assert len(CASES) == 32
    assert set(REFERENCE["cases"]) == {key(case) for case in CASES}
    assert REFERENCE["source_commits"] == {
        name: source["commit"] for name, source in MANIFEST["sources"].items()}
    for name, source in MANIFEST["sources"].items():
        assert hashlib.sha256((CORPUS / name / "LICENSE").read_bytes()).hexdigest() == source["license_sha256"]
    for row in MANIFEST["fixtures"]:
        assert hashlib.sha256((CORPUS / row["path"]).read_bytes()).hexdigest() == row["sha256"]


@pytest.mark.parametrize("case", CASES, ids=key)
def test_independent_generation(driver, case):
    row, _, frames = case
    result = run_independent(driver, row, frames)
    reference = REFERENCE["cases"][key(case)]
    if key(case) in REFUSALS:
        kind, diagnostic = REFUSALS[key(case)]
        assert result["status"] == "failed"
        assert result["kind"] == kind
        assert result["extent"] == 2
        assert result["diagnostic"] == diagnostic
        return
    assert result["status"] == "completed", result.get("diagnostic")
    response = result["response"]
    if reference["outcome"] == "sdk_refused":
        # Azure's model-router recording is not a successful official SDK
        # oracle. Verify its direct client text and accounting independently.
        assert row["path"].endswith("/azure-model-router.1.jsonl")
        events = [json.loads(f["data"]) for f in frames]
        choice = [c for e in events for c in e["choices"]]
        text = "".join(c["delta"].get("content") or "" for c in choice)
        assert response["message"]["replay"]["payload"]["message"]["content"] == text
        assert response["finish_reason"] == next(c["finish_reason"] for c in choice if c["finish_reason"])
        usage = next(e["usage"] for e in reversed(events) if e.get("usage"))
        assert response["usage"]["input_tokens"] == usage["prompt_tokens"]
        assert response["usage"]["output_tokens"] == usage["completion_tokens"]
        return
    assert reference["outcome"] == "completed"
    if row["shape"] == "openai_completion":
        assert_completion(result, reference, frames)
    elif row["shape"] == "anthropic_messages":
        assert_anthropic(result, reference,
                         truncated=row["path"].endswith("/incomplete_partial_json_response.sse"))
    elif row["shape"] == "openai_response":
        assert response["message"]["replay"]["payload"]["output"] == reference["response"]["output"]
        # The SDK output_text helper excludes refusals. Pal deliberately
        # presents both output_text and refusal blocks as visible text.
        content = [part for item in reference["response"]["output"] if item["type"] == "message"
                   for part in item["content"]]
        assert "".join(p["text"] for p in response["message"]["parts"] if p["kind"] == "text") == "".join(
            part["text"] if part["type"] == "output_text" else part["refusal"] for part in content)
        assert "".join(part["text"] for part in content if part["type"] == "output_text") == reference["output_text"]
    else:
        assert response["message"]["replay"]["payload"]["steps"] == reference["steps"]
        usage = reference["interaction"].get("usage") or {}
        for wire, native in (("total_input_tokens", "input_tokens"), ("total_output_tokens", "output_tokens")):
            if wire in usage:
                assert response["usage"][native] == usage[wire]


@pytest.mark.parametrize("case", CASES, ids=key)
def test_independent_dfa_parity(driver, case):
    row, _, frames = case
    assert len(wire_modes(driver, row["shape"], frames)) == len(frames)


@pytest.mark.parametrize("case", [c for c in CASES if c[0]["stateless"]], ids=key)
def test_empty_stateless_identity_is_not_a_wildcard(driver, case):
    row, _, frames = case
    result = run_independent(driver, row, frames, stateless=False)
    assert result["status"] == "failed"
    assert result["diagnostic"] == "empty interaction status id outside stateless request"
    events = [json.loads(f["data"]) for f in frames]
    assert events[0]["interaction"]["id"] == ""
    events[0]["interaction"]["id"] = "bound-generation"
    result = run_independent(driver, row, [{"event": "", "data": json.dumps(e)} for e in events])
    assert result["status"] == "failed"
    assert result["diagnostic"] == "empty interaction status id outside stateless request"


@pytest.mark.parametrize("mutation", ["omit_ciphertext", "empty_ciphertext", "summary", "identity"])
def test_encrypted_reasoning_replacement_preserves_semantic_evidence(driver, mutation):
    row, _, frames = next(c for c in CASES if "encrypted-content" in c[0]["path"] and c[1] == 0)
    events = [json.loads(f["data"]) for f in frames]
    added = next(e["item"] for e in events if e["type"] == "response.output_item.added")
    done = next(e["item"] for e in events if e["type"] == "response.output_item.done")
    terminal = events[-1]["response"]["output"][0]
    assert added["id"] == done["id"] == terminal["id"]
    assert len({added["encrypted_content"], done["encrypted_content"], terminal["encrypted_content"]}) == 3
    if mutation == "omit_ciphertext":
        del terminal["encrypted_content"]
    elif mutation == "empty_ciphertext":
        terminal["encrypted_content"] = ""
    elif mutation == "summary":
        terminal["summary"][0]["text"] += "contradiction"
    else:
        terminal["id"] += "-changed"
    result = run_independent(driver, row, [{"event": "", "data": json.dumps(e)} for e in events])
    assert result["status"] == "failed"
    assert result["kind"] == 6
    assert result["extent"] == 2
