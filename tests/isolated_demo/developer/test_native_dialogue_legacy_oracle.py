"""Actual legacy/native ordinary human dialogue, independent process oracle."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import select
import socket
import shutil
import subprocess
import sys
import threading
import time
import hashlib
import platform
import statistics
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest


CONTROL_ORACLES = ("effort", "model", "handoff", "responses", "anthropic", "gemini", "reset")


@pytest.mark.parametrize("control,common", [
    *(pytest.param(control, False, id=control) for control in (*CONTROL_ORACLES, "migration")),
    *(pytest.param(control, True, id=f"{control}-common") for control in CONTROL_ORACLES),
    pytest.param("migration", True, id="migration-common-bundle"),
    pytest.param("migration-unbound", True, id="migration-unbound-refusal"),
    pytest.param("migration-compact", True, id="migration-compact-first-binding"),
    pytest.param("benchmark-installed", True, id="benchmark-installed",
                 marks=pytest.mark.skipif(
                     os.environ.get("PAL_NATIVE_DIALOGUE_BENCHMARK") != "1"
                     or not os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
                     or not sys.platform.startswith("linux"),
                     reason="explicit Linux installed dialogue performance run requires a release prefix")),
    *(pytest.param("benchmark", common, id="benchmark-common-bundle" if common else "benchmark",
                   marks=pytest.mark.skipif(
                       os.environ.get("PAL_NATIVE_DIALOGUE_BENCHMARK") != "1" or not sys.platform.startswith("linux"),
                       reason="explicit Linux ordinary-dialogue performance run"))
      for common in (False, True)),
])
def test_ordinary_dialogue_legacy_oracle(tmp_path, control, common):
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not legacy or not build:
        pytest.skip("independent legacy checkout and native build not supplied")
    legacy, build = Path(legacy).resolve(), Path(build).resolve()
    unbound = control == "migration-unbound"
    compact_before_binding = control == "migration-compact"
    if unbound or compact_before_binding:
        control = "migration"
    installed = control == "benchmark-installed"
    if installed:
        prefix = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"]).absolute()
        cli = prefix / "bin/pal-native"
    else:
        cli = Path(os.environ.get("PAL_NATIVE_DIALOGUE_CLI", str(build / "pal-native")))
    assert cli.is_file() and (legacy / "src/pal/runtime_app.py").is_file()
    revision = subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip()
    assert revision == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(
        ["git", "-C", str(legacy), "status", "--porcelain", "--untracked-files=all", "--", "src"], text=True
    ).strip()
    oracle = Path(__file__).with_name("legacy_dialogue_oracle.py")
    cross_shapes = {
        "responses": ("openai_response", "offline-response", "/responses"),
        "anthropic": ("anthropic_messages", "offline-anthropic", "/messages"),
        "gemini": ("gemini_interactions", "offline-gemini", "/interactions"),
    }
    benchmark = control == "benchmark" or installed
    if benchmark:
        from legacy_dialogue_oracle import benchmark_lines, process_memory
    cross = cross_shapes.get(control)
    compacting = control == "handoff" or cross is not None
    target_model = cross[1] if cross else "offline-mirror" if control == "handoff" else "offline"
    target = f"fixture-{target_model}" if compacting else "mirror-offline"
    endpoints = ["fixture-offline", "mirror-offline", "fixture-offline-mirror"]
    if cross:
        endpoints.append(target)
    requests = []
    request_sizes = []
    count_requests = []
    compact_summary = "The first private exchange was summarized."
    answers = {"first private question": "first private answer",
               "second private question": "second private answer",
               "third private question": "third private answer",
               "fourth private question": "fourth private answer",
               "fifth private question": "fifth private answer",
               "sixth private question": "sixth private answer"}
    if benchmark:
        answers = {line: f"private benchmark answer {index:03d}" for index, line in enumerate(benchmark_lines())}

    def content(value):
        if isinstance(value, str):
            return value
        return "".join(part.get("text", "") for part in value if isinstance(part, dict))

    def message_rows(body):
        if "messages" in body:
            return [(row["role"], row["content"]) for row in body["messages"]]
        rows = []
        for row in body["input"]:
            if "role" in row:
                rows.append((row["role"], row["content"]))
            elif row.get("type") in {"user_input", "model_output"}:
                rows.append(("user" if row["type"] == "user_input" else "assistant", row["content"]))
        return rows

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1" if benchmark else "HTTP/1.0"

        def setup(self):
            super().setup()
            if benchmark:
                # Avoid injecting a ~40 ms delayed-ACK/Nagle floor while
                # keeping the same real local HTTP transport for both.
                self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

        def log_message(self, *_):
            pass

        def do_POST(self):
            raw = self.rfile.read(int(self.headers["Content-Length"]))
            body = json.loads(raw)
            if self.path.endswith(("/input_tokens", "/count_tokens", ":countTokens")):
                # A read-only budget operation is not a generation.
                count_requests.append(self.path)
                response = {"input_tokens": 35, "total_tokens": 35, "totalTokens": 35}
            else:
                requests.append(body)
                request_sizes.append(len(raw))
                number = len(requests)
                shape_path = "/chat/completions" if not cross or number <= 2 else cross[2]
                assert self.path.endswith(shape_path), self.path
                assert body.get("model") == ("offline" if compacting and number <= 2 else target_model)
                if (compacting and number == 2) or (compact_before_binding and number == 4):
                    raw = json.dumps(body)
                    assert "pal.compaction.continuity.v1" in raw and "first private question" in raw
                    answer = json.dumps({"schema": "pal.compaction.continuity.v1", "kind": "pal",
                                         "summary": {"summary": compact_summary},
                                         "continuity": {"constraints": [], "state": [], "decisions": [], "references": []},
                                         "retained_result_refs": []})
                else:
                    text = content(message_rows(body)[-1][1])
                    answer = next(answer for question, answer in answers.items() if question in text)
                if shape_path == "/responses":
                    response = {"id": f"resp_{number}", "object": "response", "model": body["model"],
                                "status": "completed", "output": [{"type": "message", "id": f"msg_{number}",
                                "role": "assistant", "status": "completed",
                                "content": [{"type": "output_text", "text": answer, "annotations": []}]}],
                                "usage": {"input_tokens": 35, "output_tokens": 5, "total_tokens": 40}}
                elif shape_path == "/messages":
                    response = {"id": f"msg_{number}", "type": "message", "model": body["model"], "role": "assistant",
                                "content": [{"type": "text", "text": answer}], "stop_reason": "end_turn", "stop_sequence": None,
                                "usage": {"input_tokens": 35, "output_tokens": 5}}
                elif shape_path == "/interactions":
                    response = {"id": f"interaction_{number}", "model": body["model"], "status": "completed",
                                "steps": [{"type": "model_output", "content": [{"type": "text", "text": answer}]}],
                                "usage": {"total_input_tokens": 35, "total_output_tokens": 5, "total_tokens": 40}}
                else:
                    response = {"id": f"fixture-{number}", "object": "chat.completion", "model": body["model"],
                                "choices": [{"index": 0, "message": {"role": "assistant", "content": answer},
                                             "finish_reason": "stop"}],
                                "usage": {"prompt_tokens": 35, "completion_tokens": 5, "total_tokens": 40}}
            wire = json.dumps(response).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(wire)))
            self.end_headers()
            self.wfile.write(wire)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    old_root, new_root = tmp_path / "legacy", tmp_path / "native"
    home = tmp_path / "home"
    home.mkdir()
    new_root.mkdir()
    # Do not inherit user credentials, plugin paths, Python import paths or
    # actual runtime roots. The common configuration contains one loopback URL.
    env = {"PATH": os.environ["PATH"], "HOME": str(home), "PAL_HOME": str(old_root),
           "PYTHONPATH": f"{legacy / 'src'}:{legacy}", "PYTHONNOUSERSITE": "1",
           "PAL_ORACLE_LEGACY_ROOT": str(legacy),
           "PAL_DIALOGUE_ORACLE_KEY": "local-synthetic", "LANG": "C.UTF-8"}

    def old(mode, lines=None, *extra, runtime=old_root):
        result = subprocess.run([sys.executable, str(oracle), mode, str(runtime), *extra],
                                input=None if lines is None else json.dumps(lines),
                                text=True, capture_output=True, timeout=180 if mode == "benchmark" else 75,
                                env={**env, "PAL_HOME": str(runtime)}, cwd=legacy)
        if result.returncode != 0:
            pytest.fail(result.stdout + "\n" + result.stderr)
        if mode in ("dialogue", "benchmark"):
            marker = next(line for line in result.stdout.splitlines() if line.startswith("PAL_ORACLE_RESULT="))
            return json.loads(marker.split("=", 1)[1])

    def settings(root):
        keys = ["active_llm_endpoint_id", *(f"think_level:{endpoint}" for endpoint in endpoints)]
        with sqlite3.connect(root / "pal.sqlite3") as db:
            return dict(db.execute("SELECT setting_key, setting_value FROM pal_runtime_settings WHERE setting_key IN ("
                                   + ",".join("?" for _ in keys) + ")", keys))

    def expected_settings(active, effort):
        result = {"active_llm_endpoint_id": active, **{f"think_level:{endpoint}": "off" for endpoint in endpoints}}
        result[f"think_level:{active}"] = effort
        return result

    def transcript(request):
        # Compare only the human-authored/visible assistant dialogue. The
        # legacy runtime has its own full prompt/context/tool composition,
        # which the independent native ordinary-dialogue host does not share.
        rows = []
        for role, value in message_rows(request):
            parts = [value] if isinstance(value, str) else [
                part.get("text", "") for part in value if isinstance(part, dict)]
            for text in parts:
                for token in [*answers, *answers.values()]:
                    if token in text:
                        assert text == token, (role, text)
                        rows.append((role, token))
        return rows

    try:
        old("prepare", None, f"http://127.0.0.1:{server.server_port}/v1", *([cross[0]] if cross else []))
        if installed:
            # Provision the installed facades before importing the independent
            # legacy database. Never let either socket bind the other's path.
            new_root.chmod(0o700)
            subprocess.run([prefix / "bin/python", "-I", "-c", """
from pathlib import Path
import sys
from pal.wizard.runtime import WizardService
root = Path(sys.argv[1])
wizard = WizardService()
wizard.initialize_new_resident(root)
wizard.provision_runtime(display_name="Fixture", runtime_root=root,
                         db_filename="pal.sqlite3", pal_entrypoint="pal")
""", new_root], check=True, timeout=30, cwd=new_root,
                           env={k: v for k, v in env.items() if k not in {"PYTHONPATH", "PAL_HOME"}})
        with sqlite3.connect(old_root / "pal.sqlite3") as source, sqlite3.connect(new_root / "pal.sqlite3") as destination:
            source.backup(destination)
            if installed:
                changed = destination.execute("UPDATE channel_endpoints SET binding_key=? WHERE channel_kind='socket'",
                                              (str(new_root / "pal.sock"),))
                assert changed.rowcount == 1
        config = "[llm]\nrequest_timeout_seconds=5\n[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n"
        for root in (old_root, new_root):
            (root / "config.toml").write_text(config)
        def artifact(name):
            return {"identity": name, "path": str(build / f"pal_model_{name}.so"), "revision": "oracle-v1"}
        manifest = new_root / "deployment.json"
        manifest.write_text(json.dumps({
            "schema": "pal.native.dialogue.v2",
            "shapes": [artifact("openai_completion"), *([artifact(cross[0])] if cross else [])],
            "assemblies": [artifact("default_assembly")],
            "strategies": [artifact("common_strategies")],
            "selections": [{"endpoint": endpoint,
                            "assembly": "default_assembly",
                            "strategy": "common_strategies", "ca": "", "direct": True}
                           for endpoint in endpoints],
        }))

        def bind_fixture(root, endpoint, *, conflict_sequence=None):
            # Use the supported offline transaction even for synthetic endpoints.
            declaration = {"assembly": "default_assembly", "common_strategy": "common_strategies",
                           "replay_contract": "fixture:legacy-import", "options": {}}
            path = tmp_path / "first-binding.json"
            path.write_text(json.dumps({"endpoint_id": endpoint, "wire_shape": "openai_completion",
                                        "native_model": declaration}))
            isolated = {**env, "PAL_HOME": str(root), "PYTHONPATH": "/pal-fixture-no-python",
                        "PYTHONHOME": "/pal-fixture-no-python"}
            for op in ("check-replacement", "replace"):
                result = subprocess.run(
                    [cli, "llm", op, "--first-binding", path, "--runtime-root", root],
                    text=True, capture_output=True, timeout=30, env=isolated,
                )
                assert result.returncode == (0 if conflict_sequence is None else 2), (
                    op, endpoint, result.stdout, result.stderr)
                if op == "check-replacement" or conflict_sequence is not None:
                    report = json.loads(result.stdout)
                    assert report["route_changed"] and report["resident_history_checked"] and report["extent"] == 0
                    if conflict_sequence is not None:
                        assert report["resident_sequence"] == conflict_sequence
                        assert report["status"] == "blocked" and report["conflicts"] == [endpoint]

        if benchmark:
            import asyncio
            from itertools import count
            from pal.channel.endpoints.socket_protocol import read_socket_message
            from pal.tty.session import SocketSession

            assert not os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK"), "benchmark must not use Memcheck"
            new_root.chmod(0o700)
            native_env = {**env, "PAL_HOME": str(new_root),
                          "PYTHONPATH": "/pal-fixture-no-python", "PYTHONHOME": "/pal-fixture-no-python"}
            native_command = [str(cli), "dialogue-resident-socket" if common else "dialogue-socket",
                              "--runtime-root", str(new_root)]
            if common:
                # Remove only the local fixture's disabled stub endpoint; it
                # has no native HTTP binding. Use the real installed roster.
                result = subprocess.run([str(cli), "llm", "delete", "stub-stub-model",
                                         "--runtime-root", str(new_root)], text=True,
                                        capture_output=True, timeout=30, env=native_env)
                assert result.returncode == 0, (result.stdout, result.stderr)
                for endpoint in endpoints:
                    bind_fixture(new_root, endpoint)
                manifest.unlink()
            else:
                native_command.extend(["--deployment", str(manifest)])

            if installed:
                native_env.pop("PYTHONHOME")
                native_env.pop("PYTHONPATH")
                native_command = [str(prefix / "bin/pal"), "run", "--runtime-root", str(new_root)]

            async def native_measure():
                proc = await asyncio.create_subprocess_exec(
                    *native_command, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
                    env=native_env)
                errors = asyncio.create_task(proc.stderr.read())
                session = None
                samples = []
                try:
                    ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                    assert ready["event"] == "ready" and not ready["restored"], ready
                    if common:
                        assert ready["common_resident"] and ready["checkpoint"] == 0, ready
                    reader, writer = await asyncio.open_unix_connection(new_root / "pal.sock")
                    numbers = count()
                    session = SocketSession(reader, writer, read_socket_message, lambda: str(next(numbers)))
                    ready_memory = process_memory(proc.pid)
                    mappings = Path(f"/proc/{proc.pid}/maps").read_text()
                    embedded = any(image in mappings for image in ("libpython", "_pal_native_resident"))
                    assert not embedded
                    for question, answer in answers.items():
                        start = time.perf_counter_ns()
                        request = await session.send(question)
                        async def collect():
                            return [frame async for frame in session.stream_response(request)]
                        frames = await asyncio.wait_for(collect(), 20)
                        terminal = time.perf_counter_ns()
                        assert frames[-1]["type"] == "llm_done" and frames[-1]["finish_reason"] == "stop"
                        assert "".join(frame.get("text", "") for frame in frames if frame["type"] == "text_delta") == answer
                        assert all(frame["request_id"] == request for frame in frames)
                        samples.append({"terminal_ns": terminal - start, **process_memory(proc.pid)})
                    mappings = Path(f"/proc/{proc.pid}/maps").read_text()
                    embedded = any(image in mappings for image in ("libpython", "_pal_native_resident"))
                    assert not embedded
                    request = await session.send("/quit")
                    frames = await asyncio.wait_for(collect(), 20)
                    assert frames[-1]["type"] == "done"
                    closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                    assert closed["event"] == "closed"
                    if common:
                        assert closed["configuration_closed"], closed
                    assert await asyncio.wait_for(proc.wait(), 30) == 0, (await errors).decode()
                    return {"ready": ready_memory, "turns": samples, "libpython_loaded": embedded}
                finally:
                    if session:
                        await session.aclose()
                    if proc.returncode is None:
                        proc.kill()
                        await proc.wait()
                    await errors

            def legacy_measure():
                result = old("benchmark")
                assert result["checkpoint"] == "l1_saved"
                assert len(result["frames"]) == len(answers)
                for frames, answer in zip(result["frames"], answers.values(), strict=True):
                    assert frames[-1]["type"] == "llm_done" and frames[-1]["finish_reason"] == "stop"
                    assert answer in json.dumps(frames), frames
                return result["measurement"]

            order = os.environ.get("PAL_NATIVE_DIALOGUE_BENCHMARK_ORDER", "legacy-first")
            assert order in ("legacy-first", "native-first")
            operations = [("legacy", legacy_measure), ("native", lambda: asyncio.run(native_measure()))]
            if order == "native-first":
                operations.reverse()
            measurements = {}
            wires = {}
            wire_sizes = {}
            for name, run in operations:
                requests.clear()
                request_sizes.clear()
                count_requests.clear()
                measurements[name] = run()
                assert len(requests) == len(answers) and not count_requests
                assert all(body["model"] == "offline" and not body.get("stream") for body in requests)
                wires[name] = list(requests)
                wire_sizes[name] = list(request_sizes)
            checkpoint = subprocess.check_output([str(cli), "check-checkpoint", "--runtime-root", str(new_root)],
                                                 text=True, env=native_env)
            expected_sequence = len(answers) * (3 if common else 1)
            assert checkpoint == f"checkpoint: authenticated\nsequence: {expected_sequence}\n", checkpoint
            if common:
                from pal.memory.persistence.journal import open_resident_journal
                snapshot = open_resident_journal(new_root, read_only=True).read()
                assert snapshot["sequence"] == expected_sequence
                assert {name: module["schema_version"] for name, module in snapshot["modules"].items()} == {
                    "memory": "6", "checklist": "1", "execution": "2"}
                execution = snapshot["modules"]["execution"]["payload"]
                assert execution["logical_execution"]["sessions"]["pal:resident"]["current_user_turn"] == len(answers)
                assert execution["result_snapshots"]["refs"] == []
            # Exact human semantic parity, not equality of the unrelated
            # full legacy tool/identity prompt and the ordinary native prompt.
            for i, (old_body, new_body) in enumerate(zip(wires["legacy"], wires["native"], strict=True)):
                expected = []
                for question, answer in list(answers.items())[:i]:
                    expected.extend([("user", question), ("assistant", answer)])
                expected.append(("user", list(answers)[i]))
                assert transcript(old_body) == transcript(new_body) == expected
            assert all(body.get("tools") for body in wires["legacy"])
            assert all(bool(body.get("tools")) == installed for body in wires["native"])
            for bodies in wires.values():
                assert all(body.get("tools") == bodies[0].get("tools") for body in bodies)
            assert settings(old_root) == settings(new_root) == expected_settings("fixture-offline", "off")

            def stats(name, measurement):
                turns = measurement["turns"]
                warm = turns[4:]
                values = sorted(row["terminal_ns"] / 1e6 for row in warm)
                assert len(values) == 100
                return {"p50_ms": statistics.median(values), "p95_ms": values[94], "p99_ms": values[98],
                        "ready": measurement["ready"], "last": turns[-1],
                        "median_warm_pss_kib": statistics.median(row["pss_kib"] for row in warm),
                        "median_warm_rss_kib": statistics.median(row["rss_kib"] for row in warm),
                        "peak_hwm_kib": max(row["hwm_kib"] for row in turns),
                        "first_request_body_bytes": wire_sizes[name][0],
                        "last_request_body_bytes": wire_sizes[name][-1]}
            def digest(path):
                return hashlib.sha256(path.read_bytes()).hexdigest()
            build_keys = {"CMAKE_BUILD_TYPE", "CMAKE_CXX_COMPILER", "CMAKE_CXX_FLAGS",
                          "CMAKE_CXX_FLAGS_RELEASE", "PAL_NATIVE_LEASE_CHECKING", "PAL_NATIVE_MODEL_NOEXCEPT"}
            build_profile = {}
            for line in (build / "CMakeCache.txt").read_text().splitlines():
                key = line.split(":", 1)[0]
                if key in build_keys:
                    build_profile[key] = line.split("=", 1)[1]
            cpu = next(line.partition(":")[2].strip() for line in Path("/proc/cpuinfo").read_text().splitlines()
                       if line.startswith("model name"))
            images = prefix / "lib/pal-native" if installed else build
            report = {"native_entry": native_command[1],
                      "direct_tools": {name: sorted(tool["function"]["name"] for tool in bodies[0].get("tools", []))
                                       for name, bodies in wires.items()},
                      "native_manifest": "installed-default" if common else "explicit-fixture",
                      "native_checkpoint_sequence": expected_sequence,
                      "legacy_revision": revision,
                      "native_revision": subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip(),
                      "native_executable_sha256": digest(cli),
                      "native_model_host_sha256": digest(images / "libpal_native_model_host.so"),
                      "native_ir_sha256": digest(images / "libpal_native_ir.so"),
                      "shape_sha256": digest(images / "pal_model_openai_completion.so"),
                      "assembly_sha256": digest(images / "pal_model_default_assembly.so"),
                      "strategy_sha256": digest(images / "pal_model_common_strategies.so"),
                      "build_profile": build_profile, "cpu": cpu,
                      "python": sys.version, "platform": platform.platform(), "order": order,
                      "turn_count": len(answers), "warmup_turns": 4,
                      "measurements": measurements, "request_body_bytes": wire_sizes,
                      "summary": {name: stats(name, data) for name, data in measurements.items()}}
            if installed:
                assert {"call_tool", "search_tools", "man_tool", "start_bunshin_workflow",
                        "recall_memory", "upsert_checklist"} <= set(report["direct_tools"]["native"])
            default_report = "common-bundle-dialogue-benchmark.json" if common else "ordinary-dialogue-benchmark.json"
            if installed:
                default_report = "installed-dialogue-benchmark.json"
            path = Path(os.environ.get("PAL_NATIVE_DIALOGUE_BENCHMARK_REPORT", str(build / default_report)))
            path.write_text(json.dumps(report, indent=2) + "\n")
            print(json.dumps(report["summary"], indent=2))
            return

        # The explicit settings command must not generate. Both runtimes
        # then close and reopen the same private storage.
        lines = ["first private question",
                 "/think high" if control in ("effort", "migration") else "/reset" if control == "reset" else f"/model {target}",
                 "second private question"]
        if common and control == "migration" and not (unbound or compact_before_binding):
            # Let legacy produce the entire checkpoint with the explicit
            # declarations already in place, before any replay pins exist.
            old_root.chmod(0o700)
            for endpoint in endpoints:
                bind_fixture(old_root, endpoint)
        legacy_first = old("dialogue", lines)
        legacy_second = old("dialogue", ["third private question"])
        assert legacy_first["checkpoint"] == legacy_second["checkpoint"] == "l1_saved"
        for frames, answer in [(legacy_first["frames"][0], "first private answer"),
                               (legacy_first["frames"][2], "second private answer"),
                               (legacy_second["frames"][0], "third private answer")]:
            assert answer in json.dumps(frames), frames
        legacy_requests = list(requests)
        legacy_counts = list(count_requests)
        assert len(legacy_requests) == (4 if compacting else 3)
        # The legacy full resident exposes its fixed tool schema even
        # for this endpoint. The local provider returns only text; the
        # independent native ordinary-dialogue composition has no tools.
        assert all(body.get("tools") for i, body in enumerate(legacy_requests) if not compacting or i != 1)
        if control == "migration":
            from pal.memory.persistence.journal import open_resident_journal

            # The actual independently produced old checkpoint includes
            # Execution even though these human turns invoke no tools.
            # Never manufacture a Memory-only checkpoint by removing it.
            snapshot = open_resident_journal(old_root, read_only=True).read()
            assert snapshot and snapshot["logical_coroutine_id"] == "pal:resident"
            assert {name: value["schema_version"] for name, value in snapshot["modules"].items()} == {
                "memory": "6", "checklist": "1", "execution": "2"}
            sequence = snapshot["sequence"]
            assert sequence > 0
            assert len(snapshot["modules"]["memory"]["payload"]["l1_turns"]) == 3
            if compact_before_binding:
                compacted = old("dialogue", ["/compact"])
                assert "Context compacted." in json.dumps(compacted["frames"]), compacted
                snapshot = open_resident_journal(old_root, read_only=True).read()
                assert snapshot["sequence"] > sequence
                sequence = snapshot["sequence"]
                assert compact_summary in json.dumps(snapshot["modules"]["memory"])
            prior_requests = 4 if compact_before_binding else 3
            legacy_file = old_root / "data/core/resident_checkpoint.json"
            original = legacy_file.read_bytes()
            assert original
            shutil.copytree(old_root / "data/core", new_root / "data/core")
            (new_root / "data/security").mkdir(mode=0o700)
            shutil.copy2(old_root / "data/security/runtime_state.key", new_root / "data/security/runtime_state.key")
            with sqlite3.connect(old_root / "pal.sqlite3") as source, sqlite3.connect(new_root / "pal.sqlite3") as destination:
                source.backup(destination)
            new_root.chmod(0o700)
            current = Path(__file__).resolve().parents[3]
            local_env = {**env, "PAL_HOME": str(new_root),
                         "PYTHONPATH": f"{current / 'src'}:{current}"}
            native_env = {**local_env, "PYTHONHOME": "/pal-fixture-no-python",
                          "PYTHONPATH": "/pal-fixture-no-python"}

            def diagnostic(*args, expected=0):
                result = subprocess.run([str(cli), *args], text=True, capture_output=True,
                                        timeout=30, env=native_env)
                assert result.returncode == expected, (result.stdout, result.stderr)
                return result.stdout

            args = ("check-checkpoint", "--runtime-root", str(new_root))
            assert diagnostic(*args, expected=1) == "checkpoint: refused (legacy_present)\n"
            imported = subprocess.run(
                [sys.executable, str(current / "scripts/migrate_resident_journal.py"), "import-v1", str(new_root)],
                text=True, capture_output=True, timeout=30, env=local_env)
            assert imported.returncode == 0, (imported.stdout, imported.stderr)
            assert imported.stdout == f"Verified resident recovery sequence {sequence}\n"
            assert open_resident_journal(new_root, read_only=True).read() == snapshot
            authenticated = f"checkpoint: authenticated\nsequence: {sequence}\n"
            assert diagnostic(*args) == authenticated
            assert legacy_file.read_bytes() == (new_root / "data/core/resident_checkpoint.json").read_bytes() == original

            # The roster is the independent composition contract, not
            # inferred from untrusted storage. The read-only diagnostic
            # prepares Memory and leaves all other module bytes detached.
            descriptors = [{"id": "memory", "schema": "6", "readable": ["6"], "order": 100},
                           {"id": "checklist", "schema": "1", "readable": ["1"], "order": 150},
                           {"id": "execution", "schema": "2", "readable": ["2"], "order": 200}]
            desc = tmp_path / "restore-descriptors.json"
            def check_roster(modules, expected=0):
                desc.write_text(json.dumps({"host": "pal:resident", "modules": modules,
                                            "replay_shapes": ["openai_completion"]}))
                return diagnostic("check-restore", "--runtime-root", str(new_root),
                                  "--manifest", str(desc), expected=expected)
            assert check_roster(descriptors) == f"restore: memory prepared\nsequence: {sequence}\n"
            assert check_roster(descriptors[:2], expected=1) == "restore: refused (manifest)\n"

            # Omitting any persisted module still refuses before changing
            # the durable checkpoint or contacting the provider.
            def durable():
                files = new_root / "data/core"
                return {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                        for p in files.iterdir()
                        if p.is_file() and (p.name.startswith("resident_state.v2.") or
                                            p.name == "resident_checkpoint.json")}
            before = durable()
            invocation = [str(cli)]
            memcheck = os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1"
            if memcheck:
                invocation = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                              "--show-leak-kinds=all", "--errors-for-leak-kinds=definite,indirect,possible", *invocation]
            deployment = json.loads(manifest.read_text())
            deployment["schema"] = "pal.native.dialogue.v3"
            deployment["modules"] = ["memory", "checklist"]
            manifest.write_text(json.dumps(deployment))
            refused = subprocess.run(
                [*invocation, "dialogue", "--runtime-root", str(new_root), "--deployment", str(manifest)],
                input="", text=True, capture_output=True, timeout=30, env=native_env)
            if memcheck:
                print(refused.stderr)
            assert refused.returncode == 1, (refused.stdout, refused.stderr)
            events = [json.loads(line) for line in refused.stdout.splitlines()]
            assert len(events) == 1 and events[0]["event"] == "error" and events[0]["stage"] == "restore", events
            fault = events[0]["fault"]
            assert fault["recovery_stage"] == "manifest" and fault["recovery_sequence"] == sequence
            assert fault["manifest_code"] == 3 and fault["extra_modules"] == ["execution"], fault
            assert "first private question" not in json.dumps(events)
            assert len(requests) == prior_requests and not count_requests
            assert durable() == before and diagnostic(*args) == authenticated
            assert open_resident_journal(new_root, read_only=True).read() == snapshot

            # Explicitly mount the real passive logical clock alongside
            # Memory and Checklist; no tool surface or file grants are
            # added. Restart with the actual next generation on disk.
            deployment["modules"] = ["memory", "checklist", "execution"]
            manifest.write_text(json.dumps(deployment))
            # Legacy Wizard re-enables its synthetic stub:// endpoint
            # on each start. Remove that test-only, inactive endpoint using
            # the explicit offline native catalogue API before exercising
            # the real HTTP fixture. No checkpoint record is edited.
            diagnostic("llm", "delete", "stub-stub-model", "--runtime-root", str(new_root))
            assert durable() == before
            if unbound:
                database = new_root / "pal.sqlite3"
                original_db = database.read_bytes()
                bind_fixture(new_root, "fixture-offline", conflict_sequence=sequence)
                assert database.read_bytes() == original_db and durable() == before
                assert open_resident_journal(new_root, read_only=True).read() == snapshot
                assert len(requests) == 3 and not count_requests
                return
            if compact_before_binding:
                for endpoint in endpoints:
                    bind_fixture(new_root, endpoint)
            if common:
                manifest.unlink()
                assert durable() == before

            async def resume_common(word):
                import asyncio
                from itertools import count
                from pal.channel.endpoints.socket_protocol import read_socket_message
                from pal.tty.session import SocketSession

                process = await asyncio.create_subprocess_exec(*invocation, "dialogue-resident-socket",
                    "--runtime-root", str(new_root), stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=native_env)
                errors = asyncio.create_task(process.stderr.read())
                peer = None
                try:
                    ready = json.loads(await asyncio.wait_for(process.stdout.readline(), 30))
                    assert ready["event"] == "ready" and ready["restored"] and ready["common_resident"], ready
                    reader, writer = await asyncio.open_unix_connection(new_root / "pal.sock")
                    identities = count()
                    peer = SocketSession(reader, writer, read_socket_message, lambda: f"import-{next(identities)}")
                    async def send(text):
                        identity = await peer.send(text)
                        async def collect():
                            return [frame async for frame in peer.stream_response(identity)]
                        frames = await asyncio.wait_for(collect(), 30)
                        assert all(frame["request_id"] == identity for frame in frames)
                        return frames
                    replies = await send(f"{word} private question")
                    assert replies[-1]["type"] == "llm_done", replies
                    assert "".join(frame.get("text", "") for frame in replies) == f"{word} private answer"
                    assert (await send("/quit"))[-1]["type"] == "done"
                    closed = json.loads(await asyncio.wait_for(process.stdout.readline(), 30))
                    assert closed["event"] == "closed" and closed["configuration_closed"]
                    assert await asyncio.wait_for(process.wait(), 30) == 0
                finally:
                    if peer:
                        await peer.aclose()
                    if process.returncode is None:
                        process.kill()
                        await process.wait()
                    stderr = (await errors).decode(errors="replace")
                    if memcheck or process.returncode:
                        print(stderr)
                    if memcheck and process.returncode == 0:
                        assert "ERROR SUMMARY: 0 errors" in stderr

            old_execution = snapshot["modules"]["execution"]["payload"]
            assert old_execution["result_snapshots"]["refs"] == []
            old_sessions = old_execution["logical_execution"]["sessions"]
            prior_clock = old_sessions.get("pal:resident", {}).get("current_user_turn", 0)
            for offset, word in enumerate(("fourth", "fifth"), 1):
                if common:
                    import asyncio
                    asyncio.run(resume_common(word))
                else:
                    result = subprocess.run(
                        [*invocation, "dialogue", "--runtime-root", str(new_root), "--deployment", str(manifest)],
                        input=f"{word} private question\n/quit\n", text=True, capture_output=True, timeout=60, env=native_env)
                    if memcheck:
                        print(result.stderr)
                        assert "ERROR SUMMARY: 0 errors" in result.stderr
                    assert result.returncode == 0, (result.stdout, result.stderr)
                    events = [json.loads(line) for line in result.stdout.splitlines()]
                    assert any(row.get("event") == "reply" and row.get("text") == f"{word} private answer"
                               for row in events), events
                restored = open_resident_journal(new_root, read_only=True).read()
                assert restored["sequence"] > sequence
                assert restored["modules"]["checklist"] == snapshot["modules"]["checklist"]
                execution = restored["modules"]["execution"]["payload"]
                assert execution["result_snapshots"] == old_execution["result_snapshots"]
                sessions = execution["logical_execution"]["sessions"]
                clock = sessions["pal:resident"]
                assert clock["current_user_turn"] == prior_clock + offset
                for sid, prior in old_sessions.items():
                    if sid == "pal:resident":
                        assert prior["input_ids"].items() <= clock["input_ids"].items()
                    else:
                        assert sessions[sid] == prior
                assert old_execution["turn_contexts"].items() <= execution["turn_contexts"].items()
                assert not requests[-1].get("tools")
                wire = str(message_rows(requests[-1]))
                if compact_before_binding:
                    assert compact_summary in wire and "first private question" not in wire
                else:
                    assert "first private question" in wire and "third private answer" in wire
            assert len(requests) == prior_requests + 2 and not count_requests
            assert legacy_file.read_bytes() == original
            # Recover onto a distinct root after both native writes. Reading
            # the stale legacy checkpoint would silently lose two exchanges.
            recovery = tmp_path / "recovery"
            recovery.mkdir(mode=0o700)
            (recovery / "data/security").mkdir(parents=True, mode=0o700)
            shutil.copy2(new_root / "data/security/runtime_state.key", recovery / "data/security/runtime_state.key")
            with sqlite3.connect(new_root / "pal.sqlite3") as db, sqlite3.connect(recovery / "pal.sqlite3") as target_db:
                db.backup(target_db)
            frozen = durable()
            exported = subprocess.run(
                [sys.executable, str(current / "scripts/migrate_resident_journal.py"), "export-v1",
                 str(new_root), str(recovery)], text=True, capture_output=True, timeout=30, env=local_env)
            assert exported.returncode == 0, (exported.stdout, exported.stderr)
            assert exported.stdout == f"Verified resident recovery sequence {restored['sequence']}\n"
            assert open_resident_journal(recovery, read_only=True).read() == restored
            recovered = old("dialogue", ["sixth private question"], runtime=recovery)
            assert recovered["checkpoint"] == "l1_saved"
            assert "sixth private answer" in json.dumps(recovered["frames"])
            assert len(requests) == prior_requests + 3
            wire = str(message_rows(requests[-1]))
            assert all(f"{word} private {part}" in wire for word in ("fourth", "fifth") for part in ("question", "answer"))
            assert "sixth private question" in wire
            assert durable() == frozen and legacy_file.read_bytes() == original
            print(f"legacy sequence {sequence}: full encrypted import, passive restore, resumed ordinary dialogue and restart pass")
            return
        requests.clear()
        count_requests.clear()

        native_command = [str(cli), "dialogue-resident-socket" if common else "dialogue", "--runtime-root", str(new_root),
                          "--deployment", str(manifest)]
        if common:
            new_root.chmod(0o700)
        memcheck = os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1"
        if memcheck:
            native_command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                              "--show-leak-kinds=all", "--errors-for-leak-kinds=definite,indirect,possible", *native_command]
        native_env = {**env, "PAL_HOME": str(new_root),
                      "PYTHONPATH": "/pal-fixture-no-python", "PYTHONHOME": "/pal-fixture-no-python"}

        def native(lines):
            result = subprocess.run(native_command, input="\n".join([*lines, "/quit", ""]),
                                    text=True, capture_output=True, timeout=30, env=native_env)
            assert result.returncode == 0, (result.stdout, result.stderr)
            if memcheck:
                print(result.stderr)
            return [json.loads(line) for line in result.stdout.splitlines()]

        def native_switch():
            # Observe the actual durable settings between advice and
            # confirmation on the same live private process.
            process = subprocess.Popen(native_command, stdin=subprocess.PIPE,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                       text=True, bufsize=1, env=native_env)
            events = []
            try:
                def receive(kind):
                    assert select.select([process.stdout], [], [], 15)[0], kind
                    event = json.loads(process.stdout.readline())
                    assert event["event"] == kind, event
                    events.append(event)
                    return event

                def send(line):
                    process.stdin.write(line + "\n")
                    process.stdin.flush()

                receive("ready")
                send(lines[0])
                receive("reply")
                if control == "reset":
                    send("/reset")
                    advice = receive("reset_confirmation")
                    assert advice["checkpoint"] == 1 and len(requests) == 1
                    assert settings(new_root) == expected_settings("fixture-offline", "off")
                    send("/reset confirm " + advice["request_id"])
                    result = receive("reset")
                    assert result["ready"] and result["published"] and result["checkpoint"] == 2
                    assert len(requests) == 1 and settings(new_root) == expected_settings("fixture-offline", "off")
                else:
                    send(f"/model {target} high")
                    advice = receive("advice")
                    if compacting:
                        assert advice["compact_required"] and advice["compact_confirmable"] and not advice["confirmable"], advice
                    else:
                        assert advice["confirmable"] and not advice["compact_required"], advice
                    assert len(requests) == 1
                    assert settings(new_root) == expected_settings("fixture-offline", "off")
                    send("/confirm")
                    if compacting:
                        assert receive("selected") == {"event": "selected", "endpoint": target,
                                                       "effort": "high", "compact_checkpoint": 2}
                        assert len(requests) == 2
                    else:
                        assert receive("selected") == {"event": "selected", "endpoint": target, "effort": "high"}
                        assert len(requests) == 1
                    assert settings(new_root)["active_llm_endpoint_id"] == target
                    assert settings(new_root)[f"think_level:{target}"] == "high"
                send(lines[2])
                receive("reply")
                send("/quit")
                out, err = process.communicate(timeout=30)
                assert process.returncode == 0, (out, err)
                if memcheck:
                    print(err)
                events.extend(json.loads(line) for line in out.splitlines())
                return events
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=5)

        async def native_common(inputs, *, switch=False):
            import asyncio
            from itertools import count
            from pal.channel.endpoints.socket_protocol import read_socket_message
            from pal.tty.session import SocketSession

            proc = await asyncio.create_subprocess_exec(*native_command, stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.PIPE, env=native_env)
            errors = asyncio.create_task(proc.stderr.read())
            session = None
            observations = []
            try:
                ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                assert ready["event"] == "ready" and ready["common_resident"], ready
                observations.append(ready)
                reader, writer = await asyncio.open_unix_connection(new_root / "pal.sock")
                ids = count()
                session = SocketSession(reader, writer, read_socket_message, lambda: f"oracle-{next(ids)}")

                async def send(line):
                    request = await session.send(line)
                    async def collect():
                        return [frame async for frame in session.stream_response(request)]
                    frames = await asyncio.wait_for(collect(), 30)
                    assert all(frame["request_id"] == request for frame in frames)
                    assert sum(frame["type"] in ("done", "llm_done", "error") for frame in frames) == 1
                    assert frames[-1]["type"] in ("done", "llm_done"), frames
                    return frames

                async def answer(line):
                    frames = await send(line)
                    assert frames[-1]["type"] == "llm_done" and frames[-1]["finish_reason"] == "stop"
                    text = "".join(frame.get("text", "") for frame in frames if frame["type"] == "text_delta")
                    # Normalize only the observable human text for the
                    # shared transcript comparison; no synthesized domain
                    # receipt, checkpoint or provider submission evidence.
                    observations.append({"event": "reply", "text": text})
                    maps = Path(f"/proc/{proc.pid}/maps")
                    if maps.is_file():
                        assert "libpython" not in maps.read_text()

                if switch:
                    await answer(inputs[0])
                    if control == "reset":
                        offered = await send("/reset")
                        confirmation = offered[0]["text"].splitlines()[-1]
                        assert confirmation.startswith("/reset confirm ") and len(requests) == 1
                        assert settings(new_root) == expected_settings("fixture-offline", "off")
                        result = json.loads((await send(confirmation))[0]["text"])
                        assert result["event"] == "reset" and result["ready"] and result["published"] and result["checkpoint"] == 4
                        assert len(requests) == 1 and settings(new_root) == expected_settings("fixture-offline", "off")
                    else:
                        advised = await send(f"/model {target} high")
                        advice = json.loads(advised[0]["text"].splitlines()[0])
                        assert advice["event"] == "advice"
                        if compacting:
                            assert advice["compact_required"] and advice["compact_confirmable"] and not advice["confirmable"], advice
                        else:
                            assert advice["confirmable"] and not advice["compact_required"], advice
                        assert len(requests) == 1 and settings(new_root) == expected_settings("fixture-offline", "off")
                        confirmation = await send("/confirm")
                        selected = json.loads(confirmation[0]["text"])
                        assert selected == {"event": "selected", "endpoint": target, "effort": "high",
                                            **({"compact_checkpoint": 4} if compacting else {})}
                        assert len(requests) == (2 if compacting else 1)
                        assert settings(new_root)["active_llm_endpoint_id"] == target
                        assert settings(new_root)[f"think_level:{target}"] == "high"
                    await answer(inputs[2])
                else:
                    for line in inputs:
                        if line.startswith("/"):
                            frames = await send(line)
                            assert frames[-1]["type"] == "done"
                            if line == "/think high":
                                assert json.loads(frames[0]["text"])["level"] == "high"
                        else:
                            await answer(line)
                assert (await send("/quit"))[-1]["type"] == "done"
                closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                assert closed["event"] == "closed" and closed["configuration_closed"], closed
                assert not closed["delivery_failed"] and not closed["configuration_failed"]
                observations.append(closed)
                assert await asyncio.wait_for(proc.wait(), 30) == 0
                return observations
            finally:
                if session:
                    await session.aclose()
                if proc.returncode is None:
                    proc.kill()
                    await proc.wait()
                stderr = await errors
                if memcheck or proc.returncode:
                    print(stderr.decode(errors="replace"))

        if common:
            import asyncio
            first = asyncio.run(native_common(lines, switch=control != "effort"))
            second = asyncio.run(native_common(["third private question"]))
        else:
            first = native(lines) if control == "effort" else native_switch()
            second = native(["third private question"])
        # The migration fixture also declares fourth through sixth answers, but
        # this comparison sends only its own explicit human inputs.
        expected_replies = [answers[line] for line in (*lines, "third private question") if line in answers]
        assert [event["text"] for event in first + second if event["event"] == "reply"] == expected_replies
        assert first[-1]["event"] == second[-1]["event"] == "closed"
        expected_checkpoint = (7 if compacting or control == "reset" else 6) if common else (3 if compacting or control == "reset" else 2)
        assert second[0]["restored"] and second[0]["checkpoint"] == expected_checkpoint
        expected_models = ["offline", "offline", target_model, target_model] if compacting else ["offline"] * 3
        assert len(requests) == len(expected_models) and all(not body.get("tools") for body in requests)
        assert [body["model"] for body in legacy_requests] == [body["model"] for body in requests] == expected_models
        assert settings(old_root) == settings(new_root) == expected_settings(
            "fixture-offline" if control in ("effort", "reset") else target, "off" if control == "reset" else "high")
        print(f"{control}: legacy/native generations={len(legacy_requests)}/{len(requests)}, "
              f"read-only counts={len(legacy_counts)}/{len(count_requests)}")
        for i, (previous, current) in enumerate(zip(legacy_requests, requests, strict=True)):
            if compacting and i == 1:
                continue  # different, explicitly compared compaction prompt shapes
            assert transcript(previous) == transcript(current)
        if compacting:
            for body in (legacy_requests[-2], legacy_requests[-1], requests[-2], requests[-1]):
                assert compact_summary in json.dumps(body)
                assert "first private question" not in json.dumps(body)
            assert transcript(requests[-1]) == [
                ("user", "second private question"), ("assistant", "second private answer"),
                ("user", "third private question")]
        elif control == "reset":
            assert "Soft reset complete" in json.dumps(legacy_first["frames"][1])
            assert transcript(requests[1]) == [("user", "second private question")]
            assert transcript(requests[-1]) == [
                ("user", "second private question"), ("assistant", "second private answer"),
                ("user", "third private question")]
            for root in (old_root, new_root):
                rows = [json.loads(line) for file in (root / "data/conversation-history").glob("*.jsonl")
                        for line in file.read_text().splitlines()]
                archived = [row for row in rows if row.get("type") == "message"]
                assert sum("first private question" in json.dumps(row) for row in archived) == 1
                assert sum("first private answer" in json.dumps(row) for row in archived) == 1
        else:
            assert transcript(requests[-1]) == [
                ("user", "first private question"), ("assistant", "first private answer"),
                ("user", "second private question"), ("assistant", "second private answer"),
                ("user", "third private question")]

    finally:
        server.shutdown()
        server.server_close()
        worker.join(timeout=5)
