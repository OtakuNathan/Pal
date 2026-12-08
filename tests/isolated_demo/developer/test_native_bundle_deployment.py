"""Independent human bootstrap binds the actual relocatable native image roster."""
from __future__ import annotations

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile
import threading

import pytest

from tests.isolated_demo.developer.test_native_dialogue import create_identity_profile
from pal.shared.repository_guidance import REPOSITORY_WORK_GUIDANCE


DECLARATION = {"native_model": {"assembly": "default_assembly", "common_strategy": "common_strategies",
                                "replay_contract": "fixture:installed", "options": {}}}


def _build() -> Path:
    value = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not value or not (Path(value) / "pal-native").is_file():
        pytest.skip("independent native bundle build not supplied")
    return Path(value).resolve()


def _environment() -> dict:
    env = {**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python",
           "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key", "NO_PROXY": "127.0.0.1,localhost"}
    for key in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"):
        env.pop(key, None)
    return env


def _command(executable, root, *extra):
    args = [str(executable), "dialogue", "--runtime-root", str(root), *extra]
    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
        args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *args]
    return args


def _run(executable, root, text="", expected=0, extra=()):
    result = subprocess.run(_command(executable, root, *extra), input=text, capture_output=True,
                            text=True, env=_environment(), timeout=60)
    assert result.returncode == expected, (result.stdout, result.stderr)
    return [json.loads(line) for line in result.stdout.splitlines()]


@pytest.fixture
def provider():
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            answer = {"id": f"fixture-{len(seen)}", "model": body["model"],
                      "choices": [{"index": 0, "message": {"role": "assistant", "content": f"answer {len(seen)}"},
                                   "finish_reason": "stop"}],
                      "usage": {"prompt_tokens": 20, "completion_tokens": 4, "total_tokens": 24}}
            data = json.dumps(answer).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        yield f"http://127.0.0.1:{server.server_port}/v1", seen
    finally:
        server.shutdown()
        server.server_close()
        worker.join(3)


def _seed(root, url, declaration=DECLARATION):
    root.mkdir(mode=0o700, exist_ok=True)
    db = root / "pal.sqlite3"
    with sqlite3.connect(db) as connection:
        connection.executescript("""
            CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);
            INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','fixture-offline','fixture');
            CREATE TABLE llm_endpoints(endpoint_id TEXT PRIMARY KEY,provider TEXT,model_id TEXT,display_name TEXT,
                wire_shape TEXT,transport TEXT,base_url TEXT,auth_kind TEXT,credential_ref TEXT,context_window INTEGER,max_output_tokens INTEGER,
                thinking_levels_blob TEXT,default_thinking_level TEXT,supports_tools INTEGER,supports_streaming INTEGER,
                supports_vision INTEGER,input_modalities_blob TEXT,output_modalities_blob TEXT,priority INTEGER,enabled INTEGER,
                capabilities_blob TEXT,notes TEXT);
        """)
        _insert_endpoint(connection, url, "fixture", declaration)
    create_identity_profile(db)
    (root / "config.toml").write_text("[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n[llm]\nrequest_timeout_seconds=3\n")
    return db


def _insert_endpoint(connection, url, provider, declaration=DECLARATION):
    connection.execute("INSERT INTO llm_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                       (f"{provider}-offline", provider, "offline", None, "openai_completion", "http", url,
                        "api_key_ref", "PAL_SYNTHETIC_HOST_KEY", 4096, 64, '["off","low","high"]', "off", 0, 0, 0,
                        '["text"]', '["text"]', 0, 1, json.dumps(declaration), None))


@pytest.fixture
def relocated_bundle(tmp_path):
    build = _build()
    with tempfile.TemporaryDirectory(prefix="native-bundle-", dir=tmp_path) as work:
        work = Path(work)
        prefix = work / "original"
        result = subprocess.run(["cmake", "--install", str(build), "--config", "Release",
                                 "--prefix", str(prefix), "--component", "NativeBootstrap"],
                                capture_output=True, text=True, timeout=60)
        assert result.returncode == 0, (result.stdout, result.stderr)
        relocated = work / "relocated"
        prefix.rename(relocated)
        yield relocated / "bin/pal-native", relocated / "lib/pal-native"


@pytest.mark.parametrize("installed", [False, True])
def test_bundle_deployment_without_manifest_actual_dialogue_restore_and_refresh(tmp_path, provider, request, installed):
    executable = request.getfixturevalue("relocated_bundle")[0] if installed else _build() / "pal-native"
    url, seen = provider
    root = tmp_path / "runtime"
    db = _seed(root, url)
    first = _run(executable, root, "first question\n/quit\n")
    assert [event["event"] for event in first] == ["ready", "reply", "closed"], first
    assert first[1]["checkpoint"] == 1 and first[1]["text"] == "answer 1"
    with sqlite3.connect(db) as connection:
        _insert_endpoint(connection, url, "mirror")
    resumed = _run(executable, root, "second question\n/model refresh\n/model mirror-offline low\n/confirm\n/think high\nthird question\n/quit\n")
    assert resumed[0]["restored"] and resumed[0]["checkpoint"] == 1
    assert [event["event"] for event in resumed] == ["ready", "reply", "model_refreshed", "advice", "selected", "effort", "reply", "closed"], resumed
    assert resumed[4]["endpoint"] == "mirror-offline" and resumed[5]["level"] == "high"
    assert resumed[6]["checkpoint"] == 3
    assert len(seen) == 3 and all(not body.get("tools") for body in seen)
    wires = [json.dumps(body, ensure_ascii=False) for body in seen]
    assert all("Original Pal" in wire and wire.count(REPOSITORY_WORK_GUIDANCE) == 1 for wire in wires)
    assert "first question" in wires[1] and "third question" in wires[2]
    assert seen[2]["reasoning_effort"] == "high"
    assert not (root / "deployment.json").exists()


@pytest.mark.parametrize("declaration", [{}, {"native_model": {**DECLARATION["native_model"], "assembly": "unregistered_assembly"}}])
def test_bundle_deployment_refuses_unknown_persisted_logical_image(tmp_path, provider, declaration):
    url, seen = provider
    root = tmp_path / "runtime"
    _seed(root, url, declaration)
    result = _run(_build() / "pal-native", root, expected=1)
    assert result[-1]["stage"] == "catalogue" and result[-1]["policy_code"] == 4
    assert result[-1]["refused"] == "fixture-offline" and not seen


@pytest.mark.parametrize("missing", ["absent", "symlink", "fifo"])
def test_bundle_deployment_requires_complete_regular_inventory(tmp_path, provider, relocated_bundle, missing):
    executable, images = relocated_bundle
    url, seen = provider
    root = tmp_path / "runtime"
    db = _seed(root, url)
    fingerprint = db.read_bytes()
    image = next(images.glob("pal_model_gemini_assembly.*"))
    backup = image.with_name("private-backup-image")
    image.rename(backup)
    if missing == "symlink":
        image.symlink_to(backup)
    elif missing == "fifo":
        os.mkfifo(image, 0o600)
    result = _run(executable, root, expected=1)
    assert result[-1]["stage"] == "deployment" and result[-1]["image"] == "gemini_assembly"
    assert result[-1]["bundle_code"] in {4, 5}
    assert result[-1]["image_cleanup"] == result[-1]["directory_cleanup"] == 0
    assert db.read_bytes() == fingerprint and not seen
    assert not (root / "data/core/resident_state.v2.head").exists()
    assert backup.is_file()
    if missing != "absent":
        assert image.exists()
    if missing != "absent":
        image.unlink()
    backup.rename(image)
    assert _run(executable, root, "/quit\n")[0]["event"] == "ready"


def test_bundle_refresh_refuses_changed_image_without_retiring_current_generation(tmp_path, provider, relocated_bundle):
    import select

    executable, images = relocated_bundle
    url, seen = provider
    root = tmp_path / "runtime"
    db = _seed(root, url)
    process = subprocess.Popen(_command(executable, root), stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               env=_environment(), text=True, bufsize=1)
    image = next(images.glob("pal_model_gemini_assembly.*"))
    backup = image.with_name("private-backup-image")

    def receive(kind):
        assert select.select([process.stdout], [], [], 30)[0], kind
        line = process.stdout.readline()
        assert line, (kind, process.poll())
        event = json.loads(line)
        assert event["event"] == kind, event
        return event

    def send(line, kind):
        process.stdin.write(line + "\n")
        process.stdin.flush()
        return receive(kind)

    try:
        receive("ready")
        assert send("first question", "reply")["checkpoint"] == 1
        image.rename(backup)
        shutil.copyfile(backup, image)
        with image.open("ab") as stream:
            stream.write(b"private fixture changed revision")
        assert send("/model refresh", "model_refresh_refused")["source_code"] == 2
        assert send("second question", "reply")["checkpoint"] == 2
        image.unlink()
        backup.rename(image)
        with sqlite3.connect(db) as connection:
            _insert_endpoint(connection, url, "mirror")
        refreshed = send("/model refresh", "model_refreshed")
        assert refreshed["ready"] and refreshed["generation"] == 2
        assert len(seen) == 2
        assert send("/model mirror-offline low", "advice")["confirmable"]
        assert send("/confirm", "selected")["endpoint"] == "mirror-offline"
        assert send("third question", "reply")["checkpoint"] == 3
        send("/quit", "closed")
        assert process.wait(timeout=30) == 0, process.stderr.read()
        assert len(seen) == 3
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=10)
        if backup.exists():
            image.unlink(missing_ok=True)
            backup.rename(image)


def test_bundle_accepts_authenticated_memory_only_checkpoint_from_explicit_deployment(tmp_path, provider):
    build = _build()
    executable = build / "pal-native"
    url, seen = provider
    root = tmp_path / "runtime"
    _seed(root, url)

    def artifact(identity):
        return {"identity": identity, "path": str(next(build.glob(f"pal_model_{identity}.*"))),
                "revision": "explicit-fixture"}

    manifest = root / "explicit.json"
    manifest.write_text(json.dumps({"schema": "pal.native.dialogue.v4", "modules": ["memory"],
                                    "shapes": [artifact("openai_completion")],
                                    "assemblies": [artifact("default_assembly")],
                                    "strategies": [artifact("common_strategies")],
                                    "transport": {"ca": "", "direct": True}}))
    first = _run(executable, root, "first question\n/quit\n", extra=("--deployment", str(manifest)))
    assert first[1]["checkpoint"] == 1
    manifest.unlink()
    resumed = _run(executable, root, "second question\n/quit\n")
    assert resumed[0]["restored"] and resumed[0]["checkpoint"] == 1
    assert resumed[1]["checkpoint"] == 2 and resumed[1]["text"] == "answer 2"
    assert len(seen) == 2 and "first question" in json.dumps(seen[1])


def test_bundle_deployment_local_socket_needs_no_manifest(tmp_path, provider):
    import socket
    from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync

    executable = _build() / "pal-native"
    url, seen = provider
    root = tmp_path / "runtime"
    _seed(root, url)
    command = _command(executable, root)
    command[command.index("dialogue")] = "dialogue-socket"
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               env=_environment(), text=True, bufsize=1)
    try:
        import select
        assert select.select([process.stdout], [], [], 30)[0]
        ready = json.loads(process.stdout.readline())
        assert ready["event"] == "ready", ready
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
            peer.settimeout(15)
            peer.connect(str(root / "pal.sock"))
            with peer.makefile("rb") as stream:
                def send(identity, line):
                    peer.sendall(pack_sidecar_message({"type": "user_message", "request_id": identity,
                                                       "text": line, "attachments": []}))
                    replies = []
                    while True:
                        reply = read_sidecar_message_sync(stream)
                        assert reply["request_id"] == identity
                        replies.append(reply)
                        if reply["type"] in {"llm_done", "done", "error"}:
                            return replies

                replies = send("question", "ordinary socket question")
                assert replies[-1]["type"] == "llm_done"
                assert "answer 1" in "".join(item.get("text", "") for item in replies)
                assert send("quit", "/quit")[-1]["type"] == "done"
        assert process.wait(timeout=30) == 0, process.stderr.read()
        assert len(seen) == 1 and not seen[0].get("tools")
        assert not (root / "deployment.json").exists()
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=10)
