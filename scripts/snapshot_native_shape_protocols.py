#!/usr/bin/env python3
"""Extract a reproducible structural inventory from official API specifications.

This is development tooling. No downloaded Python source is imported or
executed; the Anthropic generated type declarations are inspected as AST.
Descriptions, examples and implementation code are not copied. The output
is a graph rather than a flattened schema (references and unions matter).
"""

from __future__ import annotations

import argparse
import ast
import hashlib
import json
from pathlib import Path, PurePosixPath
import tarfile
from typing import Any


ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "spec/llm/protocols/official_shape_snapshot.json"
SCHEMA_PREFIX = "#/components/schemas/"
SCHEMA_CHILDREN = {"items", "additionalProperties", "unevaluatedProperties", "propertyNames",
                   "not", "if", "then", "else", "contains", "additionalItems"}
SCHEMA_LISTS = {"allOf", "anyOf", "oneOf", "prefixItems"}
SCHEMA_MAPS = {"properties", "patternProperties", "dependentSchemas", "$defs"}
STRUCTURAL = {
    "$ref", "$id", "$schema", "type", "required", "enum", "const", "nullable",
    "discriminator", "format", "pattern", "minimum", "maximum",
    "exclusiveMinimum", "exclusiveMaximum", "multipleOf",
    "minLength", "maxLength", "minItems", "maxItems", "uniqueItems",
    "minProperties", "maxProperties", "minContains", "maxContains",
    "dependentRequired", "readOnly", "writeOnly", "default",
}


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def clean_schema(value: Any) -> Any:
    if isinstance(value, bool):
        return value
    if not isinstance(value, dict):
        raise ValueError(f"invalid schema node: {type(value).__name__}")
    result = {}
    for key, item in value.items():
        if key in STRUCTURAL:
            result[key] = item
        elif key in SCHEMA_CHILDREN:
            result[key] = clean_schema(item)
        elif key in SCHEMA_LISTS:
            result[key] = [clean_schema(child) for child in item]
        elif key in SCHEMA_MAPS:
            # A property named 'description' is still a real wire field.
            result[key] = {name: clean_schema(child) for name, child in item.items()}
    return result


def references(value: Any):
    if isinstance(value, dict):
        for key, item in value.items():
            if key == "$ref":
                yield item
            elif key == "discriminator" and isinstance(item, dict):
                yield from item.get("mapping", {}).values()
            else:
                yield from references(item)
    elif isinstance(value, list):
        for item in value:
            yield from references(item)


def openapi_inventory(path: Path, operations: tuple[str, ...], extra: tuple[str, ...],
                      source: str, revision: str | None = None) -> dict:
    document = json.loads(path.read_bytes())
    schemas = document["components"]["schemas"]
    roots = {}
    for operation in operations:
        endpoint = document["paths"][operation]["post"]
        request = endpoint["requestBody"]["content"]
        roots[f"{operation}:request"] = clean_schema(request["application/json"]["schema"])
        for status, response in endpoint["responses"].items():
            for mime, content in response.get("content", {}).items():
                if "schema" in content:
                    roots[f"{operation}:response:{status}:{mime}"] = clean_schema(content["schema"])
    for item in extra:
        roots[item] = {"$ref": SCHEMA_PREFIX + item}
    nodes = {}
    pending = sorted(set(references(roots)))
    while pending:
        ref = pending.pop()
        if not ref.startswith(SCHEMA_PREFIX):
            raise ValueError(f"non-component reference needs explicit review: {ref}")
        name = ref.removeprefix(SCHEMA_PREFIX)
        if name in nodes:
            continue
        if name not in schemas:
            raise ValueError(f"unresolved official schema reference: {ref}")
        nodes[name] = clean_schema(schemas[name])
        pending.extend(references(nodes[name]))
    return {"source": source, "revision": revision, "sha256": digest(path),
            "openapi": document["openapi"], "api_version": document["info"]["version"],
            "roots": roots, "schemas": nodes}


def annotation(node: ast.AST) -> str:
    return ast.unparse(node)


def anthropic_inventory(path: Path, revision: str) -> dict:
    modules = {}
    with tarfile.open(path, "r:gz") as archive:
        for entry in archive.getmembers():
            parts = PurePosixPath(entry.name).parts
            if (not entry.isfile() or parts[1:4] != ("src", "anthropic", "types")
                    or not (len(parts) == 5 or (len(parts) == 6 and parts[4] == "beta"))
                    or not parts[-1].endswith(".py") or parts[-1].startswith("__")):
                continue
            data = archive.extractfile(entry)
            if data is None:
                raise ValueError(f"unreadable SDK source: {entry.name}")
            module = ".".join((*parts[4:-1], PurePosixPath(parts[-1]).stem))
            modules[module] = ast.parse(data.read(), filename=entry.name)
    declarations: dict[str, dict] = {}
    names: dict[str, dict[str, str]] = {}
    for module, tree in sorted(modules.items()):
        scope: dict[str, str] = {}
        names[module] = scope
        for node in tree.body:
            if isinstance(node, ast.ImportFrom) and node.level:
                package = module.split(".")[:-1]
                if node.level > len(package) + 1 or node.module is None:
                    continue
                prefix = package[:len(package) - node.level + 1]
                target_module = ".".join((*prefix, node.module))
                if target_module in modules:
                    for alias in node.names:
                        scope[alias.asname or alias.name] = f"{target_module}.{alias.name}"
        for node in tree.body:
            if isinstance(node, ast.ClassDef):
                qualified = f"{module}.{node.name}"
                scope[node.name] = qualified
                fields = {}
                total = not any(k.arg == "total" and isinstance(k.value, ast.Constant) and not k.value.value
                                for k in node.keywords)
                typed_dict = any(isinstance(base, ast.Name) and base.id == "TypedDict" for base in node.bases)
                for field in node.body:
                    if not isinstance(field, ast.AnnAssign) or not isinstance(field.target, ast.Name):
                        continue
                    typ = annotation(field.annotation)
                    required = field.value is None
                    if typed_dict:
                        required = typ.startswith("Required[") or (total and not typ.startswith("NotRequired["))
                    fields[field.target.id] = {"type": typ, "required": required}
                    if field.value is not None:
                        fields[field.target.id]["default"] = annotation(field.value)
                declarations[qualified] = {"kind": "class", "bases": [annotation(b) for b in node.bases],
                                           "fields": fields}
            elif isinstance(node, ast.AnnAssign) and isinstance(node.target, ast.Name) and annotation(node.annotation) == "TypeAlias":
                qualified = f"{module}.{node.target.id}"
                scope[node.target.id] = qualified
                if node.value is None:
                    raise ValueError(f"missing alias value: {qualified}")
                declarations[qualified] = {"kind": "alias", "type": annotation(node.value)}
    roots = {
        "messages:request:stream": "message_create_params.MessageCreateParamsStreaming",
        "messages:request:nonstream": "message_create_params.MessageCreateParamsNonStreaming",
        "messages:response:stream": "raw_message_stream_event.RawMessageStreamEvent",
        "messages:response:nonstream": "message.Message",
        "count:request": "message_count_tokens_params.MessageCountTokensParams",
        "count:response": "message_tokens_count.MessageTokensCount",
        "beta:messages:request:stream": "beta.message_create_params.MessageCreateParamsStreaming",
        "beta:messages:request:nonstream": "beta.message_create_params.MessageCreateParamsNonStreaming",
        "beta:messages:response:stream": "beta.beta_raw_message_stream_event.BetaRawMessageStreamEvent",
        "beta:messages:response:nonstream": "beta.beta_message.BetaMessage",
        "beta:count:request": "beta.message_count_tokens_params.MessageCountTokensParams",
        "beta:count:response": "beta.beta_message_tokens_count.BetaMessageTokensCount",
    }
    used = {}
    pending = list(roots.values())
    while pending:
        key = pending.pop()
        if key in used:
            continue
        if key not in declarations:
            raise ValueError(f"unresolved SDK type: {key}")
        node = declarations[key]
        module = key.rsplit(".", 1)[0]
        expressions = node.get("bases", []) + ([node["type"]] if node["kind"] == "alias" else
                       [f["type"] for f in node["fields"].values()])
        dependencies = {}
        for expr in expressions:
            for part in ast.walk(ast.parse(expr, mode="eval")):
                if isinstance(part, ast.Name) and part.id in names[module]:
                    dependency = names[module][part.id]
                    if dependency not in declarations:
                        raise ValueError(f"unresolved local SDK annotation: {key}: {dependency}")
                    if dependency != key:
                        dependencies[part.id] = dependency
        used[key] = {**node, "references": dependencies}
        pending.extend(dependencies.values())
    return {"source": f"https://github.com/anthropics/anthropic-sdk-python/tree/{revision}/src/anthropic/types",
            "revision": revision, "sha256": digest(path),
            "roots": roots, "types": used,
            "notes": "Generated standard and beta SDK types; ping/error are documented SSE transport events not in the SDK message-event union."}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--openai", required=True, type=Path)
    parser.add_argument("--openai-revision", required=True)
    parser.add_argument("--anthropic", required=True, type=Path)
    parser.add_argument("--anthropic-revision", required=True)
    parser.add_argument("--gemini", required=True, type=Path)
    parser.add_argument("--output", type=Path, default=OUTPUT)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    inventory = {
        "format": 1,
        "openai": openapi_inventory(args.openai,
            ("/responses", "/chat/completions", "/responses/input_tokens", "/responses/compact"),
            ("ResponsesWebSocketStreamEvent",),
            f"https://raw.githubusercontent.com/openai/openai-openapi/{args.openai_revision}/openapi.json",
            args.openai_revision),
        "anthropic": anthropic_inventory(args.anthropic, args.anthropic_revision),
        "gemini": openapi_inventory(args.gemini, ("/{api_version}/interactions",), (),
            "https://aistudio.google.com/api-reference/interactions.openapi.json"),
    }
    data = json.dumps(inventory, ensure_ascii=False, sort_keys=True, indent=2) + "\n"
    if args.check:
        if args.output.read_text() != data:
            raise SystemExit("official structural inventory differs")
    else:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(data)
    print("Official structural inventory:", *(f"{name}={len(inventory[name].get('schemas', inventory[name].get('types', {})))}"
          for name in ("openai", "anthropic", "gemini")))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
