"""Actual legacy/native ordinary human dialogue, independent process oracle."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import select
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest


@pytest.mark.parametrize("control", ["effort", "model", "handoff", "responses", "anthropic", "gemini", "reset"])
def test_ordinary_dialogue_legacy_oracle(tmp_path, control):
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not legacy or not build:
        pytest.skip("independent legacy checkout and native build not supplied")
    legacy, build = Path(legacy).resolve(), Path(build).resolve()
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
    cross = cross_shapes.get(control)
    compacting = control == "handoff" or cross is not None
    target_model = cross[1] if cross else "offline-mirror" if control == "handoff" else "offline"
    target = f"fixture-{target_model}" if compacting else "mirror-offline"
    endpoints = ["fixture-offline", "mirror-offline", "fixture-offline-mirror"]
    if cross:
        endpoints.append(target)
    requests = []
    count_requests = []
    compact_summary = "The first private exchange was summarized."
    answers = {"first private question": "first private answer",
               "second private question": "second private answer",
               "third private question": "third private answer"}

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
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if self.path.endswith(("/input_tokens", "/count_tokens", ":countTokens")):
                # A read-only budget operation is not a generation.
                count_requests.append(self.path)
                response = {"input_tokens": 35, "total_tokens": 35, "totalTokens": 35}
            else:
                requests.append(body)
                number = len(requests)
                shape_path = "/chat/completions" if not cross or number <= 2 else cross[2]
                assert self.path.endswith(shape_path), self.path
                assert body.get("model") == ("offline" if compacting and number <= 2 else target_model)
                if compacting and number == 2:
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

    def old(mode, lines=None, *extra):
        result = subprocess.run([sys.executable, str(oracle), mode, str(old_root), *extra],
                                input=None if lines is None else json.dumps(lines),
                                text=True, capture_output=True, timeout=75, env=env, cwd=legacy)
        if result.returncode != 0:
            pytest.fail(result.stdout + "\n" + result.stderr)
        if mode == "dialogue":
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
        with sqlite3.connect(old_root / "pal.sqlite3") as source, sqlite3.connect(new_root / "pal.sqlite3") as destination:
            source.backup(destination)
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

        # The explicit settings command must not generate. Both runtimes
        # then close and reopen the same private storage.
        lines = ["first private question",
                 "/think high" if control == "effort" else "/reset" if control == "reset" else f"/model {target}",
                 "second private question"]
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
        requests.clear()
        count_requests.clear()

        native_command = [str(cli), "dialogue", "--runtime-root", str(new_root),
                          "--deployment", str(manifest)]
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

        first = native(lines) if control == "effort" else native_switch()
        second = native(["third private question"])
        assert [event["text"] for event in first + second if event["event"] == "reply"] == list(answers.values())
        assert first[-1]["event"] == second[-1]["event"] == "closed"
        assert second[0]["restored"] and second[0]["checkpoint"] == (3 if compacting or control == "reset" else 2)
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
