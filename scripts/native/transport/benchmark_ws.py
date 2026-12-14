"""Independent process measurement of the persistent WebSocket compatibility paths."""
from __future__ import annotations

import argparse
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

from benchmark_http import pss_kib


def measure(mode: str, url: str, count: int, resident_baseline: bool = False) -> None:
    from pal.llm.ir import WireShape
    from pal.llm.transport_contracts import AuthenticatedTransportRequest
    from pal.llm.websocket_transport import ResponsesWebSocketTransport

    baseline = pss_kib()
    session = port = None
    if mode == "native" or resident_baseline:
        from _pal_native_resident import LiveSession
        session = LiveSession(2, 16, False, False)
    if mode == "native":
        from pal.foundation.native_websocket import NativeWebSocketTransport
        port = NativeWebSocketTransport(session, direct=True)
    transport = ResponsesWebSocketTransport(native_port=port)
    payload = {"model": "model", "input": [{"role": "user", "content": "abcd " * 16000}]}
    durations = []; cpu = 0.0
    try:
        for i in range(count + 1):
            request = AuthenticatedTransportRequest(str(i), "bench", WireShape.OPENAI_RESPONSE,
                "dummy", url, 5, payload, True)
            start, cpu_start = time.perf_counter(), time.process_time()
            frames = list(transport.frames(request))
            assert frames[-1].payload["type"] == "response.completed"
            if i:
                durations.append((time.perf_counter() - start)*1000)
                cpu += time.process_time()-cpu_start
        print(json.dumps({"mode": mode, "requests": count, "baseline_pss_kib": baseline,
            "warm_pss_kib": pss_kib(), "p50_ms": statistics.median(durations),
            "p95_ms": sorted(durations)[math.ceil(.95*len(durations))-1], "cpu_seconds": cpu,
            "websockets_loaded": "websockets" in sys.modules, "openai_loaded": "openai" in sys.modules}))
    finally:
        transport.close()
        if session:
            session.request_stop()
            deadline = time.monotonic()+5
            while time.monotonic()<deadline:
                if any(x["type"]=="stopped" for x in json.loads(session.drain_json())):
                    break
                select.select([session.wake_fd()], [], [], .1)
            else:
                raise RuntimeError("native owner did not stop")
            session.join_json()


def parent(build: Path, count: int, repeats: int, resident_baseline: bool = False) -> None:
    from websockets.sync.server import serve
    from websockets.exceptions import ConnectionClosed
    received = []; connections = []
    result = json.dumps({"type": "response.completed", "response": {"id": "offline", "status": "completed"}})
    def handler(socket):
        connections.append(socket.request.path)
        try:
            while True:
                received.append(json.loads(socket.recv(timeout=10)))
                socket.send(result)
        except ConnectionClosed:
            pass
    rows = []
    with serve(handler, "127.0.0.1", 0, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        try:
            root = Path(__file__).resolve().parents[3]
            env = {**os.environ, "PYTHONPATH": os.pathsep.join((str(build.resolve()), str(root/"python"), str(root))),
                "NO_PROXY": "localhost,127.0.0.1", "no_proxy": "localhost,127.0.0.1"}
            for _ in range(repeats):
                for mode in ("python", "native"):
                    flags = ["--resident-baseline"] if resident_baseline else []
                    output = subprocess.run([sys.executable, __file__, "--child", mode,
                        "--url", f"http://127.0.0.1:{server.socket.getsockname()[1]}/v1", "--count", str(count), *flags],
                        check=True, capture_output=True, text=True, env=env, timeout=60)
                    rows.append(json.loads(output.stdout.strip().splitlines()[-1]))
            assert len(connections)==2*repeats
            assert len(received)==2*repeats*(count+1)
            assert all(item==received[0] for item in received)
            print(json.dumps({"identical_json_requests": True, "resident_in_both_modes": resident_baseline, "connections": len(connections), "runs": rows}, indent=2))
        finally:
            server.shutdown(); thread.join(2)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path)
    parser.add_argument("--child", choices=("python", "native"))
    parser.add_argument("--url")
    parser.add_argument("--count", type=int, default=10)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--resident-baseline", action="store_true")
    args = parser.parse_args()
    if args.child:
        measure(args.child, args.url, args.count, args.resident_baseline)
    else:
        parent(args.build, args.count, args.repeats, args.resident_baseline)
