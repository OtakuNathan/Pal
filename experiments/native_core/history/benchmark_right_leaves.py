"""Measure physical R publication, excluding setup and explicit transcript reads.

Use the same script with the previous and current installed native images.
No network, live runtime, or plugin invocation is involved.
"""
from __future__ import annotations

import argparse
import json
from math import ceil
from statistics import median
from time import perf_counter_ns

from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.llm.serde import message_to_payload
from pal.memory.native_turn_storage import _encode, _typed_tool_result_wire
from pal.memory.turn_ir import L1TurnIR
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR


def message(index: int, size: int) -> LLMMessageIR:
    return LLMMessageIR(MessageRole.USER, (TextPartIR("x" * size),), message_id=f"u{index}")


def wire(value: LLMMessageIR) -> str:
    return json.dumps(message_to_payload(value), separators=(",", ":"), allow_nan=False)


def new_table(native, payload):
    table = native.HistoryTable(0)
    code, diagnostic, ticket, _ = table.prepare(1, (payload,))
    assert code == 0, diagnostic
    assert table.publish(ticket)[0] == 0
    return table


def append_context(table, authored):
    receipt = table.prepare_context("r", (1, (authored,), None, "", "null", ""), False)
    assert receipt[0] == 0 and receipt[4], receipt[:2]
    assert table.publish(receipt[2])[0] == 0
    return receipt[3]


def measure(profile: str, count: int, size: int, samples: int) -> dict:
    import _pal_native_resident as native

    base = L1TurnIR("r", tuple(message(i, size) for i in range(count if profile != "segmented-context" else 1)))
    payload = _encode(base)
    assistant = wire(LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("call", "probe", {}),), message_id="assistant"))
    result = _typed_tool_result_wire(ToolResultIR("call", "probe", "ok"), None)
    addition = wire(message(count, 64))
    times = []
    if profile == "segmented-context":
        table = new_table(native, payload)
        for i in range(1, count):
            append_context(table, wire(message(i, size)))
        for i in range(samples + 8):
            authored = wire(message(count + i, size))
            start = perf_counter_ns()
            token = append_context(table, authored)
            time = (perf_counter_ns() - start) / 1000
            if i >= 8:
                times.append(time)
        extent = count + samples + 8
        expected = f"u{extent - 1}"
    else:
        for i in range(samples + 8):
            table = new_table(native, payload)
            if profile == "flat-tool":
                assert table.stream_assistant("r", assistant)[0] == 0
                start = perf_counter_ns()
                receipt = table.prepare_typed_tool_result("r", "result", result, "", True, False)
                assert receipt[0] == 0 and receipt[4] is not None, receipt[:2]
                assert table.publish(receipt[2])[0] == 0
                token = receipt[3]
                time = (perf_counter_ns() - start) / 1000
                extent, expected = count + 2, "result"
            else:
                start = perf_counter_ns()
                token = append_context(table, addition)
                time = (perf_counter_ns() - start) / 1000
                extent, expected = count + 1, f"u{count}"
            if i >= 8:
                times.append(time)
    code, diagnostic, rendered = table.read("r", token)
    assert code == 0, diagnostic
    messages = json.loads(rendered)["messages"]
    assert len(messages) == extent and messages[-1]["message_id"] == expected
    assert messages[0]["message_id"] == "u0"
    return {"profile": profile, "prefix_messages": count, "bytes_per_message": size, "samples": samples,
            "median_us": round(median(times), 3), "p95_us": round(sorted(times)[ceil(.95 * len(times)) - 1], 3)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=("flat-tool", "flat-context", "segmented-context"))
    parser.add_argument("--messages", type=int, required=True)
    parser.add_argument("--bytes", type=int, required=True)
    parser.add_argument("--samples", type=int, default=41)
    args = parser.parse_args()
    if min(args.messages, args.bytes, args.samples) <= 0:
        parser.error("positive workload sizes required")
    print(json.dumps(measure(args.profile, args.messages, args.bytes, args.samples)))
