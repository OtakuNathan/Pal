"""Compare two private resident processes with a stub or loopback SSE workload.

Linux-only process metrics. No external provider requests or existing runtime roots.
Results cover the resident process, not its sidecars or the client process.
"""
from __future__ import annotations

import argparse
import asyncio
from collections import Counter
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys
import tempfile
import time
import threading
import tomllib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from uuid import uuid4

from pal.channel.endpoints.socket_protocol import read_socket_message
from pal.llm import LLMEndpointRepository, RuntimeSettingRepository
from pal.memory.persistence.journal import ResidentJournalStore
from pal.socket_client import default_socket_path
from pal.tty.session import SocketSession


LEGACY_REVISION = "278746586f47da59a16db6e36b60e8378a3792bf"


def resident_command(root: Path, backend: str) -> list[str]:
    """Run the independent installed entry or a pinned out-of-tree Python oracle."""
    args = ["run", "--runtime-root", str(root.resolve())]
    if backend == "native":
        from pal.native_launch import installed_executable, installed_language_location

        binary = installed_executable()
        if build := os.environ.get("PAL_NATIVE_MODEL_BUILD"):
            binary = Path(build).resolve() / "pal-native"
        if not binary.is_file():
            raise RuntimeError(f"Missing native resident at {binary}")
        python, package = installed_language_location()
        return [str(binary), *args, "--installed-language-python", python, "--installed-language-path", package]
    if backend != "python":
        raise ValueError(f"Unknown resident backend {backend!r}")
    checkout = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not checkout:
        raise RuntimeError("Set PAL_NATIVE_CATALOGUE_LEGACY_ROOT to the independent legacy checkout")
    legacy = Path(checkout).resolve()
    git = ["git", "-C", str(legacy)]
    if (subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip() != LEGACY_REVISION
            or subprocess.check_output([*git, "status", "--porcelain", "--", "src"])):
        raise RuntimeError("Independent legacy source revision or working tree changed")
    # Ignore PYTHONPATH and verify the package before starting the private resident.
    bootstrap = """
from pathlib import Path
import runpy, sys
source = Path(sys.argv.pop(1))
sys.path.insert(0, str(source))
import pal
if not Path(pal.__file__).resolve().is_relative_to(source):
    raise RuntimeError("legacy import escaped the pinned source")
runpy.run_module("pal.main", run_name="__main__", alter_sys=True)
"""
    return [sys.executable, "-I", "-c", bootstrap, str(legacy / "src"), *args]


def process_metrics(pid: int) -> tuple[float, int, int]:
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    cpu_seconds = (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")
    memory = dict((line.split()[0], int(line.split()[1]))
                  for line in Path(f"/proc/{pid}/smaps_rollup").read_text().splitlines()
                  if line.startswith(("Pss:", "Rss:")))
    return cpu_seconds, memory["Pss:"], memory["Rss:"]


def provision(root: Path, provider_url: str) -> None:
    from pal.foundation import PalV2Database
    from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
    from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
    import sqlite3

    root.mkdir(mode=0o700, parents=True, exist_ok=True)
    binary = resident_command(root, "native")[0]
    subprocess.run([binary, "init-storage", "--runtime-root", str(root)], check=True, stdout=subprocess.PIPE)
    db = PalV2Database(root / "pal.sqlite3")
    try:
        db.initialize((LLMEndpointModel, PalRuntimeSettingModel))
        LLMEndpointRepository().upsert(
            endpoint_id="test-loopback", provider="test", model_id="loopback", display_name="Private loopback",
            wire_shape="openai_completion", base_url=provider_url, auth_kind="api_key_ref",
            credential_ref="PAL_BENCHMARK_LOCAL_KEY", context_window=200000, max_output_tokens=8192,
            thinking_levels_blob=["off"], default_thinking_level="off", supports_tools=True, supports_streaming=True,
            supports_vision=False, input_modalities_blob=["text"], output_modalities_blob=["text"], priority=0,
            enabled=True, capabilities_blob={"native_model": {"assembly": "default_assembly",
                "common_strategy": "common_strategies", "replay_contract": "fixture:benchmark", "options": {}}})
        RuntimeSettingRepository().set_active_llm_endpoint_id("test-loopback")
        EncryptedFileSecretStore(root / "secrets.json").set_secret(SecretRef("PAL_BENCHMARK_LOCAL_KEY"), "local-only-benchmark")
    finally:
        db.close()
    with contextlib.closing(sqlite3.connect(root / "pal.sqlite3")) as conn, conn:
        conn.execute(
            "INSERT INTO channel_endpoints(endpoint_id, channel_kind, binding_key, enabled, segment_by_default, "
            "preserve_code_blocks, supports_typing, supports_receipt_marker, supports_message_edit, binding_metadata, "
            "send_policy_blob, created_at, updated_at) VALUES ('socket_default', 'socket', ?, 1, 0, 1, 0, 0, 0, "
            "'{}', '{}', datetime('now'), datetime('now'))", (str(default_socket_path(root)),))


def check_requests(requests: list[dict], backend: str, messages: int, workload: str,
                   native_execution: bool, memory_tools: bool) -> None:
    if len(requests) != (messages + 1) * (2 if workload == "read-file" else 1):
        raise AssertionError(f"{backend} made {len(requests)} requests for {messages + 1} turns")
    if any(row["aliases"] != requests[0]["aliases"] for row in requests):
        raise AssertionError(f"{backend} changed the visible tools during the run")
    if native_execution and not {"read_file", "write_file", "edit_file", "run_shell"} <= set(requests[0]["aliases"]):
        raise AssertionError(f"{backend} is missing execution tools: {requests[0]['aliases']}")
    if memory_tools and not {"recall_memory", "remember_memory", "update_memory", "forget_memory"} <= set(requests[0]["aliases"]):
        raise AssertionError(f"{backend} is missing memory tools: {requests[0]['aliases']}")


def mapped_images(pid: int) -> dict[str, str]:
    """Identify the actual resident and native dependencies after the last turn."""
    images = {}
    for line in Path(f"/proc/{pid}/maps").read_text().splitlines():
        fields = line.split(maxsplit=5)
        if len(fields) != 6 or "x" not in fields[1] or not fields[5].startswith("/"):
            continue
        path = Path(fields[5])
        name = path.name
        if not (name == "pal-native" or name.startswith(
            ("libpal_native_", "pal_model_", "_pal_", "libpython", "_pydantic_core.")
        )):
            continue
        if str(path) in images:
            continue
        device = tuple(int(part, 16) for part in fields[3].split(":"))
        with path.open("rb") as stream:
            actual = os.fstat(stream.fileno())
            if (actual.st_ino != int(fields[4]) or device != (os.major(actual.st_dev), os.minor(actual.st_dev))):
                raise RuntimeError(f"Mapped image was replaced: {path}")
            images[str(path)] = hashlib.file_digest(stream, "sha256").hexdigest()
    return images


def verify_images(images: dict[str, str], binary: Path, tools: bool) -> None:
    binary = binary.resolve()
    names = {Path(path).name for path in images}
    if str(binary) not in images:
        raise AssertionError("Expected resident executable is not mapped")
    if any(name.startswith("_pal_native_resident.") for name in names):
        raise AssertionError("Transitional extension loaded in independent resident")
    if any(name.startswith(("libpython", "_pydantic_core.", "libpal_native_python_channel_image.")) for name in names):
        raise AssertionError("Unexpected Python image in the resident process")
    library = binary.parent.parent / "lib/pal-native" if binary.parent.name == "bin" else binary.parent
    for path in map(Path, images):
        if path.name.startswith(("libpal_native_", "pal_model_")) and path.parent != library:
            raise AssertionError(f"Resident mapped a foreign library: {path}")
    expected = {"pal_model_openai_completion.so", "pal_model_default_assembly.so", "pal_model_common_strategies.so"}
    if missing := expected - names:
        raise AssertionError(f"Missing loopback images: {sorted(missing)}")
    for prefix in ("libpal_native_model_host.so", "libpal_native_ir.so"):
        if sum(name == prefix or name.startswith(prefix + ".") for name in names) != 1:
            raise AssertionError(f"Expected exactly one mapped {prefix}")


def memcheck_command(report: Path) -> list[str]:
    return [
        "valgrind", "--tool=memcheck", "--leak-check=full", "--show-leak-kinds=all",
        "--errors-for-leak-kinds=definite,indirect,possible", "--error-exitcode=91",
        "--track-origins=yes", "--default-suppressions=no", "--num-callers=32",
        f"--log-file={report}",
    ]


def memcheck_summary(report: str, *, track_fds: bool = False) -> dict[str, int]:
    """Require a complete single-process result, even on a clean exit."""
    def number(pattern: str) -> int:
        matches = re.findall(pattern, report, re.MULTILINE)
        if len(matches) != 1:
            raise ValueError(f"Missing or ambiguous Memcheck field: {pattern}")
        return int(matches[0].replace(",", ""))

    freed = "All heap blocks were freed -- no leaks are possible" in report and "LEAK SUMMARY:" not in report
    totals = {kind: 0 if freed else number(r"^==\d+==\s+" + kind + r": ([\d,]+) bytes in ")
              for kind in ("definitely lost", "indirectly lost", "possibly lost", "still reachable", "suppressed")}
    totals["errors"] = number(r"^==\d+== ERROR SUMMARY: ([\d,]+) errors from ")
    totals["suppressed_errors"] = number(r"^==\d+== ERROR SUMMARY: .*\(suppressed: ([\d,]+) from ")
    if track_fds:
        # A failed pre-exec child may also print a summary. Require the
        # descriptor and memory totals to identify the same single process.
        pid = number(r"^==(\d+)== ERROR SUMMARY:")
        if re.findall(r"^==(\d+)== FILE DESCRIPTORS:", report, re.MULTILINE) != [str(pid)]:
            raise ValueError("Missing or ambiguous resident descriptor report")
        opened = number(r"^==\d+== FILE DESCRIPTORS: ([\d,]+) open \(3 std\) at exit\.$")
        if opened < 3:
            raise ValueError("Inconsistent resident descriptor count")
        totals["nonstandard_fds"] = opened - 3
    return totals


def extension_losses(report: str, image: str) -> Counter:
    """Match allocation stacks starting inside this exact extension, including multiplicity."""
    records = Counter()
    lines = report.splitlines()
    for index, line in enumerate(lines):
        loss = re.fullmatch(r"==\d+== ([\d,]+) bytes in ([\d,]+) blocks are "
                            r"(definitely|indirectly|possibly) lost in loss record .*", line)
        if not loss or index + 2 >= len(lines):
            continue
        allocator = re.match(r"==\d+==\s+at 0x[\da-fA-F]+: (\w+) \(vg_replace_malloc\.c:", lines[index + 1])
        if not allocator:
            continue
        addresses = []
        for frame in lines[index + 2:index + 33]:
            match = re.match(r"==\d+==\s+by 0x([\da-fA-F]+): ", frame)
            if not match or not frame.endswith(f"(in {image})"):
                break
            addresses.append(int(match[1], 16))
        if len(addresses) >= 2:
            offsets = tuple(address - addresses[0] for address in addresses)
            records[loss[3], int(loss[1].replace(",", "")), int(loss[2].replace(",", "")),
                    allocator[1], addresses[0] % os.sysconf("SC_PAGE_SIZE"), offsets] += 1
    return records


def compare_pydantic(root: Path, images: dict[str, str], resident: str, *, python: str | Path = sys.executable) -> dict:
    """Run the dependency alone. Matching losses never change the resident verdict."""
    image, = [path for path in images if Path(path).name.startswith("_pydantic_core.")]
    log = root / "pydantic-memcheck.log"
    probe = """
import sys
from pathlib import Path
from pydantic import Field, create_model
import pydantic_core._pydantic_core as extension
if Path(extension.__file__).resolve() != Path(sys.argv[1]):
    raise RuntimeError("Different pydantic_core extension in baseline")
create_model("Probe", text=(str | None, Field(None, min_length=1, pattern=r"\\S")))
if "pal" in sys.modules:
    raise RuntimeError("Dependency baseline imported Pal")
print("baseline complete")
"""
    child = subprocess.run([*memcheck_command(log), python, "-I", "-c", probe, image],
                           stdout=subprocess.PIPE, timeout=90)
    # Memcheck can replace an interpreter error with its own exit code.
    if child.returncode not in (0, 91) or child.stdout.strip() != b"baseline complete":
        raise RuntimeError(f"Standalone Pydantic probe exited {child.returncode}")
    with Path(image).open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != images[image]:
            raise RuntimeError("Pydantic extension changed during measurement")
    baseline = log.read_text()
    common = extension_losses(resident, image) & extension_losses(baseline, image)
    return dict(report=str(log), extension_sha256=images[image], summary=memcheck_summary(baseline),
                matching_records=[dict(kind=kind, size=size, blocks=blocks, allocator=allocator,
                                       first_page_offset=page, frame_offsets=offsets, count=count)
                                  for (kind, size, blocks, allocator, page, offsets), count in common.items()])


# Pin the independent fixtures to the public behavior on each side. A read
# records edit evidence privately, with no mutation of the user's file.
_READ_HINTS = (
    {"name": "edit_file", "signature": "edit_file(edits: array, file_path: string, target?: integer | string)",
     "use_when": "The affected source-file lines were delivered by read_file and a focused exact replacement "
                 "is required; an output snapshot is not the source file."},
    {"name": "write_file", "signature": "write_file(content: string, file_path: string, target?: integer | string)",
     "use_when": "A new text file is needed, or a fully-read existing file must be replaced completely."},
)


def check_read_result(part: dict, backend: str, index: int) -> None:
    content = ("     1\tPAL_PRIVATE_READ_OK" if index == 1 else
               "File unchanged; this line range is already available in the current context.")
    if backend == "native" and index == 1:
        content += "\n\nTool result metadata: " + json.dumps({"next_tool_hints": _READ_HINTS}, separators=(",", ":"))
    expected = {"kind": "tool_result", "name": "read_file", "call_id": f"read_{index}", "status": "ok",
                "effect": {"python": "applied", "native": "none"}[backend], "content": content}
    if part.get("ok") is not True or any(part.get(key) != value for key, value in expected.items()):
        raise AssertionError(f"{backend} unexpected read_file receipt at turn {index}")


async def measure(root: Path, backend: str, messages: int, provider_url: str, workload: str,
                  *, memcheck: bool = False, native_execution: bool = False, memory_tools: bool = False,
                  disabled_plugins: tuple[str, ...] = ()) -> dict:
    if memcheck and backend != "native":
        raise ValueError("Memcheck requires the standalone resident")
    provision(root, provider_url)
    if memory_tools:
        from importlib.resources import files
        from pal.memory.storage import MemoryStorage

        MemoryStorage(root).create_initial()
        manifest_path = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
        manifest_path.parent.mkdir(parents=True, exist_ok=True)
        manifest_path.write_bytes(files("pal").joinpath("plugins_builtin/sqlite_vec_l3/plugin.toml").read_bytes())
    if backend == "native" and (native_execution or memory_tools):
        from pal.plugins.layout import roster

        manifest = root / "config/native_tool_providers.json"
        manifest.parent.mkdir(exist_ok=True)
        manifest.write_text(json.dumps(roster({}, execution=native_execution, memory=memory_tools,
                                             memory_writes=memory_tools)), encoding="utf-8")
    if disabled_plugins:
        from pal.plugins.settings import PluginSettings
        settings = PluginSettings(root)
        for name in disabled_plugins:
            settings.set("plugin.enabled:" + name, False)
    socket = default_socket_path(root)
    latencies: list[float] = []
    pss_samples: list[int] = []
    rss_samples: list[int] = []
    with (root / "benchmark.log").open("w") as log:
        environment = {name: value for name, value in os.environ.items()
                       if not (name.startswith("PAL_NATIVE_") and name.endswith("_PILOT"))}
        environment.update(PAL_BENCHMARK_LOCAL_KEY="local-only-benchmark", NO_PROXY="127.0.0.1,localhost",
                           no_proxy="127.0.0.1,localhost")
        command = resident_command(root, backend)
        executable = Path(command[0])
        if memcheck:
            command = [*memcheck_command(root / "memcheck.log"), "--track-fds=yes", *command]
        child = subprocess.Popen(command,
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
                        expected = "stub response" if workload == "stub" else "private loopback response"
                        if terminal.get("finish_reason") != "stop" or expected != answer:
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
            if backend == "native":
                images = mapped_images(child.pid)
                (root / "loaded-images.json").write_text(json.dumps(images, indent=2))
                verify_images(images, executable, native_execution or memory_tools)
            else:
                images = {}
        finally:
            # Only the independently launched private child belongs to us.
            if child.poll() is None:
                child.terminate()
                try:
                    await asyncio.to_thread(child.wait, 60)
                except subprocess.TimeoutExpired:
                    child.kill()
                    await asyncio.to_thread(child.wait)
            if child.returncode != 0 and not (memcheck and child.returncode == 91):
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
    if workload == "read-file":
        for index, turn in enumerate(turns, 1):
            row = turn["messages"]
            if [m["role"] for m in row] != ["user", "assistant", "tool", "assistant"]:
                raise AssertionError("Missing settled tool round")
            call, = row[1]["parts"]
            receipt, = row[2]["parts"]
            if call["name"] != "read_file" or call["call_id"] != f"read_{index}":
                raise AssertionError("Mismatched settled read call")
            check_read_result(receipt, backend, index)
    if memcheck:
        # Instrumented process metrics are meaningless as benchmark data.
        report = root / "memcheck.log"
        raw = report.read_text()
        summary = memcheck_summary(raw, track_fds=True)
        passed = child.returncode == 0 and all(value == 0 for key, value in summary.items() if key != "still reachable")
        result = dict(backend=backend, workload=workload, settled_turns=len(turns), memcheck=str(report),
                      loaded_images=images, memcheck_passed=passed, memcheck_summary=summary)
        if any(Path(path).name.startswith("_pydantic_core.") for path in images):
            result["pydantic_baseline"] = compare_pydantic(root, images, raw)
        return result
    ordered = sorted(latencies)
    p95 = ordered[(95 * len(ordered) + 99) // 100 - 1]
    p99 = ordered[(99 * len(ordered) + 99) // 100 - 1]
    return dict(backend=backend, messages=messages, root=str(root), workload=workload, loaded_images=images,
                response_ms=latencies, median_response_ms=statistics.median(latencies), p95_response_ms=p95, p99_response_ms=p99,
                resident_cpu_seconds=cpu_end-cpu_start, idle_pss_kib=pss_start,
                settled_pss_kib=pss_end, sampled_peak_pss_kib=max(pss_samples),
                idle_rss_kib=rss_start, settled_rss_kib=rss_end, sampled_peak_rss_kib=max(rss_samples),
                checkpoint_memory_keys=sorted(memory), history_turns=turns)


@contextlib.contextmanager
def loopback_sse(workload: str = "sse", *, fixture_root: Path | None = None, requests: list[dict[str, object]] | None = None):
    tool_calls = 0
    tool_results = 0

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        disable_nagle_algorithm = True

        def log_message(self, *_):
            pass

        def do_POST(self):
            length = int(self.headers["Content-Length"])
            body = json.loads(self.rfile.read(length))
            if requests is not None:
                requests.append({"bytes": length, "tools": len(body.get("tools") or []),
                                 "aliases": sorted(tool["function"]["name"] for tool in body.get("tools") or []),
                                 "messages": len(body["messages"])})
            if body["model"] != "loopback" or body["stream"] is not True:
                raise AssertionError("Incorrect loopback model or stream mode")
            base = {"id": "loopback", "model": "loopback", "object": "chat.completion.chunk"}
            frames = [
                {**base, "choices": [{"index": 0, "delta": {"role": "assistant", "content": "private "}, "finish_reason": None}]},
                {**base, "choices": [{"index": 0, "delta": {"content": "loopback response"}, "finish_reason": None}]},
                {**base, "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
                {**base, "choices": [], "usage": {"prompt_tokens": 0, "completion_tokens": 0, "total_tokens": 0}},
            ]
            nonlocal tool_calls, tool_results
            if workload == "read-file":
                last = body["messages"][-1]
                if last["role"] == "user":
                    if tool_calls != tool_results or not any(t["function"]["name"] == "read_file" for t in body["tools"]):
                        raise AssertionError("Missing read_file capability or unjoined tool round")
                    tool_calls += 1
                    call = {"index": 0, "id": f"read_{tool_calls}", "type": "function",
                            "function": {"name": "read_file", "arguments": json.dumps({"file_path": str(target)})}}
                    frames[0]["choices"][0]["delta"] = {"role": "assistant", "tool_calls": [call]}
                    frames[2]["choices"][0]["finish_reason"] = "tool_calls"
                    del frames[1]
                else:
                    if (tool_calls != tool_results + 1 or last["role"] != "tool"
                            or last["tool_call_id"] != f"read_{tool_calls}"):
                        raise AssertionError("Mismatched read_file follow-up")
                    expected = ("PAL_PRIVATE_READ_OK" if tool_calls == 1 else
                                "File unchanged; this line range is already available in the current context.")
                    if expected not in str(last["content"]):
                        raise AssertionError("Missing read receipt")
                    tool_results += 1
            if workload == "stub":
                # The original in-process Python stub is unavailable to the standalone resident.
                # Use the same single-delta HTTP fixture for both processes.
                frames[0]["choices"][0]["delta"]["content"] = "stub response"
                del frames[1]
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

    if workload == "read-file":
        if fixture_root is None:
            raise ValueError("A private file fixture is required")
        target = fixture_root / "note.txt"
        target.write_text("PAL_PRIVATE_READ_OK\n", encoding="utf-8")
    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield f"http://127.0.0.1:{server.server_port}/v1"
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


async def run(messages: int, workload: str = "stub", *, no_builtins: bool = False, native_execution: bool = False,
              memory_tools: bool = False) -> None:
    root = Path(tempfile.mkdtemp(prefix="p.bench."))
    results = []
    disabled = ()
    if no_builtins:
        legacy = Path(os.environ["PAL_NATIVE_CATALOGUE_LEGACY_ROOT"])
        manifests = sorted((legacy / "src/pal/plugins_builtin").glob("*/plugin.toml"))
        disabled = tuple(tomllib.loads(path.read_text(encoding="utf-8"))["plugin_id"] for path in manifests)
        if not disabled:
            raise RuntimeError("No pinned first-party plugin manifests found")
    if memory_tools:
        disabled = tuple(name for name in disabled if name != "sqlite_vec_l3")
    for backend in ("python", "native"):
        requests: list[dict[str, object]] = []
        with loopback_sse(workload, fixture_root=root, requests=requests) as url:
            result = await measure(root / backend, backend, messages, url, workload, disabled_plugins=disabled,
                                   native_execution=native_execution, memory_tools=memory_tools)
        check_requests(requests, backend, messages, workload, native_execution, memory_tools)
        results.append({**result, "disabled_plugins": disabled, "provider_requests": requests})

    # Each read receipt was checked in full against its own pinned contract
    # above. Compare every remaining message and preserve both raw histories.
    def common_messages(result):
        return [[m for m in turn["messages"] if workload != "read-file" or m["role"] != "tool"]
                for turn in result["history_turns"]]

    if common_messages(results[0]) != common_messages(results[1]):
        raise AssertionError("The two private workloads have different settled L1 content")
    if workload == "read-file":
        for result in results:
            result["read_receipt_check"] = "pinned per host"
            result["read_receipt_differences"] = ["effect", "first read next_tool_hints"]
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--messages", type=int, default=5)
    parser.add_argument("--workload", choices=("stub", "sse", "read-file"), default="stub")
    parser.add_argument("--native-execution", action="store_true",
                        help="Enable native execution in the private root and require common file and shell aliases")
    parser.add_argument("--memory-tools", action="store_true",
                        help="Keep SQLite L3 enabled in both roots and require all four memory functions")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--no-builtins", action="store_true",
                      help="Disable all pinned legacy first-party plugins via settings in both private roots")
    mode.add_argument("--memcheck", action="store_true",
                      help="Run only the private native resident under Valgrind without timing comparisons")
    args = parser.parse_args()
    if args.messages < 1:
        parser.error("--messages must be positive")
    if args.workload == "read-file":
        args.native_execution = True
    if args.memcheck:
        root = Path(tempfile.mkdtemp(prefix="p.mem."))
        print(f"Private resident logs in {root}", file=sys.stderr)
        captured = []
        with loopback_sse(args.workload, fixture_root=root, requests=captured) as url:
            result = asyncio.run(measure(root / "native", "native", args.messages, url, args.workload,
                                         memcheck=True, native_execution=args.native_execution, memory_tools=args.memory_tools))
        check_requests(captured, "native", args.messages, args.workload, args.native_execution, args.memory_tools)
        result["provider_requests"] = captured
        print(json.dumps(result), flush=True)
        if not result["memcheck_passed"]:
            raise SystemExit(91)
    else:
        asyncio.run(run(args.messages, args.workload, no_builtins=args.no_builtins,
                        native_execution=args.native_execution, memory_tools=args.memory_tools))
