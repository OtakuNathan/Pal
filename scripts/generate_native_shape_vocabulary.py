#!/usr/bin/env python3
"""Generate exhaustive official finite-name languages from the structural snapshot.

The generated header recognizes names, not admission. A recognized hosted
tool, unsupported modality or unknown semantic combination must still be
refused by the shape/profile. This separates protocol vocabulary completeness
from semantic implementation and prevents a new official branch being
misdiagnosed as a misspelled type.
"""

from __future__ import annotations

import argparse
import ast
import hashlib
import json
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
SNAPSHOT = ROOT / "spec/llm/protocols/official_shape_snapshot.json"
REPORT = ROOT / "spec/llm/protocols/official_response_vocabulary.json"
HEADER = ROOT / "src/model/shapes/official_wire_vocabulary.inc"
PREFIX = "#/components/schemas/"


def literal_values(field: dict) -> list[str]:
    if "const" in field:
        return [field["const"]] if isinstance(field["const"], str) else []
    if "enum" in field:
        return [x for x in field["enum"] if isinstance(x, str)]
    return [x for child in field.get("anyOf", []) + field.get("oneOf", []) for x in literal_values(child)]


def object_fields(schemas: dict, node: dict) -> tuple[dict, set[str]]:
    if "$ref" in node:
        parts, required = object_fields(schemas, schemas[node["$ref"].removeprefix(PREFIX)])
    else:
        parts, required = {}, set()
    for component in node.get("allOf", []):
        p, r = object_fields(schemas, component)
        parts.update(p)
        required.update(r)
    parts.update(node.get("properties", {}))
    required.update(node.get("required", []))
    return parts, required


def records(schemas: dict, root: str, discriminator: str) -> dict:
    node = schemas[root]
    alts = node.get("oneOf", node.get("anyOf"))
    if not alts:
        raise ValueError(f"not a union: {root}")
    result = {}
    for alt in alts:
        fields, required = object_fields(schemas, alt)
        tags = literal_values(fields[discriminator])
        if not tags:
            raise ValueError(f"unresolved discriminator: {root}: {alt}")
        for tag in tags:
            if tag in result:
                raise ValueError(f"duplicate discriminator {root}: {tag}")
            result[tag] = {
                "schema": alt.get("$ref", "").removeprefix(PREFIX) or "inline",
                "fields": sorted(fields),
                "required": sorted(required),
            }
    return result


def enum_record(values: list[str]) -> dict:
    return {tag: {} for tag in sorted(set(values))}


def field_record(schemas: dict, node: dict) -> dict:
    fields, required = object_fields(schemas, node)
    return {field: {"required": field in required} for field in sorted(fields)}


def sdk_literals(expr: str) -> list[str]:
    for node in ast.walk(ast.parse(expr, mode="eval")):
        if isinstance(node, ast.Subscript) and isinstance(node.value, ast.Name) and node.value.id == "Literal":
            values = node.slice.elts if isinstance(node.slice, ast.Tuple) else [node.slice]
            return [x.value for x in values if isinstance(x, ast.Constant) and isinstance(x.value, str)]
    return []


def sdk_records(types: dict, root: str) -> dict:
    result = {}
    for qualified in types[root]["references"].values():
        item = types[qualified]
        fields = item["fields"]
        tags = sdk_literals(fields["type"]["type"])
        if not tags:
            raise ValueError(f"unresolved SDK discriminator: {qualified}")
        for tag in tags:
            if tag in result:
                raise ValueError(f"duplicate SDK discriminator {root}: {tag}")
            result[tag] = {"schema": qualified, "fields": sorted(fields),
                           "required": sorted(name for name, f in fields.items() if f["required"])}
    return result


def inventory(snapshot: dict) -> dict:
    o = snapshot["openai"]["schemas"]
    g = snapshot["gemini"]["schemas"]
    a = snapshot["anthropic"]["types"]
    stream = o["CreateChatCompletionStreamResponse"]
    complete = o["CreateChatCompletionResponse"]
    response_fields, _ = object_fields(o, o["Response"])
    families = {
        "ResponsesEvent": records(o, "ResponseStreamEvent", "type"),
        "ResponsesRootFields": field_record(o, o["Response"]),
        "ResponsesStatus": enum_record(literal_values(response_fields["status"])),
        "ResponsesIncompleteReason": enum_record(literal_values(
            response_fields["incomplete_details"]["anyOf"][0]["properties"]["reason"])),
        "ResponsesOutputItem": records(o, "OutputItem", "type"),
        "ResponsesOutputContent": records(o, "OutputContent", "type"),
        "ResponsesAnnotation": records(o, "Annotation", "type"),
        "ResponsesCaller": records(o, "ToolCallCaller", "type"),
        "ResponsesMessageFields": field_record(o, o["OutputMessage"]),
        "ResponsesReasoningFields": field_record(o, o["ReasoningItem"]),
        "ResponsesFunctionFields": field_record(o, o["FunctionToolCall"]),
        "CompletionStreamRootFields": field_record(o, stream),
        "CompletionRootFields": field_record(o, complete),
        "CompletionChoiceFields": field_record(o, stream["properties"]["choices"]["items"]),
        "CompletionMessageFields": field_record(o, o["ChatCompletionResponseMessage"]),
        "CompletionDeltaFields": field_record(o, o["ChatCompletionStreamResponseDelta"]),
        "CompletionFinish": enum_record(literal_values(
            stream["properties"]["choices"]["items"]["properties"]["finish_reason"])),
        "AnthropicEvent": sdk_records(a, "raw_message_stream_event.RawMessageStreamEvent"),
        "AnthropicContent": sdk_records(a, "content_block.ContentBlock"),
        "AnthropicDelta": sdk_records(a, "raw_content_block_delta.RawContentBlockDelta"),
        "AnthropicCaller": sdk_records(a, "tool_use_block.Caller"),
        "AnthropicCitation": sdk_records(a, "text_citation.TextCitation"),
        "AnthropicStop": enum_record(sdk_literals(a["stop_reason.StopReason"]["type"])),
        "AnthropicBetaEvent": sdk_records(a, "beta.beta_raw_message_stream_event.BetaRawMessageStreamEvent"),
        "AnthropicBetaContent": sdk_records(a, "beta.beta_content_block.BetaContentBlock"),
        "AnthropicBetaDelta": sdk_records(a, "beta.beta_raw_content_block_delta.BetaRawContentBlockDelta"),
        "AnthropicBetaStop": enum_record(sdk_literals(a["beta.beta_stop_reason.BetaStopReason"]["type"])),
        "AnthropicMessageFields": {name: {"required": f["required"]} for name, f in a["message.Message"]["fields"].items()},
        "AnthropicMessageDeltaFields": {name: {"required": f["required"]}
                                          for name, f in a["raw_message_delta_event.Delta"]["fields"].items()},
        "AnthropicUsageFields": {name: {"required": f["required"]}
                                  for name, f in a["usage.Usage"]["fields"].items()},
        "AnthropicDeltaUsageFields": {name: {"required": f["required"]}
                                       for name, f in a["message_delta_usage.MessageDeltaUsage"]["fields"].items()},
        "AnthropicUsageServiceTier": enum_record(sdk_literals(a["usage.Usage"]["fields"]["service_tier"]["type"])),
        "GeminiEvent": records(g, "InteractionSseEvent", "event_type"),
        "GeminiStep": records(g, "Step", "type"),
        "GeminiDelta": records(g, "StepDeltaData", "type"),
        "GeminiContent": records(g, "Content", "type"),
        "GeminiAnnotation": records(g, "Annotation", "type"),
        "GeminiStatus": enum_record(literal_values(g["Interaction"]["properties"]["status"])),
        "GeminiInteractionFields": field_record(g, g["Interaction"]),
    }
    # The SDK surfaces these as transport events rather than message events.
    # They are documented in the official streaming guide.
    families["AnthropicEvent"]["ping"] = {"schema": "documented SSE", "fields": ["type"], "required": ["type"]}
    families["AnthropicEvent"]["error"] = {"schema": "documented SSE", "fields": ["error", "type"], "required": ["error", "type"]}
    return families


def header(families: dict, source_hash: str) -> str:
    lines = [
        "// Generated by scripts/generate_native_shape_vocabulary.py; do not edit.",
        f"// Structural inventory SHA-256: {source_hash}",
        "#pragma once",
        '#include "wire_dfa.hpp"',
        "",
        "namespace pal::native_v1::model::shapes::official_wire {",
        "enum class Known : std::uint8_t { name };",
        "using wire_dfa::Literal;",
        "using wire_dfa::Name;",
        "using wire_dfa::NameDfa;",
        "",
    ]
    for family, records in sorted(families.items()):
        lines.append(f"using {family} = NameDfa<Known,")
        values = sorted(records)
        for i, value in enumerate(values):
            lines.append(f'    Name<Literal{{{json.dumps(value)}}}, Known::name>{"," if i + 1 < len(values) else ">;"}')
        lines.append("")
    lines.append("#ifdef PAL_OFFICIAL_WIRE_VERIFY")
    for family, records in sorted(families.items()):
        for name in sorted(records):
            lines.append(f"static_assert({family}::match({json.dumps(name)}) == Known::name);")
        lines.append(f"static_assert(!{family}::match(\"\"));")
        # Appending a character cannot accidentally accept a truncated prefix.
        unknown = "__pal_undefined_official_name__"
        assert unknown not in records
        lines.append(f"static_assert(!{family}::match({json.dumps(unknown)}));")
    lines.extend(["#endif", "}", ""])
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    source_bytes = SNAPSHOT.read_bytes()
    families = inventory(json.loads(source_bytes))
    sha = hashlib.sha256(source_bytes).hexdigest()
    report = json.dumps({"format": 1, "snapshot_sha256": sha, "families": families},
                        sort_keys=True, indent=2) + "\n"
    contents = ((REPORT, report), (HEADER, header(families, sha)))
    for path, data in contents:
        if args.check:
            if path.read_text() != data:
                raise SystemExit(f"official vocabulary differs: {path}")
        else:
            path.write_text(data)
    print("Official vocabulary:", sum(len(v) for v in families.values()), "names across", len(families), "families")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
