"""Synthetic native checkpoint capture benchmark; no runtime or external effects."""
from __future__ import annotations

import argparse
import gc
import json
import time

import _pal_native_resident as native
from benchmark_reset_recovery import memory
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.llm.serde import message_to_payload


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--turns", type=int, default=96)
    parser.add_argument("--context-bytes", type=int, default=262_144)
    parser.add_argument("--mode", choices=("full", "same", "delta"), default="full")
    args = parser.parse_args()
    if args.turns < 1 or args.context_bytes < 1:
        parser.error("positive turns and context bytes required")
    table = native.HistoryTable(0)

    def put(index: int, revision: int) -> None:
        message = LLMMessageIR(MessageRole.USER, (TextPartIR("x" * args.context_bytes),),
                               message_id=f"visible-{index}", semantic_kind="user_request")
        payload = json.dumps({"turn_id": f"turn-{index}", "state": "settled", "revision": revision,
                              "metadata": {}, "messages": [message_to_payload(message)]},
                             separators=(",", ":"))
        code, diagnostic, ticket, _ = table.prepare(1 if not revision else 2, (payload,))
        assert code == 0, diagnostic
        assert table.publish(ticket)[0] == 0

    for i in range(args.turns):
        put(i, 0)
    prior = (0, ())
    if args.mode != "full":
        initial = table.checkpoint(prior)
        assert initial[0] == 0, initial[1]
        prior = initial[2:4]
        del initial
        if args.mode == "delta":
            put(args.turns - 1, 1)
    gc.collect()
    before_rss, before_peak = memory()
    start = time.perf_counter()
    capture = table.checkpoint(prior)
    elapsed = time.perf_counter() - start
    assert capture[0] == 0, capture[1]
    after_rss, after_peak = memory()
    print(json.dumps({
        "mode": args.mode, "turns": args.turns, "context_bytes": args.context_bytes,
        "elapsed_ms": elapsed * 1000, "rss_before_kib": before_rss, "rss_after_kib": after_rss,
        "peak_before": before_peak, "peak_after": after_peak,
        "payload_bytes": len(native.read_checkpoint_payload(capture[4])),
    }))


if __name__ == "__main__":
    main()
