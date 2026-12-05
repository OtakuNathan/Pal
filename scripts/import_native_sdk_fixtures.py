#!/usr/bin/env python3
"""Import official SDK wire-test data with immutable source provenance.

Only fixture bytes, names, and AST-derived test references are imported.
Never imports/executes the downloaded SDK or sends any provider request.
The three SDKs use Apache-2.0; preserve the upstream license beside the corpus.
"""

from __future__ import annotations

import argparse
import ast
import fnmatch
import hashlib
import json
from pathlib import Path
import tarfile

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "tests/fixtures/native_shape_sdk"


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def read(path: Path):
    with tarfile.open(path, "r:gz") as archive:
        files = {}
        for member in archive.getmembers():
            if member.isfile():
                entry = archive.extractfile(member)
                if entry is not None:
                    files[member.name.split("/", 1)[1]] = entry.read()
        revision = archive.pax_headers.get("comment")
    if not revision:
        raise ValueError(f"SDK archive has no commit provenance: {path}")
    return files, revision


def test_functions(source: bytes):
    for node in ast.walk(ast.parse(source)):
        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)) and node.name.startswith("test_"):
            yield node


def fixture_references(files: dict, source_paths: list[str], filename: str) -> list[str]:
    refs = []
    for source in source_paths:
        for node in test_functions(files[source]):
            if any(isinstance(child, ast.Constant) and child.value == filename for child in ast.walk(node)):
                refs.append(f"{source}::{node.name}")
    return sorted(set(refs))


def import_corpus(openai: Path, anthropic: Path, google: Path) -> dict[str, bytes]:
    corpus: dict[str, bytes] = {}
    sources = {}
    cases = []
    for provider, path, repo in (
        ("openai", openai, "openai/openai-python"),
        ("anthropic", anthropic, "anthropics/anthropic-sdk-python"),
        ("google", google, "googleapis/python-genai"),
    ):
        files, revision = read(path)
        sources[provider] = {"commit": revision, "repository": f"https://github.com/{repo}",
                             "archive_sha256": sha(path.read_bytes()), "license": "Apache-2.0"}
        corpus[f"LICENSE.{provider}"] = files["LICENSE"]

        def add(name: str, source: str, shape: str, references: list[str], kind: str = "sse"):
            output = f"{provider}/{name}"
            data = files[source]
            corpus[output] = data
            cases.append({"id": f"{provider}/{name}", "path": output, "source": source,
                          "shape": shape, "kind": kind, "sha256": sha(data), "sdk_tests": sorted(references)})

        if provider == "openai":
            source = "tests/lib/chat/test_completions_streaming.py"
            refs: dict[str, list[str]] = {}
            for node in test_functions(files[source]):
                for child in ast.walk(node):
                    if (isinstance(child, ast.Call) and isinstance(child.func, ast.Name)
                            and child.func.id == "external" and child.args
                            and isinstance(child.args[0], ast.Constant)):
                        pattern = child.args[0].value
                        matches = [f for f in files if f.endswith(".bin")
                                   and fnmatch.fnmatch(Path(f).name, pattern)]
                        if len(matches) != 1:
                            raise ValueError(f"unresolved official fixture {pattern}")
                        refs.setdefault(matches[0], []).append(f"{source}::{node.name}")
            for fixture, references in sorted(refs.items()):
                # The first test name is the descriptive stable corpus identity.
                name = references[0].split("::")[1] + ".sse"
                add(name, fixture, "openai_completion", references)
            add("websocket_scenarios.json", "tests/lib/responses/fixtures/websocket_scenarios.json",
                "openai_response", ["tests/lib/responses/test_websocket_contract.py"], "websocket_scenarios")
        elif provider == "anthropic":
            prefix = "tests/lib/streaming/fixtures/"
            source_paths = [f for f in files if f.startswith("tests/lib/streaming/test_") and f.endswith(".py")]
            for f in sorted(files):
                if f.startswith(prefix) and f.endswith(".txt"):
                    name = Path(f).stem + ".sse"
                    add(name, f, "anthropic_messages", fixture_references(files, source_paths, Path(f).name))
            for f in sorted(files):
                if f.startswith("tests/fixtures/fable-fallback/") and f.endswith(".sse"):
                    add("fallback/" + Path(f).name, f, "anthropic_messages",
                        ["tests/lib/test_refusal_fallback_streaming.py"], "fallback_profile")
        else:
            # The official Python Interactions SDK tests largely construct
            # typed post-parse events, not raw SSE. Inventory the test functions
            # separately; do not present these as official wire recordings.
            listed = []
            for f in sorted(files):
                if "/tests/interactions/" not in f or not f.endswith(".py"):
                    continue
                for node in test_functions(files[f]):
                    names = sorted({child.value for child in ast.walk(node)
                                    if isinstance(child, ast.Constant) and isinstance(child.value, str)
                                    and child.value.startswith(("interaction.", "step."))})
                    if names:
                        listed.append({"test": f"{f}::{node.name}", "event_names": names})
            corpus["google/typed_event_tests.json"] = (
                json.dumps(listed, indent=2, sort_keys=True) + "\n").encode()
    manifest = {"format": 1, "sources": sources, "cases": sorted(cases, key=lambda x: x["id"]),
                "google_typed_event_inventory": "google/typed_event_tests.json"}
    corpus["manifest.json"] = (json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode()
    return corpus


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--openai", required=True, type=Path)
    p.add_argument("--anthropic", required=True, type=Path)
    p.add_argument("--google", required=True, type=Path)
    p.add_argument("--check", action="store_true")
    args = p.parse_args()
    corpus = import_corpus(args.openai, args.anthropic, args.google)
    for name, data in corpus.items():
        path = OUTPUT / name
        if args.check:
            if not path.is_file() or path.read_bytes() != data:
                raise SystemExit(f"SDK corpus differs: {name}")
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
    print("Imported official SDK fixture files:", len(corpus))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
