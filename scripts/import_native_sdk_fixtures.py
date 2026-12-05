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
import re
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


def pure_data_helpers(source: bytes, names: set[str]):
    """Evaluate only reviewed pure fixture constructors, never SDK test bodies."""
    tree = ast.parse(source)
    functions = [node for node in tree.body if isinstance(node, ast.FunctionDef) and node.name in names]
    if {node.name for node in functions} != names:
        raise ValueError("official pure fixture helpers changed")
    for node in functions:
        node.decorator_list = []
        node.returns = None
        for arg in (*node.args.posonlyargs, *node.args.args, *node.args.kwonlyargs):
            arg.annotation = None
        for child in ast.walk(node):
            if isinstance(child, ast.AnnAssign):
                # Local annotations are not evaluated, and are not wire data.
                child.annotation = ast.Name(id="object", ctx=ast.Load())
            if isinstance(child, (ast.Import, ast.ImportFrom, ast.Global, ast.Nonlocal, ast.Lambda,
                                  ast.With, ast.AsyncWith, ast.Await, ast.Yield, ast.YieldFrom, ast.While, ast.Try)):
                raise ValueError("fixture helper is not pure data")
            if isinstance(child, ast.Name) and child.id.startswith("__"):
                raise ValueError("unsafe fixture helper name")
            if isinstance(child, ast.Attribute) and child.attr not in {"append", "extend"}:
                raise ValueError("fixture helper uses non-data attribute")
            if isinstance(child, ast.Call):
                target = child.func
                if isinstance(target, ast.Name):
                    if target.id not in names | {"zip"}:
                        raise ValueError(f"unexpected fixture helper call: {target.id}")
                elif not (isinstance(target, ast.Attribute) and isinstance(target.value, ast.Name)
                          and target.attr in {"append", "extend"}):
                    raise ValueError("unexpected fixture helper call")
    module = ast.fix_missing_locations(ast.Module(body=functions, type_ignores=[]))
    scope = {"__builtins__": {"zip": zip}}
    exec(compile(module, "<reviewed upstream pure fixture>", "exec"), scope)
    return scope


def responses_sdk_cases(files: dict[str, bytes]):
    path = "tests/lib/responses/test_commentary_parsing.py"
    helpers = pure_data_helpers(files[path], {"_message", "_response", "_events"})
    events = helpers["_events"]
    result = []
    def add(name, test, frames, kwargs):
        result.append({"id": name, "source": path, "test": test, "parameters": kwargs,
                       "frames": [{**frame, "sequence_number": index} for index, frame in enumerate(frames)]})
    for commentary in ("Preparing.", '{"answer":"intermediate"}'):
        for completion in ("supplied", "null", "missing", "empty"):
            for phase in ("commentary", "future_phase"):
                tag = "plain" if commentary == "Preparing." else "json"
                add(f"commentary-{tag}-{completion}-{phase}", "test_stream_skips_commentary_without_losing_events",
                    events(commentary, '{"answer":"final"}', completion, commentary_phase=phase),
                    {"commentary": commentary, "completion": completion, "intermediate_phase": phase})
    for phase in (None, "missing", "final_answer"):
        add(f"final-phase-{phase}", "test_stream_preserves_legacy_and_final_phase_parsing",
            events("Preparing.", '{"answer":"final"}', final_phase=phase), {"phase": phase})
    complete = events("Preparing.", '{"answer":"final"}')
    add("terminal-only", "test_stream_parses_completion_without_text_done_events",
        [complete[0], complete[-1]], {})
    return {"source_sha256": sha(files[path]), "cases": result}


def gemini_doc_cases(source: bytes):
    """Extract wire structure from the official examples, not prose content."""
    text = source.decode("utf-8")
    result = []
    for block in re.findall(r"```[^\n]*\n(.*?)```", text, re.S):
        if "event: interaction.created" not in block:
            continue
        frames = []
        editorial = 0
        event = ""
        def normalize(value, key=None):
            if isinstance(value, dict):
                return {k: normalize(v, k) for k, v in value.items()}
            if isinstance(value, list):
                return [normalize(v, key) for v in value]
            # Keep normative discriminants, identities, counters and shape,
            # substitute arbitrary example prose and opaque/media content.
            if isinstance(value, str) and key not in {"event_type", "type", "status", "id", "interaction_id",
                                                      "model", "service_tier", "object", "mime_type", "modality",
                                                      "agent", "created", "updated", "name", "language"}:
                return "" if not value else f"fixture-{key}"
            return value
        for line in block.splitlines():
            if line.startswith("event: "):
                event = line[7:]
            elif line.startswith("data: "):
                raw = line[6:]
                try:
                    payload = json.loads(raw)
                except json.JSONDecodeError:
                    if raw != "[DONE]":
                        editorial += 1
                    continue
                frames.append({"event": event, "payload": normalize(payload)})
        if frames:
            result.append({"id": f"official-example-{len(result)+1}", "frames": frames,
                           "editorial_omissions": editorial})
    return {"source": "https://aistudio.google.com/docs/streaming", "source_sha256": sha(source),
            "normalization": "example prose/opaque data replaced by synthetic strings; field structure, discriminants and counters retained",
            "cases": result}


def import_corpus(openai: Path, anthropic: Path, google: Path, gemini_doc: Path | None = None) -> dict[str, bytes]:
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
            generated = responses_sdk_cases(files)
            name = "openai/responses_sdk_cases.json"
            data = (json.dumps(generated, indent=2, sort_keys=True, ensure_ascii=False) + "\n").encode()
            corpus[name] = data
            cases.append({"id": name, "path": name,
                          "source": "tests/lib/responses/test_commentary_parsing.py",
                          "shape": "openai_response", "kind": "sdk_event_cases", "sha256": sha(data),
                          "sdk_tests": sorted({c["test"] for c in generated["cases"]})})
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
    if gemini_doc is not None:
        doc_cases = gemini_doc_cases(gemini_doc.read_bytes())
        name = "google/official_sse_examples.json"
        data = (json.dumps(doc_cases, indent=2, sort_keys=True, ensure_ascii=False) + "\n").encode()
        corpus[name] = data
        cases.append({"id": name, "path": name, "source": doc_cases["source"],
                      "shape": "gemini_interactions", "kind": "official_docs_cases", "sha256": sha(data),
                      "sdk_tests": []})
    manifest = {"format": 1, "sources": sources, "cases": sorted(cases, key=lambda x: x["id"]),
                "google_typed_event_inventory": "google/typed_event_tests.json"}
    corpus["manifest.json"] = (json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode()
    return corpus


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--openai", required=True, type=Path)
    p.add_argument("--anthropic", required=True, type=Path)
    p.add_argument("--google", required=True, type=Path)
    p.add_argument("--gemini-doc", type=Path)
    p.add_argument("--check", action="store_true")
    args = p.parse_args()
    corpus = import_corpus(args.openai, args.anthropic, args.google, args.gemini_doc)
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
