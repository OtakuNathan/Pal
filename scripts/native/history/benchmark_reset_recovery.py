"""Synthetic reset capture memory/time comparison; no runtime files or tools."""
from __future__ import annotations

import argparse
import gc
import json
from pathlib import Path
import resource
import time

import _pal_native_resident as native
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.llm.serde import message_to_payload


def memory() -> tuple[int | None, int]:
    # Linux VmHWM avoids inheriting the launcher process' ru_maxrss.
    status = Path("/proc/self/status")
    if status.exists():
        fields = {line.split(":")[0]: int(line.split()[1])
                  for line in status.read_text().splitlines()
                  if line.startswith(("VmRSS:", "VmHWM:"))}
        return fields.get("VmRSS"), fields["VmHWM"]
    return None, resource.getrusage(resource.RUSAGE_SELF).ru_maxrss


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--turns", type=int, default=96)
    parser.add_argument("--context-bytes", type=int, default=262_144)
    args = parser.parse_args()
    if args.turns < 1 or args.context_bytes < 1:
        parser.error("positive turns and context bytes required")
    table = native.HistoryTable(0)
    for i in range(args.turns):
        messages = [
            LLMMessageIR(MessageRole.USER, (TextPartIR("visible"),),
                         message_id=f"visible-{i}", semantic_kind="user_request"),
            LLMMessageIR(MessageRole.USER, (TextPartIR("x" * args.context_bytes),),
                         message_id=f"context-{i}", semantic_kind="pal_prompt_context"),
        ]
        payload = json.dumps({"turn_id": f"turn-{i}", "state": "settled", "revision": 0,
                              "metadata": {}, "messages": [message_to_payload(m) for m in messages]},
                             separators=(",", ":"))
        code, diagnostic, ticket, _ = table.prepare(1, (payload,))
        assert code == 0, diagnostic
        assert table.publish(ticket)[0] == 0
    del messages, payload
    gc.collect()
    before_rss, before_peak = memory()
    started = time.perf_counter()
    recovery, archive = table.checkpoint_reset_archive(("reset-benchmark", "incarnation", "UTC"))
    elapsed = time.perf_counter() - started
    assert recovery[0] == 0 and archive[0] == 0
    after_rss, after_peak = memory()
    print(json.dumps({
        "abi": native.HISTORY_RESET_ARCHIVE_ENABLED, "turns": args.turns,
        "context_bytes": args.context_bytes, "elapsed_ms": elapsed * 1000,
        "rss_before_kib": before_rss, "rss_after_kib": after_rss,
        "peak_before": before_peak, "peak_after": after_peak,
        "peak_units": "KiB on Linux, bytes on macOS",
    }))
    del recovery, archive, table
    gc.collect()


if __name__ == "__main__":
    main()
