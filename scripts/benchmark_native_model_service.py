#!/usr/bin/env python3
"""Provider-free model-service A/B, with a frozen L and one changing R.

Run each engine in its own process with test dependencies and the coherent
native build on PYTHONPATH. The only endpoint is an ephemeral local HTTP
server; the only credential is a synthetic fixture key. Linux VmRSS is
reported separately from peak RSS. Compare the canonical wire digests.
"""

from __future__ import annotations

import argparse
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import resource
import socket
import statistics
import tempfile
import threading
import time

from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import (
    GenerationPolicyIR,
    LLMMessageIR,
    LLMRequestIR,
    MessageRole,
    NativeHistoryProjection,
    NativeProjectedMessages,
    PromptRegionIR,
    TextPartIR,
)
from pal.llm.runtime import EndpointResolver, LLMRuntime
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import Settings, endpoint


def rss_kib() -> int:
    for line in Path("/proc/self/status").read_text().splitlines():
        if line.startswith("VmRSS:"):
            return int(line.split()[1])
    raise RuntimeError("Linux VmRSS unavailable")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", choices=("native", "python"))
    parser.add_argument("--rounds", type=int, default=40)
    parser.add_argument("--history", type=int, default=400)
    args = parser.parse_args()
    if not 1 <= args.history <= 400 or args.rounds < 1:
        parser.error("history must be 1–400 (fixture capacity), rounds must be positive")

    wires: list[str] = []

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def setup(self):
            super().setup()
            self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

        def log_message(self, *_):
            pass

        def do_POST(self):
            assert self.headers.get("Authorization") == "Bearer synthetic-key"
            raw = self.rfile.read(int(self.headers["Content-Length"]))
            body = json.loads(raw)
            if body.get("stream") is False:
                body.pop("stream")  # Completion's omitted default is false.
            canonical = json.dumps(body, sort_keys=True, ensure_ascii=False, separators=(",", ":"))
            wires.append(sha256(canonical.encode()).hexdigest())
            payload = json.dumps({
                "id": "fixture", "object": "chat.completion", "created": 0, "model": "local",
                "choices": [{
                    "index": 0, "message": {"role": "assistant", "content": "ok"},
                    "finish_reason": "stop",
                }],
                "usage": {"prompt_tokens": 10000, "completion_tokens": 2, "total_tokens": 10002},
            }).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    os.environ["PAL_BENCHMARK_KEY"] = "synthetic-key"
    os.environ["NO_PROXY"] = os.environ["no_proxy"] = "127.0.0.1"

    try:
        with tempfile.TemporaryDirectory(prefix="pal-model-bench-") as root:
            ep = endpoint(
                "bench", "local", provider="test",
                base_url=f"http://127.0.0.1:{server.server_port}/v1",
                wire_shape="openai_completion", transport="http", supports_streaming=False,
                max_output_tokens=128, thinking_levels_blob=["off"], default_thinking_level="off",
                context_window=100000, credential_ref="PAL_BENCHMARK_KEY",
                capabilities_blob={"prompt_cache": {"enabled": False}},
            )
            preamble = (LLMMessageIR(
                MessageRole.SYSTEM, (TextPartIR("stable fixture"),),
                message_id="stable", prompt_region=PromptRegionIR.STABLE_SYSTEM,
            ),)
            history = tuple(
                LLMMessageIR(
                    MessageRole.USER if i % 2 == 0 else MessageRole.ASSISTANT,
                    (TextPartIR(f"item {i} " + ("context " * 24)),),
                    message_id=f"h{i}", prompt_region=PromptRegionIR.SETTLED_HISTORY,
                )
                for i in range(args.history)
            )
            native_reads = 0

            if args.engine == "native":
                import _pal_native_resident as native

                from pal.llm.native_model_invocation import NativeProjectionBridge
                from pal.llm.native_model_service import NativeModelHost
                from pal.memory.native_turn_storage import native_turn_table_factory
                from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore

                host = NativeModelHost(native)
                host.configure_secrets(Path(root))

                def forbidden(*_):
                    raise RuntimeError("native fixture entered Python provider path")

                invoker = ShapeEndpointInvoker(
                    transport=DirectEndpointTransport(credential_resolver=forbidden),
                    native_model_host=host, native_model_auto=True, native_model_required=True,
                    native_projection_bridge=NativeProjectionBridge(host, direct=True),
                )
                turn = L1TurnIR("history", history, L1TurnState.SETTLED)
                store = L1TurnStore((turn,), table_factory=native_turn_table_factory(native))
                batch = store.native_projection_batch(turn)
                assert batch is not None and batch.facts is not None

                def read():
                    nonlocal native_reads
                    native_reads += 1
                    return history

                def messages(right):
                    view = NativeProjectedMessages(preamble, (batch,), right, read)
                    return view, NativeHistoryProjection(len(preamble), (batch,), view)
            else:
                invoker = ShapeEndpointInvoker(
                    transport=DirectEndpointTransport(credential_resolver=lambda _: "synthetic-key"),
                )

                def messages(right):
                    return (*preamble, *history, *right), None

            runtime = LLMRuntime(
                EndpointResolver(endpoints=(ep,)), Settings("bench"), endpoint_invoker=invoker,
            )
            try:
                base_rss = rss_kib()
                timings = []
                for i in range(args.rounds + 5):
                    right = (LLMMessageIR(
                        MessageRole.USER, (TextPartIR(f"active {i}"),),
                        message_id="active", prompt_region=PromptRegionIR.ACTIVE_INPUT,
                    ),)
                    value, projection = messages(right)
                    req = LLMRequestIR(
                        value, (), GenerationPolicyIR(128), logical_scope_id="pal:resident",
                        metadata={"turn_id": "benchmark"}, native_history_projection=projection,
                    )
                    start = time.perf_counter_ns()
                    out = runtime._generate_response(req).response
                    elapsed = (time.perf_counter_ns() - start) / 1000
                    assert out.text == "ok" and out.finish_reason.value == "stop", out.text
                    if i >= 5:
                        timings.append(elapsed)
                assert len(wires) == args.rounds + 5
                if args.engine == "native":
                    assert native_reads == 0
                print(json.dumps({
                    "engine": args.engine, "history": args.history, "rounds": args.rounds,
                    "median_us": statistics.median(timings),
                    "p95_us": sorted(timings)[max(0, int(len(timings) * .95) - 1)],
                    "rss_after_init_kib": base_rss, "rss_after_kib": rss_kib(),
                    "peak_kib": resource.getrusage(resource.RUSAGE_SELF).ru_maxrss,
                    "materialized_native_left_reads": native_reads,
                    "wire_digest": sha256("".join(wires).encode()).hexdigest(),
                }), flush=True)
            finally:
                runtime.close()
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


if __name__ == "__main__":
    main()
