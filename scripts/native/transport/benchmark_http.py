"""Offline transport-only comparison, independent interpreters.

This is not a whole Pal PSS benchmark. The parent owns the loopback server;
the measured child owns either the SDK or the existing native Resident loop.
"""
from __future__ import annotations

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import math
import os
from pathlib import Path
import select
import statistics
import subprocess
import sys
import threading
import time


def pss_kib() -> int | None:
    path = Path("/proc/self/smaps_rollup")
    if not path.exists():
        return None
    for line in path.read_text().splitlines():
        if line.startswith("Pss:"):
            return int(line.split()[1])
    return None


def measure(mode: str, url: str, count: int) -> None:
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.ir import WireShape
    from pal.llm.transport import DirectEndpointTransport
    from pal.llm.transport_contracts import EncodedTransportRequest

    before = pss_kib()
    session = port = None
    if mode == "native":
        from _pal_native_resident import LiveSession
        from pal.foundation.native_http import NativeHttpTransport
        session = LiveSession(2, 16, False, False)
        port = NativeHttpTransport(session, direct=True)
    spec = LLMEndpointSpec(
        endpoint_id="bench-model", provider="bench", model_id="model",
        display_name="loopback", wire_shape="openai_completion", base_url=url,
        auth_kind="api_key_ref", credential_ref="dummy",
        context_window=200000, max_output_tokens=4096, thinking_levels_blob=("off",),
        default_thinking_level="off", supports_tools=True, supports_streaming=False,
        supports_vision=False, input_modalities_blob=("text",), output_modalities_blob=("text",),
        priority=0, enabled=True, capabilities_blob={}, notes=None,
    )
    transport = DirectEndpointTransport(credential_resolver=lambda _: "dummy", native_http=port)
    bound = transport.bind(spec)
    payload = {"model": "model", "messages": [{"role": "user", "content": "abcd " * 16000}]}
    latencies = []
    cpu = 0.0
    try:
        for i in range(count + 1):
            started, cpu_start = time.perf_counter(), time.process_time()
            frames = list(bound.frames(EncodedTransportRequest(str(i), WireShape.OPENAI_COMPLETION,
                                                                5, payload, False)))
            assert frames and frames[-1].payload["choices"][0]["message"]["content"] == "offline"
            if i:
                latencies.append((time.perf_counter() - started) * 1000)
                cpu += time.process_time() - cpu_start
        after = pss_kib()
        print(json.dumps({
            "mode": mode, "requests": count, "baseline_pss_kib": before, "warm_pss_kib": after,
            "p50_ms": statistics.median(latencies), "p95_ms": sorted(latencies)[max(0, math.ceil(.95 * len(latencies)) - 1)],
            "cpu_seconds": cpu, "openai_loaded": "openai" in sys.modules,
            "anthropic_loaded": "anthropic" in sys.modules,
        }))
    finally:
        transport.close()
        if port:
            port.close()
        if session:
            session.request_stop()
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                if any(item["type"] == "stopped" for item in json.loads(session.drain_json())):
                    break
                select.select([session.wake_fd()], [], [], .1)
            else:
                raise RuntimeError("native owner did not stop")
            session.join_json()


def parent(build: Path, count: int, repeats: int) -> None:
    received = []
    response = json.dumps({
        "id": "bench", "object": "chat.completion", "created": 1, "model": "model",
        "choices": [{"index": 0, "message": {"role": "assistant", "content": "offline"}, "finish_reason": "stop"}],
        "usage": {"prompt_tokens": 16000, "completion_tokens": 1, "total_tokens": 16001},
    }).encode()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        def log_message(self, *_):
            pass
        def do_POST(self):
            assert self.path == "/v1/chat/completions"
            received.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(response)))
            self.end_headers()
            self.wfile.write(response)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    rows = []
    try:
        root = Path(__file__).resolve().parents[3]
        env = {**os.environ, "PYTHONPATH": os.pathsep.join((str(build.resolve()), str(root / "python"), str(root))),
               "NO_PROXY": "localhost,127.0.0.1", "no_proxy": "localhost,127.0.0.1"}
        for _ in range(repeats):
            for mode in ("sdk", "native"):
                result = subprocess.run([sys.executable, __file__, "--child", mode,
                    "--url", f"http://127.0.0.1:{server.server_port}/v1", "--count", str(count)],
                    env=env, check=True, capture_output=True, text=True, timeout=60)
                rows.append(json.loads(result.stdout.strip().splitlines()[-1]))
        assert len(received) == repeats * 2 * (count + 1)
        assert all(row == received[0] for row in received)
        print(json.dumps({"identical_json_requests": True, "runs": rows}, indent=2))
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path)
    parser.add_argument("--child", choices=("sdk", "native"))
    parser.add_argument("--url")
    parser.add_argument("--count", type=int, default=10)
    parser.add_argument("--repeats", type=int, default=3)
    args = parser.parse_args()
    if args.child:
        measure(args.child, args.url, args.count)
    else:
        parent(args.build, args.count, args.repeats)
