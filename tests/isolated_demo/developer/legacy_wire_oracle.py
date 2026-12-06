"""Isolated legacy-codec oracle, invoked by an external differential test.

This script imports no implementation from the invoking checkout. It receives
only a canonical JSON fixture on stdin and a frozen legacy source root.
"""
from __future__ import annotations

import json
from pathlib import Path
import sys


def main() -> None:
    source = (Path(sys.argv[1]).resolve() / "src").resolve()
    sys.path.insert(0, str(source))

    from pal.llm.ir import GenerationPolicyIR, LLMRequestIR, WireShape
    from pal.llm.serde import message_from_payload
    from pal.llm.shapes import ShapeContext, codec_for_shape
    from pal.shared.json_values import thaw_json
    from pal.shared.tool_protocol import ToolDefinitionIR

    fixture = json.load(sys.stdin)
    shape = WireShape(fixture["shape"])
    context = ShapeContext(shape, fixture["endpoint"], fixture["model"])
    codec = codec_for_shape(shape)
    payloads = []
    for record in fixture["requests"]:
        request = LLMRequestIR(
            messages=tuple(message_from_payload(message) for message in record["messages"]),
            tools=tuple(ToolDefinitionIR(**tool) for tool in record["tools"]),
            policy=GenerationPolicyIR(**record["policy"]),
            model_hint=record["model_hint"],
            logical_scope_id=record["logical_scope_id"],
            metadata=record["metadata"],
            request_instructions=record["request_instructions"],
        )
        encoded = codec.encode(request, context)
        payloads.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})

    # Refuse accidental imports of the current implementation or an installed
    # Pal package: the oracle is the separate, pinned legacy source.
    for name, module in tuple(sys.modules.items()):
        if name == "pal" or name.startswith("pal."):
            path = getattr(module, "__file__", None)
            if path is not None and not Path(path).resolve().is_relative_to(source):
                raise RuntimeError(f"legacy oracle loaded foreign module {name}")
    json.dump(payloads, sys.stdout, ensure_ascii=False, allow_nan=False)


if __name__ == "__main__":
    main()
