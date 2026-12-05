#!/usr/bin/env python3
"""Import pinned public provider fixtures from independent repositories.

Input is a reviewed local source tree, not executable upstream tests.
Vercel stores decoded provider event JSON objects (JSONL), not original
HTTP/SSE byte framing. Anthropic TypeScript fixtures are raw SSE bytes.
No network/API calls are made by this importer or CI.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/fixtures/native_shape_independent"
SOURCES = {
    "vercel": {"repo": "vercel/ai", "commit": "768cd3ac4d4940cfe989a32d48dd3701d2ab835e",
               "license": "Apache-2.0", "local": "vercel-ai"},
    "anthropic_ts": {"repo": "anthropics/anthropic-sdk-typescript",
                     "commit": "e63850c48d2718df49897f5767f754b91d3d45c2",
                     "license": "Apache-2.0", "local": "anthropics-anthropic-sdk-typescript"},
}
VERCEL = {
    "openai_completion": ("packages/openai/src/chat/__fixtures__", (
        "openai-text", "openai-refusal", "openai-refusal-logprobs", "azure-model-router.1")),
    "openai_response": ("packages/openai/src/responses/__fixtures__", (
        "openai-phase.1", "openai-reasoning-encrypted-content.1", "openai-refusal.1",
        "openai-error.1", "github-copilot-id-rotation.1")),
    "anthropic_messages": ("packages/anthropic/src/__fixtures__", (
        "anthropic-text", "anthropic-json-tool.1", "anthropic-json-tool.2",
        "anthropic-json-other-tool.1", "anthropic-tool-no-args", "anthropic-refusal",
        "anthropic-message-delta-input-tokens", "anthropic-clear-thinking.1",
        "anthropic-clear-tool-uses.1", "anthropic-json-output-format.1")),
    "gemini_interactions": ("packages/google/src/interactions/__fixtures__", (
        "basic", "multi-turn-stateful-turn1", "multi-turn-stateful-turn2",
        "multi-turn-stateless-turn1", "multi-turn-stateless-turn2",
        "tool-call-step1", "tool-call-step2")),
}
ANTHROPIC_TS = ("basic_response.txt", "incomplete_partial_json_response.txt", "tool_use_response.txt")


def expected_files():
    for shape, (prefix, names) in VERCEL.items():
        for name in names:
            yield "vercel", shape, f"{prefix}/{name}.chunks.txt", f"{shape}/{name}.jsonl", "jsonl"
    for name in ANTHROPIC_TS:
        yield "anthropic_ts", "anthropic_messages", f"tests/lib/fixtures/{name}", name.removesuffix(".txt") + ".sse", "sse"


def build(source: Path, check: bool) -> None:
    def write(path: str, data: bytes):
        dest = OUT / path
        if check:
            if not dest.is_file() or dest.read_bytes() != data:
                raise SystemExit(f"independent fixture changed: {path}")
        else:
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)

    manifest = {"format": 1, "sources": {}, "fixtures": []}
    for key, spec in SOURCES.items():
        license_bytes = (source / spec["local"] / "LICENSE").read_bytes()
        write(f"{key}/LICENSE", license_bytes)
        manifest["sources"][key] = {k: v for k, v in spec.items() if k != "local"}
        manifest["sources"][key]["license_sha256"] = hashlib.sha256(license_bytes).hexdigest()
    for key, shape, upstream, local, fmt in expected_files():
        data = (source / SOURCES[key]["local"] / upstream).read_bytes()
        path = f"{key}/{local}"
        write(path, data)
        manifest["fixtures"].append({"source": key, "upstream_path": upstream, "path": path,
                                     "shape": shape, "format": fmt, "sha256": hashlib.sha256(data).hexdigest(),
                                     "stateless": "stateless" in upstream})
    write("manifest.json", (json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode())
    print(f"Independent fixture sources: {len(SOURCES)}, files: {len(manifest['fixtures'])}")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source-root", type=Path, required=True)
    p.add_argument("--check", action="store_true")
    args = p.parse_args()
    build(args.source_root, args.check)
