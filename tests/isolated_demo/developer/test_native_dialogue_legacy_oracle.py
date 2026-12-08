"""Actual legacy/native ordinary human dialogue, independent process oracle."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest


def test_ordinary_dialogue_legacy_oracle(tmp_path):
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
    requests = []
    answers = {"first private question": "first private answer",
               "second private question": "second private answer",
               "third private question": "third private answer"}

    def content(value):
        if isinstance(value, str):
            return value
        return "".join(part.get("text", "") for part in value if isinstance(part, dict))

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            assert self.path == "/v1/chat/completions"
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            requests.append(body)
            assert body.get("model") == "offline"
            text = content(body["messages"][-1]["content"])
            answer = next(answer for question, answer in answers.items() if question in text)
            response = json.dumps({
                "id": f"fixture-{len(requests)}", "object": "chat.completion", "model": "offline",
                "choices": [{"index": 0, "message": {"role": "assistant", "content": answer},
                             "finish_reason": "stop"}],
                "usage": {"prompt_tokens": 35, "completion_tokens": 5, "total_tokens": 40},
            }).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(response)))
            self.end_headers()
            self.wfile.write(response)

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
        assert result.returncode == 0, (result.stdout, result.stderr)
        if mode == "dialogue":
            marker = next(line for line in result.stdout.splitlines() if line.startswith("PAL_ORACLE_RESULT="))
            return json.loads(marker.split("=", 1)[1])

    def settings(root):
        with sqlite3.connect(root / "pal.sqlite3") as db:
            return dict(db.execute("SELECT setting_key, setting_value FROM pal_runtime_settings WHERE setting_key IN "
                                   "('active_llm_endpoint_id','think_level:fixture-offline')"))

    def transcript(request):
        # Compare only the human-authored/visible assistant dialogue. The
        # legacy runtime has its own full prompt/context/tool composition,
        # which the independent native ordinary-dialogue host does not share.
        rows = []
        for row in request["messages"]:
            value = row["content"]
            parts = [value] if isinstance(value, str) else [
                part.get("text", "") for part in value if isinstance(part, dict)]
            for text in parts:
                for token in [*answers, *answers.values()]:
                    if token in text:
                        assert text == token, (row["role"], text)
                        rows.append((row["role"], token))
        return rows

    try:
        old("prepare", None, f"http://127.0.0.1:{server.server_port}/v1")
        with sqlite3.connect(old_root / "pal.sqlite3") as source, sqlite3.connect(new_root / "pal.sqlite3") as target:
            source.backup(target)
        config = "[llm]\nrequest_timeout_seconds=5\n[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n"
        for root in (old_root, new_root):
            (root / "config.toml").write_text(config)
        def artifact(name):
            return {"identity": name, "path": str(build / f"pal_model_{name}.so"), "revision": "oracle-v1"}
        manifest = new_root / "deployment.json"
        manifest.write_text(json.dumps({
            "schema": "pal.native.dialogue.v2",
            "shapes": [artifact("openai_completion")], "assemblies": [artifact("default_assembly")],
            "strategies": [artifact("common_strategies")],
            "selections": [{"endpoint": "fixture-offline", "assembly": "default_assembly",
                            "strategy": "common_strategies", "ca": "", "direct": True}],
        }))

        # The explicit settings command must not generate. Both runtimes
        # then close and reopen the same private storage.
        lines = ["first private question", "/think high", "second private question"]
        legacy_first = old("dialogue", lines)
        legacy_second = old("dialogue", ["third private question"])
        assert legacy_first["checkpoint"] == legacy_second["checkpoint"] == "l1_saved"
        for frames, answer in [(legacy_first["frames"][0], "first private answer"),
                               (legacy_first["frames"][2], "second private answer"),
                               (legacy_second["frames"][0], "third private answer")]:
            assert answer in json.dumps(frames), frames
        legacy_requests = list(requests)
        assert len(legacy_requests) == 3
        # The legacy full resident exposes its fixed tool schema even
        # for this endpoint. The local provider returns only text; the
        # independent native ordinary-dialogue composition has no tools.
        assert all(body.get("tools") for body in legacy_requests)
        requests.clear()

        def native(lines):
            result = subprocess.run([str(cli), "dialogue", "--runtime-root", str(new_root),
                                     "--deployment", str(manifest)],
                                    input="\n".join([*lines, "/quit", ""]), text=True,
                                    capture_output=True, timeout=30,
                                    env={**env, "PAL_HOME": str(new_root),
                                         "PYTHONPATH": "/pal-fixture-no-python", "PYTHONHOME": "/pal-fixture-no-python"})
            assert result.returncode == 0, (result.stdout, result.stderr)
            return [json.loads(line) for line in result.stdout.splitlines()]

        first = native(lines)
        second = native(["third private question"])
        assert [event["text"] for event in first + second if event["event"] == "reply"] == list(answers.values())
        assert first[-1]["event"] == second[-1]["event"] == "closed"
        assert second[0]["restored"] and second[0]["checkpoint"] == 2
        assert len(requests) == 3 and all(not body.get("tools") for body in requests)
        assert settings(old_root) == settings(new_root) == {
            "active_llm_endpoint_id": "fixture-offline", "think_level:fixture-offline": "high"}
        for previous, current in zip(legacy_requests, requests, strict=True):
            assert transcript(previous) == transcript(current)
        assert transcript(requests[-1]) == [
            ("user", "first private question"), ("assistant", "first private answer"),
            ("user", "second private question"), ("assistant", "second private answer"),
            ("user", "third private question")]
    finally:
        server.shutdown()
        server.server_close()
        worker.join(timeout=5)
