"""Compare two private resident processes with a stub or loopback SSE workload.

Linux-only process metrics. No external provider requests or existing runtime roots.
Results cover the resident process, not its sidecars or the client process.
"""
from __future__ import annotations

import argparse
import asyncio
import contextlib
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile
import time
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from uuid import uuid4

from pal.channel.endpoints.socket_protocol import read_socket_message
from pal.llm import LLMEndpointRepository, RuntimeSettingRepository
from pal.memory.persistence.journal import ResidentJournalStore
from pal.socket_client import default_socket_path
from pal.tty.session import SocketSession
from pal.wizard import WizardService


def process_metrics(pid: int) -> tuple[float, int, int]:
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    cpu_seconds = (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")
    memory = dict((line.split()[0], int(line.split()[1]))
                  for line in Path(f"/proc/{pid}/smaps_rollup").read_text().splitlines()
                  if line.startswith(("Pss:", "Rss:")))
    return cpu_seconds, memory["Pss:"], memory["Rss:"]


def provision(root: Path, provider_url: str | None = None) -> None:
    provisioned = WizardService().provision_stub_runtime(root)
    try:
        endpoint = LLMEndpointRepository().get("stub-stub-model")
        endpoint.context_window = 200_000
        endpoint.max_output_tokens = 8192
        endpoint.save()
        if provider_url is None:
            RuntimeSettingRepository().set_active_llm_endpoint_id("stub-stub-model")
        else:
            LLMEndpointRepository().upsert(endpoint_id="test-loopback", provider="test", model_id="loopback",
                display_name="Private loopback", wire_shape="openai_completion", base_url=provider_url,
                auth_kind="api_key_ref", credential_ref="PAL_BENCHMARK_LOCAL_KEY",
                context_window=200000, max_output_tokens=8192, thinking_levels_blob=["off"],
                default_thinking_level="off", supports_tools=True, supports_streaming=True, supports_vision=False,
                input_modalities_blob=["text"], output_modalities_blob=["text"], priority=0,
                enabled=True, capabilities_blob={})
            RuntimeSettingRepository().set_active_llm_endpoint_id("test-loopback")
    finally:
        provisioned.database.close()


async def measure(root: Path, backend: str, messages: int, provider_url: str | None = None) -> dict:
    provision(root, provider_url)
    socket = default_socket_path(root)
    latencies: list[float] = []
    pss_samples: list[int] = []
    rss_samples: list[int] = []
    with (root / "benchmark.log").open("w") as log:
        flags = ["--native-core"] if backend == "native" else ["--python-core"]
        from pal.core.native_profile import _PILOTS
        environment = {name: value for name, value in os.environ.items() if name not in _PILOTS.values()}
        environment.update(PAL_BENCHMARK_LOCAL_KEY="local-only-benchmark", NO_PROXY="127.0.0.1,localhost",
                           no_proxy="127.0.0.1,localhost")
        child = subprocess.Popen([sys.executable, "-m", "pal.main", "run", *flags, "--runtime-root", str(root)],
                                 stdout=log, stderr=subprocess.STDOUT, env=environment)
        try:
            async with asyncio.timeout(90):
                while not socket.is_socket():
                    if child.poll() is not None:
                        raise RuntimeError(f"{backend} exited during startup; see {root / 'benchmark.log'}")
                    await asyncio.sleep(0.05)

            async def ask(text: str) -> None:
                async with asyncio.timeout(60):
                    reader, writer = await asyncio.open_unix_connection(str(socket))
                    session = SocketSession(reader, writer, read_message=read_socket_message, request_id_factory=uuid4)
                    try:
                        request = await session.send(text)
                        chunks = []
                        terminal = {}
                        async for payload in session.stream_response(request):
                            if payload.get("type") == "text_delta":
                                chunks.append(str(payload.get("text", "")))
                            if payload.get("type") in {"done", "llm_done", "error"}:
                                terminal = payload
                        answer = terminal.get("final_text") or "".join(chunks)
                        expected = "stub response" if provider_url is None else "private loopback response"
                        if terminal.get("finish_reason") not in {"stub", "stop", "fallback"} or expected not in answer:
                            raise AssertionError(f"{backend} returned {terminal!r}, {answer!r}")
                    finally:
                        await session.aclose()

            # The first request warms lazy imports and provider/tokenizer caches.
            await ask("warmup")
            await asyncio.sleep(1)
            cpu_start, pss_start, rss_start = process_metrics(child.pid)
            pss_samples.append(pss_start)
            rss_samples.append(rss_start)

            async def sample() -> None:
                while True:
                    _, pss, rss = process_metrics(child.pid)
                    pss_samples.append(pss)
                    rss_samples.append(rss)
                    await asyncio.sleep(0.25)

            sampler = asyncio.create_task(sample())
            try:
                for index in range(messages):
                    start = time.perf_counter()
                    await ask(f"offline local resident benchmark {index}")
                    latencies.append((time.perf_counter() - start) * 1000)
                await asyncio.sleep(1)
                cpu_end, pss_end, rss_end = process_metrics(child.pid)
                pss_samples.append(pss_end)
                rss_samples.append(rss_end)
            finally:
                sampler.cancel()
                with contextlib.suppress(asyncio.CancelledError):
                    await sampler
        finally:
            # Only the independently launched private child belongs to us.
            if child.poll() is None:
                child.terminate()
                try:
                    await asyncio.to_thread(child.wait, 60)
                except subprocess.TimeoutExpired:
                    child.kill()
                    await asyncio.to_thread(child.wait)
            if child.returncode != 0:
                raise RuntimeError(f"{backend} exited {child.returncode}; see {root / 'benchmark.log'}")
    store = ResidentJournalStore(root, read_only=True)
    try:
        point = store.read()
    finally:
        store.close()
    if point is None:
        raise AssertionError(f"{backend} private resident produced no checkpoint")
    memory = point["modules"]["memory"]["payload"]
    turns = [dict(state=turn["state"], messages=[dict(role=message["role"],
             semantic_kind=message["semantic_kind"], parts=message["parts"])
             for message in turn["messages"]]) for turn in memory["l1_turns"]]
    if len(turns) != messages + 1 or any(turn["state"] != "settled" for turn in turns):
        raise AssertionError(f"{backend} did not settle every benchmark turn")
    p95 = sorted(latencies)[max(0, (95 * len(latencies) + 99) // 100 - 1)]
    return dict(backend=backend, messages=messages, root=str(root), workload="sse" if provider_url else "stub",
                response_ms=latencies, median_response_ms=statistics.median(latencies), p95_response_ms=p95,
                resident_cpu_seconds=cpu_end-cpu_start, idle_pss_kib=pss_start,
                settled_pss_kib=pss_end, sampled_peak_pss_kib=max(pss_samples),
                idle_rss_kib=rss_start, settled_rss_kib=rss_end, sampled_peak_rss_kib=max(rss_samples),
                checkpoint_memory_keys=sorted(memory), history_turns=turns)


@contextlib.contextmanager
def loopback_sse():
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert body["model"] == "loopback" and body["stream"] is True
            base = {"id": "loopback", "model": "loopback", "object": "chat.completion.chunk"}
            frames = [
                {**base, "choices": [{"index": 0, "delta": {"role": "assistant", "content": "private "}, "finish_reason": None}]},
                {**base, "choices": [{"index": 0, "delta": {"content": "loopback response"}, "finish_reason": None}]},
                {**base, "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
                {**base, "choices": [], "usage": {"prompt_tokens": 0, "completion_tokens": 0, "total_tokens": 0}},
            ]
            data = "".join("data: " + json.dumps(frame) + "\n\n" for frame in frames) + "data: [DONE]\n\n"
            wire = data.encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(wire)))
            self.end_headers()
            try:
                # Real SSE framing over a persistent loopback connection.
                self.wfile.write(wire)
                self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield f"http://127.0.0.1:{server.server_port}/v1"
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


async def run(messages: int, workload: str = "stub") -> None:
    root = Path(tempfile.mkdtemp(prefix="p.bench."))
    results = []
    with loopback_sse() if workload == "sse" else contextlib.nullcontext(None) as url:
        for backend in ("python", "native"):
            results.append(await measure(root / backend, backend, messages, url))
    if results[0]["history_turns"] != results[1]["history_turns"]:
        raise AssertionError("The two private workloads have different settled L1 content")
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--messages", type=int, default=5)
    parser.add_argument("--workload", choices=("stub", "sse"), default="stub")
    args = parser.parse_args()
    if args.messages < 1:
        parser.error("--messages must be positive")
    asyncio.run(run(args.messages, args.workload))
