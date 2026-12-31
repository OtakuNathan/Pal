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

from tests.isolated_demo.developer.test_native_dialogue import create_channel_endpoint_schema, create_identity_profile
from tests.isolated_demo.developer.resident_preamble import REPOSITORY_WORK_GUIDANCE, CORE_SYSTEM_INSTRUCTIONS


DECLARATION = {"native_model": {"assembly": "default_assembly", "common_strategy": "common_strategies",
                                "replay_contract": "fixture:installed", "options": {}}}

# The actual fixed system policies add about 700 fixture-estimated
# tokens. Keep the synthetic budget geometry (L fits, L+R exceeds,
# compact+R fits) rather than deleting real instructions.
COMPACT_CONTEXT_WINDOW = 3120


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


def _command(executable, root, *extra, entry="dialogue"):
    args = [str(executable), entry, "--runtime-root", str(root), *extra]
    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
        args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *args]
    return args


def _run(executable, root, text="", expected=0, extra=(), entry="dialogue"):
    result = subprocess.run(_command(executable, root, *extra, entry=entry), input=text, capture_output=True,
                            text=True, env=_environment(), timeout=60)
    assert result.returncode == expected, (result.stdout, result.stderr)
    return [json.loads(line) for line in result.stdout.splitlines()]


@pytest.fixture
def compact_gate():
    entered, release = threading.Event(), threading.Event()
    try:
        yield entered, release
    finally:
        release.set()


@pytest.fixture
def provider(request, compact_gate, tmp_path):
    seen = []
    mode = getattr(request, "param", None)

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            if mode == "provider_rejected":
                data = b'{"error":{"message":"private fixture refusal","type":"invalid_request_error"}}'
                self.send_response(400)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            if mode in {"cache_hot_compact", "cache_hot_compact_failed", "cache_hot_compact_cancel", "cache_hot_compact_proposal"}:
                assert self.path.endswith("/responses") and not body.get("tools")
                heartbeat = body["max_output_tokens"] == 16
                compact = "Produce a bounded continuity checkpoint" in json.dumps(body)
                if compact:
                    text = json.dumps({"schema": "pal.compaction.continuity.v1", "kind": "pal",
                                       "summary": {"summary": "Private hot checkpoint."},
                                       "continuity": {"constraints": [], "state": [], "decisions": [], "references": []},
                                       "retained_result_refs": []})
                    if mode == "cache_hot_compact_proposal":
                        document = json.loads(text)
                        document["memory_candidates"] = [{"kind": "fact", "title": "Private hot candidate",
                            "summary": "Private hot body", "source_excerpt": "Private hot source", "topics": ["fixture"]}]
                        text = json.dumps(document)
                    if mode == "cache_hot_compact_failed":
                        text = "invalid compact candidate"
                    if mode == "cache_hot_compact_cancel":
                        import time
                        (tmp_path / "paid-start").touch()
                        time.sleep(.6)
                else:
                    text = "PING" if heartbeat else "answer 1" if len(seen) == 1 else "answer 2"
                answer = {"id": f"resp_{len(seen)}", "object": "response", "model": body["model"], "status": "completed",
                          "output": [{"type": "message", "id": f"msg_{len(seen)}", "role": "assistant", "status": "completed",
                                      "content": [{"type": "output_text", "text": text, "annotations": []}]}],
                          "usage": {"input_tokens": 50000, "output_tokens": 1 if heartbeat else 3,
                                    "input_tokens_details": {"cached_tokens": 49000 if heartbeat or compact else 40000,
                                                             "cache_write_tokens": 0 if heartbeat or compact else 9000}}}
                data = json.dumps(answer).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            if mode in {"cache_paid", "cache_paid_cancel", "cache_paid_failed", "cache_paid_reasoning"}:
                assert self.path.endswith("/responses") and not body.get("tools")
                heartbeat = len(seen) > 1
                if heartbeat and mode == "cache_paid_cancel":
                    import time
                    (tmp_path / "paid-start").touch()
                    time.sleep(1.0)
                answer = {"id": f"resp_{len(seen)}", "object": "response", "model": body["model"], "status": "completed",
                          "output": [{"type": "message", "id": f"msg_{len(seen)}", "role": "assistant", "status": "completed",
                                      "content": [{"type": "output_text", "text": "PING" if heartbeat else "answer 1", "annotations": []}]}],
                          "usage": {"input_tokens": 50000, "output_tokens": 1 if heartbeat else 3,
                                    "input_tokens_details": {"cached_tokens": 49000 if heartbeat else 40000,
                                                             "cache_write_tokens": 0 if heartbeat else 9000}}}
                if heartbeat and mode == "cache_paid_failed":
                    answer.pop("usage")
                if heartbeat and mode == "cache_paid_reasoning":
                    answer["input_transformations"] = [{"id": "rs_fixture", "action": "removed", "type": "reasoning",
                                                        "reason": "prefix_mismatch"}]
                data = json.dumps(answer).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            if mode and mode.startswith("opaque_"):
                # Only the loopback fixture implements provider opaque compact.
                # Preserve the request path separately from the actual wire.
                body["_fixture_path"] = self.path
                status = 200
                if self.path.endswith("/compact"):
                    if mode == "opaque_held":
                        entered, release = compact_gate
                        entered.set()
                        assert release.wait(20), "opaque compact fixture was not released"
                    answer = {"output": [{"type": "message", "role": "user",
                                          "content": [{"type": "input_text", "text": "private compacted left"}]},
                                         {"type": "compaction", "id": "cmp_fixture",
                                          "encrypted_content": "SYNTHETIC_WINDOW_" * 10}],
                              "usage": {"input_tokens": 1800, "output_tokens": 80}}
                elif self.path.endswith("/input_tokens"):
                    successor = any(item.get("type") == "compaction" for item in body["input"])
                    pending = not successor and "private right marker" in json.dumps(body)
                    if (pending and mode == "opaque_count_error") or (successor and mode == "opaque_required_count_error"):
                        status = 503
                        answer = {"error": {"code": "fixture_count_refused", "message": "private count refusal"}}
                    else:
                        if pending and mode == "opaque_count_held":
                            entered, release = compact_gate
                            entered.set()
                            assert release.wait(20), "ordinary count fixture was not released"
                        tokens = 10**9 if successor and mode == "opaque_refused" else len(json.dumps(body)) // 4
                        if pending and mode == "opaque_count_fits":
                            tokens = COMPACT_CONTEXT_WINDOW - 300
                        answer = {"object": "response.input_tokens", "input_tokens": tokens}
                else:
                    ordinary = sum(not item["_fixture_path"].endswith(("/compact", "/input_tokens")) for item in seen)
                    answer = {"id": f"resp_{ordinary}", "object": "response", "model": body["model"], "status": "completed",
                              "output": [{"type": "message", "id": f"msg_{ordinary}", "role": "assistant", "status": "completed",
                                          "content": [{"type": "output_text", "text": f"answer {ordinary}", "annotations": []}]}],
                              "usage": {"input_tokens": len(json.dumps(body)) // 4, "output_tokens": 4}}
                data = json.dumps(answer).encode()
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            text = f"answer {len(seen)}"
            if "Produce a bounded continuity checkpoint" in json.dumps(body):
                text = json.dumps({"schema": "pal.compaction.continuity.v1", "kind": "pal",
                                   "summary": {"summary": "Private left summary."},
                                   "continuity": {"constraints": [], "state": [], "decisions": [], "references": []},
                                   "retained_result_refs": []})
                if mode == "bad_compact":
                    text = "invalid checkpoint fixture"
                elif mode == "held_compact":
                    entered, release = compact_gate
                    entered.set()
                    assert release.wait(20), "compact fixture was not released"
            prompt_tokens = len(json.dumps(body)) // 4 if "private left marker" in json.dumps(body) or "private right marker" in json.dumps(body) else 20
            if mode == "cache_notice":
                prompt_tokens = 5000
            answer = {"id": f"fixture-{len(seen)}", "model": body["model"],
                      "choices": [{"index": 0, "message": {"role": "assistant", "content": text},
                                   "finish_reason": "stop"}],
                      "usage": {"prompt_tokens": prompt_tokens, "completion_tokens": 4, "total_tokens": prompt_tokens + 4}}
            if mode == "cache_anthropic":
                answer = {"id": "msg_fixture", "type": "message", "role": "assistant", "model": body["model"],
                          "content": [{"type": "text", "text": text}], "stop_reason": "end_turn",
                          "usage": {"input_tokens": 20, "output_tokens": 4}}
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
    create_channel_endpoint_schema(db)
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


@pytest.mark.parametrize("options,dialect,decision", [
    ({}, "none", "provider_automatic"),
    ({"enabled": False}, "none", "disabled"),
    ({"protocol": "openai_chat_explicit", "mode": "implicit"}, "openai_automatic", "provider_automatic"),
    ({"protocol": "openai_chat_explicit", "mode": "explicit"}, "openai_chat_explicit", "session_chase_tail"),
    ({"protocol": "openai_chat_explicit", "mode": "hybrid"}, "openai_chat_explicit", "hybrid_fixed_anchors"),
])
def test_cache_policy_status(tmp_path, provider, options, dialect, decision):
    url, seen = provider
    root = tmp_path / "runtime"
    db = _seed(root, url, {**DECLARATION, "prompt_cache": options})
    with sqlite3.connect(db) as connection:
        _insert_endpoint(connection, url, "mirror")
    events = _run(_build() / "pal-native", root,
                  "/status\nprivate marker input\n/status\n/status\n/model mirror-offline low\n/confirm\n/status\n/quit\n")
    before, after, repeated, switched = [item for item in events if item["event"] == "status"]
    assert len(seen) == 1 and "prompt_cache_policy" not in before
    policy = after["prompt_cache_policy"]
    assert policy == repeated["prompt_cache_policy"]
    assert policy["dialect"] == dialect and policy["decision"] == decision
    assert set(policy) == {"dialect", "decision", "breakpoints"}
    points = policy["breakpoints"]
    assert set(points) <= {"stable", "anchor_fixed", "tail_current", "tail_previous"}
    assert len(points) == json.dumps(seen[0]).count('"prompt_cache_breakpoint"')
    assert bool(points) == (options.get("mode") in ("explicit", "hybrid"))
    assert switched["endpoint"] == "mirror-offline" and "prompt_cache_policy" not in switched


@pytest.mark.parametrize("provider,shape,protocol,advance", [
    ("opaque_ok", "openai_response", "openai_responses_explicit", True),
    ("cache_anthropic", "anthropic_messages", "anthropic_explicit", True),
    ("cache_anthropic", "anthropic_messages", "anthropic_explicit", False),
], indirect=["provider"])
def test_cache_policy_status_shape_receipt(tmp_path, provider, shape, protocol, advance):
    url, seen = provider
    root = tmp_path / "runtime"
    cache = {"protocol": protocol, "mode": "explicit"}
    if shape == "anthropic_messages":
        cache.update(minimum_tokens=1, net_threshold_tokens=1 if advance else 1000000, anchor_write_multiplier=1.)
    db = _seed(root, url, {**DECLARATION, "prompt_cache": cache})
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET wire_shape=?", (shape,))
    events = _run(_build() / "pal-native", root, "first question\n/status\n/quit\n")
    assert events[1]["event"] == "reply", events
    policy = events[2]["prompt_cache_policy"]
    assert policy["dialect"] == protocol
    assert len(seen) == 1
    if shape == "anthropic_messages":
        anchor = "economic_advance" if advance else "economic_batching"
        assert policy["decision"] == f"anchor:{anchor};frontier:unavailable"
        assert policy["breakpoints"] == (["stable", "anchor_candidate"] if advance else ["stable"])
        field = "cache_control"
    else:
        assert policy["decision"] == "session_chase_tail"
        field = "prompt_cache_breakpoint"
    assert policy["breakpoints"]
    assert len(policy["breakpoints"]) == json.dumps(seen[0]).count(f'"{field}"')


def test_model_advice_retains_target_when_fixed_prompt_cannot_fit(tmp_path, provider):
    root = tmp_path / "r"
    url, seen = provider
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        _insert_endpoint(connection, url, "mirror")
        connection.execute("UPDATE llm_endpoints SET context_window=128 WHERE endpoint_id='mirror-offline'")
    events = _run(_build() / "pal-native", root, "/model mirror-offline low\n/quit\n")
    advice = next(item for item in events if item["event"] == "advice")
    assert (advice["target_endpoint"], advice["target_effort"]) == ("mirror-offline", "low")
    assert not advice["fixed_fits"] and not advice["confirmable"] and not advice.get("compact_confirmable")
    assert not seen
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("fixture-offline",)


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
    for body in seen:
        system = [message["content"] for message in body["messages"] if message["role"] == "system"]
        for policy in CORE_SYSTEM_INSTRUCTIONS:
            assert sum(content.count(policy) for content in system if isinstance(content, str)) == 1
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


@pytest.mark.parametrize("entry", ["dialogue", "dialogue-resident-socket"])
@pytest.mark.parametrize("missing", ["absent", "symlink", "fifo"])
def test_bundle_deployment_requires_complete_regular_inventory(tmp_path, provider, relocated_bundle, missing, entry):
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
    result = _run(executable, root, expected=1, entry=entry)
    error = result[0]
    assert error["stage"] == "deployment" and error["image"] == "gemini_assembly"
    assert error["bundle_code"] in {4, 5}
    assert error["image_cleanup"] == error["directory_cleanup"] == 0
    assert not any(row.get("event") == "ready" for row in result)
    assert not (root / "pal.sock").exists() and not (root / "data/control/config.sock").exists()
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


@pytest.mark.parametrize("previous_modules", [
    ("memory",), ("memory", "checklist"), ("memory", "execution"), ("memory", "checklist", "execution"),
])
def test_bundle_accepts_authenticated_previous_roster(tmp_path, provider, previous_modules):
    from pal.memory.persistence.journal import open_resident_journal
    build = _build()
    executable = build / "pal-native"
    url, seen = provider
    root = tmp_path / "runtime"
    _seed(root, url)

    def artifact(identity):
        return {"identity": identity, "path": str(next(build.glob(f"pal_model_{identity}.*"))),
                "revision": "explicit-fixture"}

    manifest = root / "explicit.json"
    deployment = {"schema": "pal.native.dialogue.v4", "modules": list(previous_modules),
                  "shapes": [artifact("openai_completion")], "assemblies": [artifact("default_assembly")],
                  "strategies": [artifact("common_strategies")], "transport": {"ca": "", "direct": True}}
    manifest.write_text(json.dumps(deployment))
    first = _run(executable, root, "first question\n/quit\n", extra=("--deployment", str(manifest)))
    assert first[1]["checkpoint"] == 1
    previous = open_resident_journal(root, read_only=True).read()
    assert set(previous["modules"]) == set(previous_modules)
    old_execution = previous["modules"].get("execution")
    if old_execution is None:
        # An explicit custom graph does not acquire the built-in cold
        # introduction policy merely by naming the same target modules.
        manifest.write_text(json.dumps({**deployment, "modules": ["memory", "checklist", "execution"]}))
        refused = _run(executable, root, expected=1, extra=("--deployment", str(manifest)))
        assert refused[0]["stage"] == "restore" and refused[0]["fault"]["recovery_stage"] == "manifest"
        assert "execution" in refused[0]["fault"]["missing_modules"]
        assert open_resident_journal(root, read_only=True).read() == previous and len(seen) == 1
    manifest.unlink()
    # An admitted cold start alone does not write a synthesized snapshot.
    opened = _run(executable, root, "/quit\n")
    assert opened[0]["restored"] and opened[0]["checkpoint"] == 1
    assert open_resident_journal(root, read_only=True).read() == previous and len(seen) == 1
    resumed = _run(executable, root, "second question\n/quit\n")
    assert resumed[0]["restored"] and resumed[0]["checkpoint"] == 1
    assert resumed[1]["checkpoint"] == 2 and resumed[1]["text"] == "answer 2"
    assert len(seen) == 2 and "first question" in json.dumps(seen[1])
    current = open_resident_journal(root, read_only=True).read()
    assert set(current["modules"]) == {"memory", "checklist", "execution"}
    if "checklist" in previous["modules"]:
        assert current["modules"]["checklist"] == previous["modules"]["checklist"]
    execution = current["modules"]["execution"]["payload"]
    assert execution["result_snapshots"] == {"refs": []}
    clock = execution["logical_execution"]["sessions"]["pal:resident"]
    assert clock["current_user_turn"] == (2 if old_execution else 1)
    assert not clock["snapshots"] and not clock["file_results"]
    assert len(execution["turn_contexts"]) == (2 if old_execution else 1)
    if old_execution:
        assert old_execution["payload"]["turn_contexts"].items() <= execution["turn_contexts"].items()
    else:
        assert "first question" not in json.dumps(execution)
    assert _run(executable, root, "/quit\n")[0]["checkpoint"] == 2
    assert open_resident_journal(root, read_only=True).read() == current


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


@pytest.mark.parametrize("installed", [False, True])
def test_common_bundle_restores_and_refreshes_without_deployment(tmp_path, provider, request, installed):
    """Exercise the actual common-loop graph from its executable-relative inventory."""
    import asyncio
    from itertools import count

    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.control.configuration import configuration_endpoint
    from pal.foundation.sidecar import SidecarRpcClient
    from pal.tty.session import SocketSession

    if installed:
        executable, images = request.getfixturevalue("relocated_bundle")
    else:
        images = _build()
        executable = images / "pal-native"
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    command = _command(executable, root, entry="dialogue-resident-socket")
    memcheck = os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1"
    expected_checkpoint = 0

    async def run(restored):
        nonlocal expected_checkpoint
        process = await asyncio.create_subprocess_exec(*command, stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE, env=_environment())
        errors = asyncio.create_task(process.stderr.read())
        session = None
        try:
            ready = json.loads(await asyncio.wait_for(process.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["common_resident"] and ready["restored"] == restored, ready
            assert ready["checkpoint"] == expected_checkpoint
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            ids = count()
            session = SocketSession(reader, writer, read_socket_message, lambda: f"bundle-{next(ids)}")
            endpoint = configuration_endpoint(root)
            config = SidecarRpcClient(endpoint, request_timeout_seconds=10, unix_only=True)
            assert endpoint.socket_path.stat().st_mode & 0o777 == 0o600

            async def send(line):
                identity = await session.send(line)
                async def collect():
                    return [frame async for frame in session.stream_response(identity)]
                replies = await asyncio.wait_for(collect(), 30)
                assert all(frame["request_id"] == identity for frame in replies)
                assert sum(frame["type"] in ("done", "error", "llm_done") for frame in replies) == 1
                return replies

            async def answer(line, *, transient=False):
                nonlocal expected_checkpoint
                reply = await send(line)
                assert reply[-1]["type"] == "llm_done" and reply[-1]["finish_reason"] == "stop", reply
                assert "".join(frame.get("text", "") for frame in reply if frame["type"] == "text_delta") == f"answer {len(seen)}"
                if not transient:
                    expected_checkpoint += 3
                maps = Path(f"/proc/{process.pid}/maps")
                if maps.is_file():
                    loaded = maps.read_text()
                    assert "libpython" not in loaded
                    assert str(images / "pal_model_openai_completion.so") in loaded
                    assert str(images / "libpal_native_model_host.so") in loaded
                    assert str(images / "libpal_native_ir.so") in loaded

            async def control(line):
                reply = await send(line)
                assert reply[-1]["type"] == "done", reply
                return json.loads(reply[0]["text"].splitlines()[0])

            identity = await config.request("identity.inspect", {})
            assert identity["state"]["persona"]["display_name"] == "Original Pal"
            registry = await config.request("control.inspect", {})
            commands = sorted(["btw", "control", "status", "interrupt", "model", "refresh_llm_endpoint", "log", "think",
                               "cache_policy", "compact", "reset", "confirm", "quit", "memory_review"])
            assert registry["state"]["commands"] == commands
            assert registry["state"]["command_count"] == len(commands) and registry["state"]["alias_count"] == 2
            before_controls = len(seen)
            status = await control(" /StAtUs@Pal ")
            assert status["active_turns"] == 0
            for invalid in ("/STATUS extra", "/BtW@Pal", "/unknown_command@Pal"):
                refused = await send(invalid)
                assert refused[-1]["type"] == "error", refused
            assert len(seen) == before_controls
            # Native CLI follows the exact live runtime lease to the relocated
            # configuration listener instead of reading the database fallback.
            cli = await asyncio.create_subprocess_exec(str(executable), "identity", "show", "--runtime-root",
                str(root), "--json", stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment())
            out, err = await asyncio.wait_for(cli.communicate(), 30)
            assert cli.returncode == 0 and json.loads(out) == identity, (out, err)
            if installed:
                from tests.isolated_demo.developer.test_native_public_launch import public_configuration
                for route, expected in [(("identity", "show"), identity), (("control", "status"), registry)]:
                    public = await asyncio.to_thread(public_configuration, executable, *route,
                                                     "--runtime-root", root, "--json")
                    assert public.returncode == 0 and json.loads(public.stdout) == expected, public
            assert not (root / "deployment.json").exists()

            if not restored:
                await answer("first installed question")
                if installed:
                    # Only modify a private installed image, never the actual
                    # development artifact or user's runtime. Existing loaded
                    # generation must stay usable, with no silent refresh.
                    image = next(images.glob("pal_model_gemini_assembly.*"))
                    backup = image.with_name("original-private-image")
                    image.rename(backup)
                    try:
                        shutil.copyfile(backup, image)
                        with image.open("ab") as changed:
                            changed.write(b"private bundle revision fixture")
                        refused = await send("/model refresh")
                        assert refused[-1]["type"] == "error"
                        fault = json.loads(refused[-1]["error_text"])[0]
                        assert fault["event"] == "model_refresh_refused" and fault["source_code"] == 2
                        await answer("generation after refused bundle refresh")
                    finally:
                        image.unlink(missing_ok=True)
                        backup.rename(image)
            else:
                # Discover the new persisted endpoint only through a real
                # catalogue refresh of the unchanged built-in image set.
                with sqlite3.connect(db) as connection:
                    _insert_endpoint(connection, url, "mirror")
                refreshed = await control("/REFRESH_LLM_ENDPOINTS@Pal")
                assert refreshed["event"] == "model_refreshed" and refreshed["generation"] == 2 and refreshed["ready"]
                advice = await control("/model mirror-offline low")
                assert advice["event"] == "advice" and advice["confirmable"]
                assert (advice["target_endpoint"], advice["target_effort"]) == ("mirror-offline", "low")
                selected = await control("/confirm")
                assert selected["endpoint"] == "mirror-offline" and selected["effort"] == "low"
                think = await control("/think high")
                assert think["level"] == "high"
                await answer("second installed question")
                await answer("/BtW@Pal transient installed question", transient=True)
                await answer("third installed question")
            final = await send("/quit")
            assert final[-1]["type"] == "done"
            closed = json.loads(await asyncio.wait_for(process.stdout.readline(), 30))
            assert closed["event"] == "closed" and closed["configuration_closed"], closed
            assert closed["outbox_accepted"] == closed["delivered"] and not closed["delivery_failed"]
            assert closed["configuration_accepted"] == closed["configuration_delivered"] and not closed["configuration_failed"]
            assert await asyncio.wait_for(process.wait(), 30) == 0
            assert not (root / "pal.sock").exists() and not endpoint.socket_path.exists()
        finally:
            if session is not None:
                await session.aclose()
            if process.returncode is None:
                process.kill()
                await process.wait()
            stderr = await errors
            if memcheck or process.returncode:
                print(stderr.decode(errors="replace"))

    asyncio.run(run(False))
    asyncio.run(run(True))
    assert len(seen) == (5 if installed else 4) and all(not body.get("tools") for body in seen)
    wires = [json.dumps(body, ensure_ascii=False) for body in seen]
    assert all("Original Pal" in wire and wire.count(REPOSITORY_WORK_GUIDANCE) == 1 for wire in wires)
    assert "first installed question" in wires[-1] and "second installed question" in wires[-1]
    assert "transient installed question" not in wires[-1]
    assert seen[-1]["reasoning_effort"] == "high"
    assert subprocess.check_output([str(executable), "check-checkpoint", "--runtime-root", str(root)],
        text=True, env=_environment()) == f"checkpoint: authenticated\nsequence: {expected_checkpoint}\n"
    from pal.memory.persistence.journal import open_resident_journal
    checkpoint = open_resident_journal(root, read_only=True).read()
    assert set(checkpoint["modules"]) == {"memory", "checklist", "execution"}
    execution = checkpoint["modules"]["execution"]["payload"]
    assert execution["result_snapshots"] == {"refs": []}
    assert execution["logical_execution"]["sessions"]["pal:resident"]["current_user_turn"] == expected_checkpoint // 3
    assert len(execution["turn_contexts"]) == expected_checkpoint // 3


def test_bundle_introduces_execution_while_recovering_predecessor_active_record(tmp_path):
    """An actual abrupt predecessor exit never fabricates an old execution input."""
    import asyncio
    from itertools import count
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.memory.persistence.journal import open_resident_journal
    from pal.tty.session import SocketSession

    entered = threading.Event()
    release = threading.Event()
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            number = len(seen)
            if number == 1:
                entered.set()
                assert release.wait(30)
            answer = {"id": f"fixture-{number}", "model": body["model"],
                      "choices": [{"index": 0, "message": {"role": "assistant", "content": f"answer {number}"},
                                   "finish_reason": "stop"}], "usage": {"prompt_tokens": 20, "completion_tokens": 4}}
            data = json.dumps(answer).encode()
            try:
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                assert number == 1

        def log_message(self, *_):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    build = _build()
    executable = build / "pal-native"
    root = tmp_path / "r"
    _seed(root, f"http://127.0.0.1:{server.server_port}/v1")

    def artifact(identity):
        return {"identity": identity, "path": str(next(build.glob(f"pal_model_{identity}.*"))), "revision": "predecessor-fixture"}

    manifest = root / "predecessor.json"
    manifest.write_text(json.dumps({"schema": "pal.native.dialogue.v4", "modules": ["memory", "checklist"],
                                    "shapes": [artifact("openai_completion")], "assemblies": [artifact("default_assembly")],
                                    "strategies": [artifact("common_strategies")], "transport": {"ca": "", "direct": True}}))

    async def exercise():
        async def open_peer(process):
            ready = json.loads(await asyncio.wait_for(process.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["common_resident"], ready
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            ids = count()
            return ready, SocketSession(reader, writer, read_socket_message, lambda: f"crash-{next(ids)}")

        first = await asyncio.create_subprocess_exec(str(executable), "dialogue-resident-socket", "--runtime-root", str(root),
            "--deployment", str(manifest), stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment())
        errors = asyncio.create_task(first.stderr.read())
        peer = None
        try:
            ready, peer = await open_peer(first)
            assert ready["checkpoint"] == 0
            await peer.send("predecessor interrupted question")
            assert await asyncio.to_thread(entered.wait, 15)
            # Provider submission proves the actual opening checkpoint
            # was joined, but no assistant response has arrived.
            first.kill()
            await first.wait()
        finally:
            release.set()
            if peer:
                await peer.aclose()
            if first.returncode is None:
                first.kill()
                await first.wait()
            await errors
        prior = open_resident_journal(root, read_only=True).read()
        assert prior["sequence"] == 1 and set(prior["modules"]) == {"memory", "checklist"}
        assert prior["modules"]["memory"]["payload"]["l1_turns"][-1]["state"] == "active"
        # Leave both abandoned sockets in place for the next root owner.
        for path in (root / "pal.sock", root / "data/control/config.sock"):
            assert path.is_socket()
        manifest.unlink()
        second = await asyncio.create_subprocess_exec(str(executable), "dialogue-resident-socket", "--runtime-root", str(root),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment())
        errors = asyncio.create_task(second.stderr.read())
        peer = None
        try:
            ready, peer = await open_peer(second)
            assert ready["restored"] and ready["checkpoint"] == 2
            recovered = open_resident_journal(root, read_only=True).read()
            assert recovered["sequence"] == 2 and set(recovered["modules"]) == {"memory", "checklist", "execution"}
            execution = recovered["modules"]["execution"]["payload"]
            assert execution == {"logical_execution": {"sessions": {}}, "turn_contexts": {}, "result_snapshots": {"refs": []}}
            assert recovered["modules"]["memory"]["payload"]["l1_turns"][-1]["state"] == "interrupted"
            assert len(seen) == 1
            async def send(text):
                identity = await peer.send(text)
                async def collect():
                    return [frame async for frame in peer.stream_response(identity)]
                frames = await asyncio.wait_for(collect(), 30)
                assert all(frame["request_id"] == identity for frame in frames)
                return frames
            response = await send("next question")
            assert response[-1]["type"] == "llm_done" and "".join(frame.get("text", "") for frame in response) == "answer 2"
            assert (await send("/quit"))[-1]["type"] == "done"
            assert json.loads(await asyncio.wait_for(second.stdout.readline(), 30))["event"] == "closed"
            assert await asyncio.wait_for(second.wait(), 30) == 0
        finally:
            if peer:
                await peer.aclose()
            if second.returncode is None:
                second.kill()
                await second.wait()
            stderr = await errors
            if second.returncode:
                print(stderr.decode(errors="replace"))
        final = open_resident_journal(root, read_only=True).read()
        assert final["sequence"] == 5
        execution = final["modules"]["execution"]["payload"]
        assert execution["logical_execution"]["sessions"]["pal:resident"]["current_user_turn"] == 1
        assert len(execution["turn_contexts"]) == 1 and not execution["result_snapshots"]["refs"]
        assert len(seen) == 2 and "predecessor interrupted question" in json.dumps(seen[-1])

    try:
        asyncio.run(exercise())
    finally:
        release.set()
        server.shutdown()
        server.server_close()
        thread.join(5)


def test_common_bundle_checklist_prompt_matches_independent_legacy(tmp_path, provider):
    import asyncio
    import sys
    from itertools import count
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.memory.persistence.journal import open_resident_journal
    from pal.tty.session import SocketSession

    pinned = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not pinned:
        pytest.skip("pinned independent legacy source required")
    legacy = Path(pinned).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(legacy), "status", "--porcelain", "--", "src"], text=True).strip()
    build = _build()
    executable = build / "pal-native"
    driver = build / "native_dialogue_driver"
    assert driver.is_file()
    url, seen = provider
    old_root, root, home = (tmp_path / name for name in ("old", "r", "home"))
    home.mkdir()
    env = {"PATH": os.environ["PATH"], "HOME": str(home), "PAL_HOME": str(old_root),
           "PYTHONPATH": str(legacy / "src"), "PYTHONNOUSERSITE": "1",
           "PAL_ORACLE_LEGACY_ROOT": str(legacy), "PAL_DIALOGUE_ORACLE_KEY": "local-synthetic", "LANG": "C.UTF-8"}
    oracle = Path(__file__).with_name("legacy_dialogue_oracle.py")
    for operation, extra in (("prepare", (url,)), ("checklist", ())):
        result = subprocess.run([sys.executable, str(oracle), operation, str(old_root), *extra],
                                cwd=legacy, env=env, capture_output=True, text=True, timeout=75)
        assert result.returncode == 0, (result.stdout, result.stderr)
    assert len(seen) == 3
    prior = list(seen)
    seen.clear()

    _seed(root, url)
    subprocess.run([str(driver), "--seed-passive", str(root)], check=True, timeout=10)
    old = open_resident_journal(root, read_only=True).read()
    assert old["sequence"] == 1 and set(old["modules"]) == {"memory", "checklist"}

    async def run(questions, checkpoint):
        proc = await asyncio.create_subprocess_exec(*_command(executable, root, entry="dialogue-resident-socket"),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment())
        errors = asyncio.create_task(proc.stderr.read())
        session = None
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["common_resident"] and ready["restored"] and ready["checkpoint"] == checkpoint, ready
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            ids = count()
            session = SocketSession(reader, writer, read_socket_message, lambda: f"checklist-{next(ids)}")
            async def send(line):
                identity = await session.send(line)
                async def collect():
                    return [frame async for frame in session.stream_response(identity)]
                frames = await asyncio.wait_for(collect(), 30)
                assert all(frame["request_id"] == identity for frame in frames)
                return frames
            for question in questions:
                frames = await send(question)
                assert frames[-1]["type"] == "llm_done", frames
                assert "".join(frame.get("text", "") for frame in frames) == f"answer {len(seen)}"
            assert (await send("/quit"))[-1]["type"] == "done"
            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
            assert await asyncio.wait_for(proc.wait(), 30) == 0
        finally:
            if session:
                await session.aclose()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            stderr = (await errors).decode(errors="replace")
            if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(stderr)
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" and proc.returncode == 0:
                assert "ERROR SUMMARY: 0 errors" in stderr

    asyncio.run(run(("first private question", "second private question"), 1))
    asyncio.run(run(("third private question",), 7))
    assert len(seen) == 3
    final = open_resident_journal(root, read_only=True).read()
    assert final["sequence"] == 10 and final["modules"]["checklist"] == old["modules"]["checklist"]
    assert final["modules"]["execution"]["payload"]["logical_execution"]["sessions"]["pal:resident"]["current_user_turn"] == 3
    # Both implementations carry the exact same authored checklist fact.
    # The native warm R adds no second copy, and completed/private owner
    # fields never reach the provider. The legacy full tool surface is
    # intentionally not compared to the independent text-only native graph.
    fact = "Pal runtime: Checklist: 2 unfinished steps.\n- private checklist note\n- second note"
    for legacy_body, native_body in zip(prior, seen, strict=True):
        for body in (legacy_body, native_body):
            assert json.dumps(body).count(json.dumps(fact)[1:-1]) == 1, body["messages"]
            assert "completed private note" not in json.dumps(body)
        assert not native_body.get("tools")
        assert "checklist_active" not in json.dumps(native_body)


def test_common_bundle_recovers_durable_active_compact_before_archive_join(tmp_path, provider):
    import asyncio
    from itertools import count
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.memory.persistence.journal import open_resident_journal
    from pal.tty.session import SocketSession

    build = _build()
    executable = build / "pal-native"
    driver = build / "native_memory_checkpoint_driver"
    assert driver.is_file()
    url, seen = provider
    root = tmp_path / "r"
    _seed(root, url)
    subprocess.run([str(driver), "--seed-active-tail-compact", str(root)], check=True, timeout=15)
    before = open_resident_journal(root, read_only=True).read()
    assert before["sequence"] == 2
    memory = before["modules"]["memory"]["payload"]
    assert [row["turn_id"] for row in memory["l1_turns"]] == ["compact-summary", "right"]
    assert memory["l1_turns"][-1]["state"] == "active"
    outbox = root / "data/core/history-outbox"
    assert list(outbox.glob("*.json"))
    assert not seen

    async def run():
        proc = await asyncio.create_subprocess_exec(*_command(executable, root, entry="dialogue-resident-socket"),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment())
        errors = asyncio.create_task(proc.stderr.read())
        session = None
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["restored"] and ready["checkpoint"] == 3, ready
            assert not seen and not list(outbox.glob("*.json"))
            repaired = open_resident_journal(root, read_only=True).read()
            assert repaired["sequence"] == 3
            rows = repaired["modules"]["memory"]["payload"]["l1_turns"]
            assert [row["turn_id"] for row in rows] == ["compact-summary", "right"] and rows[-1]["state"] == "interrupted"
            # The archived L has no active right input. Its outbox is
            # reconciled only after the real interrupted-record repair.
            archive = [json.loads(line) for file in (root / "data/conversation-history").glob("*.jsonl")
                       for line in file.read_text().splitlines()]
            messages = [row for row in archive if row["type"] == "message"]
            assert {row["message_id"] for row in messages} == {"left-user", "left-assistant"} and len(messages) == 2
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            ids = count()
            session = SocketSession(reader, writer, read_socket_message, lambda: f"active-compact-{next(ids)}")
            async def send(line):
                identity = await session.send(line)
                async def collect():
                    return [frame async for frame in session.stream_response(identity)]
                frames = await asyncio.wait_for(collect(), 30)
                assert all(frame["request_id"] == identity for frame in frames)
                return frames
            frames = await send("question after active compact recovery")
            assert frames[-1]["type"] == "llm_done" and "answer 1" in json.dumps(frames)
            assert (await send("/quit"))[-1]["type"] == "done"
            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
            assert await asyncio.wait_for(proc.wait(), 30) == 0
        finally:
            if session:
                await session.aclose()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            stderr = (await errors).decode(errors="replace")
            if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(stderr)
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" and proc.returncode == 0:
                assert "ERROR SUMMARY: 0 errors" in stderr

    asyncio.run(run())
    assert len(seen) == 1
    wire = json.dumps(seen[0])
    assert "private retained active question" in wire and "private retained extra" in wire
    assert "private left question" not in wire and "new fixed prompt" in wire and "old fixed prompt" not in wire
    final = open_resident_journal(root, read_only=True).read()
    assert final["sequence"] == 6 and final["modules"]["execution"]["payload"]["logical_execution"]["sessions"]["pal:resident"]["current_user_turn"] == 1


@pytest.mark.parametrize("provider", ["valid", "bad_compact", "bad_profile", "held_compact", "opaque_valid", "opaque_refused", "opaque_held",
    "opaque_tight", "opaque_count_error", "opaque_required_count_error", "opaque_count_held", "opaque_count_fits", "opaque_summary_only"], indirect=True)
def test_common_bundle_automatic_compact_budget_retains_active_turn(tmp_path, provider, compact_gate, request):
    import asyncio
    from itertools import count
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.memory.persistence.journal import open_resident_journal
    from pal.tty.session import SocketSession
    from tests.isolated_demo.developer.test_native_dialogue import update_identity_profile

    executable = _build() / "pal-native"
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET context_window=?", (COMPACT_CONTEXT_WINDOW,))
        connection.execute("UPDATE user_preferences SET timezone='Pacific/Kiritimati'")
    (root / "config.toml").write_text("[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n[llm]\nrequest_timeout_seconds=3\ncompaction_timeout_seconds=3\n")
    mode = request.node.callspec.params["provider"]
    valid = mode in ("valid", "opaque_valid", "opaque_tight", "opaque_count_fits", "opaque_count_error")
    held = mode in ("held_compact", "opaque_held", "opaque_count_held")
    opaque = mode.startswith("opaque_")
    count_only = mode in ("opaque_count_held", "opaque_count_fits")
    tight = mode == "opaque_tight"
    if mode == "valid":
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE llm_endpoints SET capabilities_blob=?", (json.dumps({
                **DECLARATION, "prompt_cache": {"protocol": "openai_automatic", "mode": "implicit"}}),))
    debug = mode in ("valid", "bad_compact")
    log_path = root / "private-debug/pal.log"
    def operation(body):
        return body.get("_fixture_path", "").rsplit("/", 1)[-1]
    def operations():
        return [operation(body) for body in seen]
    extra = ()
    if opaque:
        build = _build()
        def artifact(identity):
            image = next(build.glob(f"pal_model_{identity}.*"))
            return {"identity": identity, "path": str(image), "revision": "opaque-active-fixture"}
        manifest = root / "explicit.json"
        manifest.write_text(json.dumps({"schema": "pal.native.dialogue.v4", "modules": ["memory", "checklist", "execution"],
            "shapes": [artifact("openai_response")], "assemblies": [artifact("fixture_opaque_assembly")],
            "strategies": [artifact("common_strategies")], "transport": {"ca": "", "direct": True}}))
        declaration = {"native_model": {**DECLARATION["native_model"], "assembly": "fixture_opaque_assembly"},
                       "prompt_cache": {"protocol": "openai_automatic", "mode": "implicit"}}
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE llm_endpoints SET endpoint_id='fixture-gpt-6.2-sol',wire_shape='openai_response',capabilities_blob=?,model_id='gpt-6.2-sol',supports_streaming=0,default_thinking_level='low',thinking_levels_blob=?",
                               (json.dumps(declaration), json.dumps(["low", "high"])))
            connection.execute("UPDATE pal_runtime_settings SET setting_value='fixture-gpt-6.2-sol' WHERE setting_key='active_llm_endpoint_id'")
        extra = ("--deployment", str(manifest))
    if held:
        config = root / "config.toml"
        config.write_text(config.read_text().replace("compaction_timeout_seconds=3", "compaction_timeout_seconds=20")
                          .replace("request_timeout_seconds=3", "request_timeout_seconds=20"))
    left = "private left marker " + "alpha " * (1100 if opaque and not tight else 650)
    right = "private right marker " + "beta " * (500 if opaque and not tight else 1000)

    async def run():
        proc = await asyncio.create_subprocess_exec(*_command(executable, root, *extra, entry="dialogue-resident-socket"),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env={**_environment(), "PAL_LOG_ROOT": str(log_path.parent)})
        errors = asyncio.create_task(proc.stderr.read())
        session = None
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["common_resident"] and not ready["restored"], ready
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            ids = count()
            session = SocketSession(reader, writer, read_socket_message, lambda: f"auto-compact-{next(ids)}")
            async def send(line):
                identity = await session.send(line)
                async def collect():
                    return [frame async for frame in session.stream_response(identity)]
                frames = await asyncio.wait_for(collect(), 30)
                assert all(frame["request_id"] == identity for frame in frames)
                return frames
            first = await send(left)
            assert first[-1]["type"] == "llm_done", first
            if opaque:
                assert operations().count("responses") == 1 and "compact" not in operations(), operations()
            else:
                assert len(seen) == 1
            if mode == "opaque_summary_only":
                assert (await send("/compact"))[-1]["type"] == "done"
                right_input = right * 10
            else:
                right_input = right
            if debug:
                assert not log_path.exists()
                assert (await send("/log start"))[-1]["type"] == "done"
            if mode == "bad_profile":
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE pal_personas SET core_policy='invalid'")
            else:
                update_identity_profile(db)
            if held:
                entered, release = compact_gate
                pending = asyncio.create_task(send(right))
                try:
                    assert await asyncio.to_thread(entered.wait, 15)
                    observer_reader, observer_writer = await asyncio.open_unix_connection(root / "pal.sock")
                    observer = SocketSession(observer_reader, observer_writer, read_socket_message, lambda: f"auto-observer-{next(ids)}")
                    try:
                        interrupt_id = await observer.send("/interrupt")
                        async def collect_interrupt():
                            return [frame async for frame in observer.stream_response(interrupt_id)]
                        interrupt = await asyncio.wait_for(collect_interrupt(), 15)
                        assert interrupt[-1]["type"] == "done" and "Interrupt requested" in interrupt[0]["text"]
                    finally:
                        await observer.aclose()
                finally:
                    release.set()
                second = await pending
            else:
                second = await send(right_input)
            if mode == "opaque_summary_only":
                assert "context budget" in json.dumps(second) and "no longer exists" not in json.dumps(second), second
            if valid:
                assert second[-1]["type"] == "llm_done" and ("answer 2" if opaque else "answer 3") in json.dumps(second), (second, [(body.get("_fixture_path"), len(json.dumps(body))) for body in seen])
                if opaque:
                    assert operations().count("responses") == 2 and operations().count("compact") == (0 if count_only else 1), operations()
                else:
                    assert len(seen) == 3
                    assert seen[0]["prompt_cache_key"] == seen[1]["prompt_cache_key"] == seen[2]["prompt_cache_key"]
            elif held:
                assert second[-1]["type"] == "llm_done" and second[-1]["finish_reason"] == "interrupted", second
                if opaque:
                    assert operations().count("responses") == 1 and operations().count("compact") == (0 if count_only else 1), operations()
                else:
                    assert len(seen) == 2
            else:
                assert second[-1]["type"] == "error", (second, operations())
                if opaque:
                    assert operations().count("responses") == 1 and operations().count("compact") == (0 if count_only else 1), operations()
                else:
                    assert len(seen) == (1 if mode == "bad_profile" else 2)
            if debug:
                assert (await send("/log end"))[-1]["type"] == "done"
            assert (await send("/quit"))[-1]["type"] == "done"
            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
            assert await asyncio.wait_for(proc.wait(), 30) == 0
        finally:
            if session:
                await session.aclose()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            stderr = (await errors).decode(errors="replace")
            if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(stderr)
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" and proc.returncode == 0:
                assert "ERROR SUMMARY: 0 errors" in stderr
        if mode in ("opaque_count_error", "opaque_required_count_error"):
            diagnostics = [json.loads(line.removeprefix("pal-diag ")) for line in stderr.splitlines()
                           if line.startswith("pal-diag ")]
            probes = [event for event in diagnostics if event["event"] == "count_probe_failed"]
            assert all(secret not in stderr for secret in ("private count refusal", "private left marker", "private right marker", "private-fixture-key"))
            if mode == "opaque_count_error":
                assert len(probes) == 1 and probes[0]["http_status"] == 503
                probe = probes[0]
                assert probe["stage"] == "count" and probe["count_action"] == "probe"
                assert probe["model_extent"] == 2 and probe["generation_extent"] == 0
                assert probe["endpoint"] == "fixture-gpt-6.2-sol" and probe["round_index"] == 0
                assert probe["estimate"] >= probe["growth"] > 0 and isinstance(probe["baseline_matched"], bool)
                assert probe["compact_required"] and probe["conservative_estimate"] > probe["target"]
            else:
                assert not probes
                failures = [event for event in diagnostics if event["event"] == "model_operation_failed"]
                assert len(failures) == 1 and failures[0]["stage"] == "compact_count"
                assert failures[0]["http_status"] == 503 and "diagnostic" not in failures[0]
    asyncio.run(run())
    if debug:
        lines = log_path.read_text().splitlines()
        requests = [json.loads(lines[i + 1]) for i, line in enumerate(lines) if line == "=== PAL PROMPT DEBUG ==="]
        outcomes = [json.loads(lines[i + 1]) for i, line in enumerate(lines) if line == "=== PAL LLM OUTCOME ==="]
        assert len(requests) == len(outcomes) == (2 if valid else 1)
        assert [r["response_id"] for r in requests] == [r["response_id"] for r in outcomes]
        compact = json.dumps(requests[0])
        assert "Produce a bounded continuity checkpoint" in compact
        assert "private left marker" in compact and "private right marker" not in compact
        if valid:
            successor = json.dumps(requests[1])
            assert "private right marker" in successor and "private left marker" not in successor
        assert all(r["submission_extent"] == 2 for r in outcomes)
    if mode == "opaque_summary_only":
        assert operations().count("responses") == operations().count("compact") == 1
        saved = open_resident_journal(root, read_only=True).read()
        turns = saved["modules"]["memory"]["payload"]["l1_turns"]
        assert turns[0]["messages"][0]["semantic_kind"] == "runtime_context_summary"
        assert turns[-1]["state"] == "aborted"
        return
    if opaque:
        generations = [body for body in seen if operation(body) == "responses"]
        first = json.dumps(generations[0])
        assert "private left marker" in first and "Original Pal" in first
        pending_counts = [body for body in seen if operation(body) == "input_tokens"
                          and "private right marker" in json.dumps(body) and "private left marker" in json.dumps(body)]
        assert len(pending_counts) == 1, operations()
        if count_only:
            assert len(generations) == (2 if valid else 1) and "compact" not in operations(), operations()
            assert "Original Pal" in json.dumps(pending_counts[0])
            if valid:
                assert pending_counts[0]["input"] == generations[-1]["input"]
                assert "private left marker" in json.dumps(generations[-1]) and "private right marker" in json.dumps(generations[-1])
                assert "Original Pal" in json.dumps(generations[-1]) and "Updated Pal" not in json.dumps(generations[-1])
                assert len(json.dumps(pending_counts[0])) // 4 > COMPACT_CONTEXT_WINDOW - 64 - 16
        else:
            index = operations().index("compact")
            assert seen[index]["prompt_cache_key"] == generations[0]["prompt_cache_key"]
            compact = json.dumps(seen[index])
            successor_count = seen[index + 1]
            assert operation(successor_count) == "input_tokens", operations()
            successor = json.dumps(successor_count)
            assert "private left marker" in compact and "private right marker" not in compact and "Original Pal" in compact
            assert "private right marker" in successor and "private left marker" not in successor and "Updated Pal" in successor
            assert successor.index("SYNTHETIC_WINDOW_") < successor.index("private right marker")
            if valid:
                final = json.dumps(generations[-1])
                assert "private right marker" in final and "private left marker" not in final and "Updated Pal" in final
                assert final.index("SYNTHETIC_WINDOW_") < final.index("private right marker")
                assert successor_count["input"] == generations[-1]["input"]
                if tight:
                    # The provider evidence fits, but adding R to that
                    # already-inclusive token bound exceeds the target.
                    measured = len(json.dumps(successor_count)) // 4
                    assert measured < COMPACT_CONTEXT_WINDOW - 64 - 16 < measured + len(right) // 4
                # If raw count wire is not an identical digest, the
                # resumed ordinary preflight measures again. Its parsed
                # input must still equal the verified successor.
                counts = [body for body in seen[index+1:] if operation(body) == "input_tokens"]
                assert 1 <= len(counts) <= 2 and all(body["input"] == generations[-1]["input"] for body in counts)
            else:
                assert len(generations) == 1
    else:
        first, *remaining = (json.dumps(body) for body in seen)
        assert "private left marker" in first and "Original Pal" in first
        if mode == "bad_profile":
            assert not remaining
        else:
            compact, *successor = remaining
            assert "Produce a bounded continuity checkpoint" in compact and "private left marker" in compact
            assert "private right marker" not in compact and "Original Pal" in compact
            if valid:
                (final,) = successor
                assert "private right marker" in final and "private left marker" not in final
                assert "Private left summary." in final and "Updated Pal" in final and "Original Pal" not in final
            else:
                assert not successor
    assert all(not body.get("tools") for body in seen)
    snapshot = open_resident_journal(root, read_only=True).read()
    assert snapshot["sequence"] == (6 if valid and count_only else 7 if valid else 6 if held and not count_only else 5)
    if not count_only and (valid or held):
        files = list((root / "data/conversation-history").glob("*.jsonl"))
        assert files and all(json.loads(file.read_text().splitlines()[0])["timezone"] == "Pacific/Kiritimati" for file in files)
    if not valid:
        records = snapshot["modules"]["memory"]["payload"]["l1_turns"]
        assert len(records) == 2 and records[-1]["state"] == ("interrupted" if held else "aborted")
        if held and not count_only:
            assert records[0]["turn_id"] == "compact-summary"
    assert snapshot["modules"]["execution"]["payload"]["logical_execution"]["sessions"]["pal:resident"]["current_user_turn"] == 2


@pytest.mark.parametrize("zone", ["Pacific/Kiritimati", "Invalid/PrivateZone", None])
def test_common_archive_timezone_is_startup_policy(tmp_path, provider, zone):
    import asyncio
    import sys
    from itertools import count
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.tty.session import SocketSession

    executable = _build() / "pal-native"
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE user_preferences SET timezone=?", (zone,))

    async def run(reset=False):
        proc = await asyncio.create_subprocess_exec(*_command(executable, root, entry="dialogue-resident-socket"),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment())
        errors = asyncio.create_task(proc.stderr.read())
        session = None
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["common_resident"] and ready["restored"] == reset, ready
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            ids = count()
            session = SocketSession(reader, writer, read_socket_message, lambda: f"calendar-{next(ids)}")
            async def send(line):
                identity = await session.send(line)
                async def collect():
                    return [frame async for frame in session.stream_response(identity)]
                frames = await asyncio.wait_for(collect(), 30)
                assert all(frame["request_id"] == identity for frame in frames)
                return frames
            label = "private second calendar question" if reset else "private first calendar question"
            assert (await send(label))[-1]["type"] == "llm_done"
            if reset:
                offer = await send("/reset")
                assert offer[-1]["type"] == "done", offer
                confirm = offer[0]["text"].splitlines()[-1]
                assert confirm.startswith("/reset confirm ")
                assert (await send(confirm))[-1]["type"] == "done"
            else:
                if zone == "Pacific/Kiritimati":
                    # The profile is prospective, but the archive owner has
                    # already selected its calendar for this incarnation of
                    # the service. A later DB edit is not a live policy switch.
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE user_preferences SET timezone='Etc/GMT+12'")
                assert (await send("/compact"))[-1]["type"] == "done"
            assert (await send("/quit"))[-1]["type"] == "done"
            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
            assert await asyncio.wait_for(proc.wait(), 30) == 0
        finally:
            if session:
                await session.aclose()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            stderr = (await errors).decode(errors="replace")
            if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(stderr)
            if proc.returncode == 0:
                assert ("invalid configured archive timezone" in stderr) == (zone == "Invalid/PrivateZone")
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    assert "ERROR SUMMARY: 0 errors" in stderr

    def archive():
        result = []
        for path in (root / "data/conversation-history").glob("*.jsonl"):
            header, *rows = [json.loads(line) for line in path.read_text().splitlines()]
            assert header["type"] == "header" and path.name == header["date"] + ".jsonl"
            result.extend({"file": path.name, "zone": header["timezone"], "record": row} for row in rows if row["type"] == "message")
        return result

    asyncio.run(run())
    records = archive()
    expected = zone if zone == "Pacific/Kiritimati" else "UTC"
    assert len(records) == 2 and all(row["zone"] == expected for row in records)
    assert any(row["record"]["text"] == "private first calendar question" for row in records)
    if zone == "Pacific/Kiritimati":
        asyncio.run(run(reset=True))
        records = archive()
        first = [row for row in records if row["record"]["text"] == "private first calendar question"]
        second = [row for row in records if row["record"]["text"] == "private second calendar question"]
        assert len(first) == len(second) == 1
        assert first[0]["zone"] == "Pacific/Kiritimati" and second[0]["zone"] == "Etc/GMT+12"
        assert first[0]["file"] != second[0]["file"]
        assert len(seen) == 3

    # Use the original Python writer's date and fallback behavior, in a
    # separate interpreter from the independently pinned legacy checkout.
    pinned = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not pinned:
        pytest.skip("pinned independent legacy archive writer required")
    legacy = Path(pinned).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(legacy), "status", "--porcelain", "--", "src"], text=True).strip()
    oracle = """
from pathlib import Path
import json, sys
from pal.memory.persistence import conversation
from pal.memory.persistence.conversation import ConversationTextJournal
assert Path(conversation.__file__).resolve().is_relative_to(Path.cwd() / "src")
rows = json.load(sys.stdin)
print(json.dumps([{"file": ConversationTextJournal(Path("."), row["configured"] or "UTC").record_path(row["record"]).name,
                   "zone": str(ConversationTextJournal(Path("."), row["configured"] or "UTC").timezone)} for row in rows]))
"""
    inputs = [{**row, "configured": row["zone"] if zone == "Pacific/Kiritimati" else zone} for row in records]
    result = subprocess.run([sys.executable, "-c", oracle], cwd=legacy,
                            env={**os.environ, "PYTHONPATH": str(legacy / "src"), "PYTHONNOUSERSITE": "1"},
                            input=json.dumps(inputs), capture_output=True, text=True, timeout=15)
    assert result.returncode == 0, result.stderr
    assert json.loads(result.stdout) == [{"file": row["file"], "zone": row["zone"]} for row in records]


@pytest.mark.parametrize("replacement", [False, True])
def test_recovery_listener_lost_is_fatal_without_removing_replacement(tmp_path, provider, replacement):
    import select

    url, seen = provider
    with tempfile.TemporaryDirectory(dir="/tmp") as sandbox:
        root = Path(sandbox)
        _seed(root, url)
        binding = root / "pal.sock"
        with subprocess.Popen(_command(_build() / "pal-native", root, entry="dialogue-resident-socket"),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=_environment()) as proc:
            try:
                assert select.select([proc.stdout], [], [], 20)[0]
                assert json.loads(proc.stdout.readline())["event"] == "ready"
                assert binding.is_socket()
                binding.unlink()
                if replacement:
                    binding.write_text("other owner")
                out, err = proc.communicate(timeout=12)
                assert proc.returncode == 1, (out, err)
                assert ("reason=recovery_binding" if replacement else "reason=recovery_path") in err
                assert "common_resident_close" in out and not seen
                if replacement:
                    assert binding.read_text() == "other owner"
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()


@pytest.mark.parametrize("mode", ["empty", "custom", "relocated", "collision", "schema", "write_refused",
                                  "invalid_enabled", "invalid_identity", "insert_rewrite", "other_write", "ignore"])
def test_common_configured_recovery_endpoint(tmp_path, provider, mode):
    import asyncio
    import sys
    from itertools import count
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.tty.session import SocketSession

    executable = _build() / "pal-native"
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    binding = str(root.resolve() / "pal.sock")
    expected_id = "custom-recovery" if mode in ("custom", "write_refused", "other_write", "ignore") else "socket_default"

    def add(connection, identity, kind, path, enabled=1, detached=None):
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
            (identity, kind, path, enabled, 256, "plain", 1, 0, 1, 1, 1,
             '{"private":"binding"}', '{"private":"policy"}', "created", "original", detached))

    with sqlite3.connect(db) as connection:
        add(connection, "extra-channel", "null", "private-discard")
        add(connection, "disabled-channel", "null", "private-disabled", 0)
        add(connection, "detached-channel", "null", "private-detached", 1, "detached")
        if mode in ("custom", "write_refused", "other_write", "ignore"):
            add(connection, expected_id, "socket", binding, 0, "detached")
        elif mode == "relocated":
            add(connection, expected_id, "socket", str(tmp_path / "old" / "pal.sock"), 0, "detached")
        elif mode == "collision":
            add(connection, expected_id, "null", "private-reserved-collision")
        if mode == "write_refused":
            connection.execute("CREATE TRIGGER refuse_recovery BEFORE UPDATE ON channel_endpoints WHEN OLD.endpoint_id='custom-recovery' BEGIN SELECT RAISE(ABORT,'private refusal'); END")
        if mode == "schema":
            connection.execute("DROP TABLE channel_endpoints")
        elif mode == "invalid_enabled":
            connection.execute("UPDATE channel_endpoints SET enabled=2 WHERE endpoint_id='extra-channel'")
        elif mode == "invalid_identity":
            add(connection, "", "null", "private-invalid-identity")
        elif mode == "insert_rewrite":
            connection.execute("CREATE TRIGGER rewrite_recovery AFTER INSERT ON channel_endpoints "
                               "WHEN NEW.endpoint_id='socket_default' BEGIN UPDATE channel_endpoints "
                               "SET binding_key='private-rewritten' WHERE endpoint_id=NEW.endpoint_id; END")
        elif mode == "other_write":
            connection.execute("CREATE TRIGGER extra_write AFTER UPDATE ON channel_endpoints "
                               "WHEN OLD.endpoint_id='custom-recovery' BEGIN UPDATE channel_endpoints "
                               "SET enabled=0 WHERE endpoint_id='extra-channel'; END")
        elif mode == "ignore":
            connection.execute("CREATE TRIGGER ignored_recovery BEFORE UPDATE ON channel_endpoints "
                               "WHEN OLD.endpoint_id='custom-recovery' BEGIN SELECT RAISE(IGNORE); END")

    def rows(path):
        with sqlite3.connect(path) as connection:
            connection.row_factory = sqlite3.Row
            if not connection.execute("SELECT 1 FROM sqlite_master WHERE name='channel_endpoints'").fetchone():
                return {}
            return {row["endpoint_id"]: dict(row) for row in connection.execute("SELECT * FROM channel_endpoints")}

    before = rows(db)
    accepted = mode in ("empty", "custom", "relocated")
    old_db = tmp_path / "old.sqlite3"
    if accepted:
        with sqlite3.connect(db) as source, sqlite3.connect(old_db) as destination:
            source.backup(destination)

    async def run():
        proc = await asyncio.create_subprocess_exec(*_command(executable, root, entry="dialogue-resident-socket"),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment())
        errors = asyncio.create_task(proc.stderr.read())
        session = None
        try:
            first = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            if not accepted:
                assert first["event"] == "error" and first["stage"] == "common_channel_configuration", first
                assert first["extent"] == 0 and first["cleanup"] == 0
                assert await asyncio.wait_for(proc.wait(), 30) == 1
                assert not (root / "pal.sock").exists() and not seen
                return
            assert first["event"] == "ready" and first["channel_endpoint"] == expected_id and first["unmounted_channels"] == 1, first
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            ids = count()
            session = SocketSession(reader, writer, read_socket_message, lambda: f"channel-owner-{next(ids)}")
            async def send(line):
                identity = await session.send(line)
                async def collect():
                    return [frame async for frame in session.stream_response(identity)]
                return await asyncio.wait_for(collect(), 30)
            assert (await send("private recovery socket question"))[-1]["type"] == "llm_done"
            assert (await send("/quit"))[-1]["type"] == "done"
            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
            assert await asyncio.wait_for(proc.wait(), 30) == 0
        finally:
            if session:
                await session.aclose()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            stderr = (await errors).decode(errors="replace")
            if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(stderr)
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                assert "ERROR SUMMARY: 0 errors" in stderr

    asyncio.run(run())
    after = rows(db)
    if not accepted:
        assert after == before
        return

    assert len(seen) == 1 and not (root / "pal.sock").exists()
    assert set(after) == set(before) | {expected_id}
    assert all(after[key] == value for key, value in before.items() if key != expected_id)
    selected = after[expected_id]
    assert selected["binding_key"] == binding and selected["channel_kind"] == "socket"
    assert selected["enabled"] == 1 and selected["detached_at"] is None
    assert selected["supports_typing"] == selected["supports_receipt_marker"] == 0
    assert selected["updated_at"] != "original" and selected["created_at"]
    if expected_id in before:
        assert selected["created_at"] == "created" and selected["max_message_chars"] == 256
        assert selected["supports_message_edit"] == 1 and selected["preferred_parse_mode"] == "plain"
    assert json.loads(selected["binding_metadata"]) == json.loads(selected["send_policy_blob"]) == {}

    # Independently invoke the original wizard/repository transaction on
    # a detached copy of the same fixture. No channel provider is launched.
    pinned = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not pinned:
        pytest.skip("pinned independent legacy recovery repository required")
    legacy = Path(pinned).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(legacy), "status", "--porcelain", "--", "src"], text=True).strip()
    oracle = """
from pathlib import Path
import sys
from peewee import SqliteDatabase
from pal.channel.models import ChannelEndpointModel
from pal.channel.repository import ChannelEndpointRepository
from pal.wizard.runtime import ensure_recovery_socket_channel
from pal.wizard import runtime
assert Path(runtime.__file__).resolve().is_relative_to(Path.cwd() / "src")
db = SqliteDatabase(sys.argv[1])
with db.bind_ctx([ChannelEndpointModel]):
    print(ensure_recovery_socket_channel(ChannelEndpointRepository(), Path(sys.argv[2])).endpoint_id)
db.close()
"""
    result = subprocess.run([sys.executable, "-c", oracle, str(old_db), str(root.resolve())],
        cwd=legacy, env={**os.environ, "PYTHONPATH": str(legacy / "src"), "PYTHONNOUSERSITE": "1"},
        capture_output=True, text=True, timeout=15)
    assert result.returncode == 0, result.stderr
    assert result.stdout.strip() == expected_id
    old_rows = rows(old_db)
    assert set(old_rows) == set(after)
    assert all(old_rows[key] == before[key] for key in before if key != expected_id)
    def comparable(value):
        value = dict(value)
        value.pop("updated_at")
        value.pop("created_at")
        for key in ("binding_metadata", "send_policy_blob"):
            value[key] = json.loads(value[key])
        return value
    assert comparable(old_rows[expected_id]) == comparable(selected)


def test_common_bundle_preserves_passive_execution_metadata(tmp_path, provider):
    """Old logical metadata survives actual encrypted restore without entering model wire."""
    import asyncio
    import sys
    from itertools import count
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.memory.persistence.journal import open_resident_journal
    from pal.tty.session import SocketSession

    pinned = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not pinned:
        pytest.skip("pinned independent legacy source required")
    legacy = Path(pinned).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(legacy), "status", "--porcelain", "--", "src"], text=True).strip()
    executable = _build() / "pal-native"
    root = tmp_path / "r"
    url, seen = provider
    _seed(root, url)

    async def run(question, sequence):
        proc = await asyncio.create_subprocess_exec(*_command(executable, root, entry="dialogue-resident-socket"),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment())
        errors = asyncio.create_task(proc.stderr.read())
        session = None
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["common_resident"] and ready["checkpoint"] == sequence, ready
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            ids = count()
            session = SocketSession(reader, writer, read_socket_message, lambda: f"clock-{next(ids)}")
            async def send(line):
                identity = await session.send(line)
                async def collect():
                    return [frame async for frame in session.stream_response(identity)]
                return await asyncio.wait_for(collect(), 30)
            assert (await send(question))[-1]["type"] == "llm_done"
            assert (await send("/quit"))[-1]["type"] == "done"
            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
            assert await asyncio.wait_for(proc.wait(), 30) == 0
        finally:
            if session:
                await session.aclose()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            stderr = (await errors).decode(errors="replace")
            if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(stderr)

    asyncio.run(run("first fixture question", 0))
    journal = open_resident_journal(root)
    previous = journal.read()
    assert previous["sequence"] == 3
    execution = previous["modules"]["execution"]["payload"]
    # Author the canonical historical metadata in the actual, separately pinned
    # Python owner. No fixture reads or mutations of those file keys are performed.
    script = """
import json, sys
from pal.execution.session_state import FileSnapshot, FileResultLease, InMemoryLogicalExecutionState
state = json.load(sys.stdin)
session = state['sessions']['pal:resident']
session['snapshots']['fixture:expires'] = FileSnapshot('fixture:expires', 'fixture-digest', 8, False, 1, 2).to_dict()
session['snapshots']['fixture:retained'] = FileSnapshot('fixture:retained', 'fixture-other', 0, True, 1, 6, 'mutation').to_dict()
session['file_results']['fixture-result'] = FileResultLease('fixture-result', 'fixture:expires', 'fixture-digest', 8,
    ((1, 3),), ((4, 5),), ('fixture-parent',), created_user_turn=1, line_fragments=((6, 1, 2, 4),)).to_dict()
owner = InMemoryLogicalExecutionState()
owner.install_prepared_state(owner.prepare_restore_state(state))
print(json.dumps(owner.snapshot_state()))
"""
    home = tmp_path / "home"
    home.mkdir()
    env = {"PATH": os.environ["PATH"], "HOME": str(home), "PYTHONPATH": str(legacy / "src"),
           "PYTHONNOUSERSITE": "1", "LANG": "C.UTF-8"}
    output = subprocess.run([sys.executable, "-c", script], cwd=legacy, env=env,
                            input=json.dumps(execution["logical_execution"]), capture_output=True, text=True, timeout=20)
    assert output.returncode == 0, output.stderr
    execution["logical_execution"] = json.loads(output.stdout)
    assert journal.save(previous)
    assert journal.sequence == 4
    journal.close()
    before = execution["logical_execution"]["sessions"]["pal:resident"]
    asyncio.run(run("second fixture question", 4))
    final = open_resident_journal(root, read_only=True).read()
    assert final["sequence"] == 7
    payload = final["modules"]["execution"]["payload"]
    after = payload["logical_execution"]["sessions"]["pal:resident"]
    assert after["current_user_turn"] == 2
    assert after["file_results"] == before["file_results"]
    assert after["snapshots"] == {"fixture:retained": before["snapshots"]["fixture:retained"]}
    assert payload["result_snapshots"] == {"refs": []}
    assert len(seen) == 2
    assert all("fixture-digest" not in json.dumps(body) and "fixture-result" not in json.dumps(body) for body in seen)


@pytest.mark.parametrize("record", [
    {"old-format": "private-owner-evidence"},
    ["private-owner-evidence"],
    [{"item_id": "private-owner-evidence", "item_kind": "message"}],
])
def test_bundle_legacy_provider_commit_record_is_not_model_input(tmp_path, provider, record):
    from pal.memory.persistence.journal import open_resident_journal
    executable = _build() / "pal-native"
    root = tmp_path / "r"
    url, seen = provider
    _seed(root, url)
    assert _run(executable, root, "first private question\n/quit\n")[1]["text"] == "answer 1"
    journal = open_resident_journal(root)
    previous = journal.read()
    assert previous["sequence"] == 1
    messages = previous["modules"]["memory"]["payload"]["l1_turns"][0]["messages"]
    assistant = next(message for message in messages if message["role"] == "assistant")
    message_id = assistant["message_id"]
    assistant["metadata"]["committed_items"] = record
    assert journal.save(previous)
    assert journal.sequence == 2
    journal.close()

    resumed = _run(executable, root, "second private question\n/quit\n")
    assert resumed[0]["restored"] and resumed[0]["checkpoint"] == 2
    assert resumed[1]["event"] == "reply" and resumed[1]["text"] == "answer 2"
    assert len(seen) == 2
    wire = json.dumps(seen[-1], ensure_ascii=False)
    assert "first private question" in wire and "answer 1" in wire
    assert "private-owner-evidence" not in wire and "committed_items" not in wire
    final = open_resident_journal(root, read_only=True).read()
    assert final["sequence"] == 3
    restored = next(message for turn in final["modules"]["memory"]["payload"]["l1_turns"]
                    for message in turn["messages"] if message["message_id"] == message_id)
    assert restored["metadata"]["committed_items"] == record


@pytest.mark.parametrize("version", range(1, 6))
@pytest.mark.parametrize("roster", [
    ("memory",), ("memory", "checklist"), ("memory", "execution"), ("memory", "checklist", "execution"),
])
def test_bundle_restores_readable_legacy_memory_versions(tmp_path, provider, version, roster):
    """A real authenticated predecessor migrates through the actual native entry."""
    import asyncio
    import sys
    from itertools import count
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.memory.persistence.journal import open_resident_journal
    from pal.tty.session import SocketSession

    pinned = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not pinned:
        pytest.skip("pinned independent legacy source required")
    legacy = Path(pinned).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(legacy), "status", "--porcelain", "--", "src"], text=True).strip()
    executable = _build() / "pal-native"
    root = tmp_path / "r"
    url, seen = provider
    _seed(root, url)
    assert _run(executable, root, "first legacy question\n/quit\n")[1]["checkpoint"] == 1
    journal = open_resident_journal(root)
    snapshot = journal.read()
    current_hash = snapshot["runtime_spec_hash"]

    # Historical writers 1f0fb360 (v1), cfa76c88 (v2), 3a7bbe94
    # (v3), c84871d4 (v4), 73ceabe3 (v5) emitted these field sets.
    payload = snapshot["modules"]["memory"]["payload"]
    payload.pop("role_recall_refs", None)
    payload.pop("background_handoff_ids", None)
    payload["l2_entries"] = [{"entry_id": "old-l2", "title": "Retired projection",
                             "source_ref": "fact:old", "payload": {"note": "retired private projection"}}]
    payload["l2_top_of_mind_refs"] = ["old-l2"]
    payload["l2_heat"] = {"old-l2": {"key": "old-l2", "heat_level": "HOT",
                                   "hot_ttl": 5, "ghost_ttl": 3, "renewal_count": 1}}
    if version == 1:
        payload.pop("context_epoch", None)
        payload.pop("compaction_receipts", None)
    else:
        payload["context_epoch"] = 2
    if version < 3:
        payload.pop("history_root", None)

    schemas = {"memory": str(version), "checklist": "1", "execution": "2"}
    schemas = {name: schemas[name] for name in roster}
    script = """
import json, sys
from types import SimpleNamespace
from pal.core.runtime_state import runtime_spec_hash
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import MemoryService
value = json.load(sys.stdin)
state_port = MemoryRuntimeStatePort(MemoryService())
assert value['schemas']['memory'] in state_port.readable_schema_versions
state_port.install_prepared_state(state_port.prepare_restore_state(value['payload']))
canonical = state_port.snapshot_state()
registry = SimpleNamespace(modules={name: SimpleNamespace(runtime_state_port=SimpleNamespace(
    module_id=name, schema_version=schema)) for name, schema in value['schemas'].items()})
print(json.dumps({'hash': runtime_spec_hash(registry, identity_parts={'host':'pal:resident'}),
    'original_fields': {key: canonical[key] for key in value['payload']},
    'epoch': canonical['context_epoch'], 'root': canonical['history_root']}))
"""
    home = tmp_path / "home"
    home.mkdir()
    env = {"PATH": os.environ["PATH"], "HOME": str(home), "PYTHONPATH": str(legacy / "src"),
           "PYTHONNOUSERSITE": "1", "LANG": "C.UTF-8"}
    result = subprocess.run([sys.executable, "-c", script], cwd=legacy, env=env,
                            input=json.dumps({"payload": payload, "schemas": schemas}),
                            capture_output=True, text=True, timeout=20)
    assert result.returncode == 0, result.stderr
    oracle = json.loads(result.stdout)
    old = {"schema_version": str(version), "payload": oracle["original_fields"]}
    snapshot["modules"] = {name: snapshot["modules"][name] for name in roster}
    snapshot["modules"]["memory"] = old
    snapshot["runtime_spec_hash"] = oracle["hash"]
    assert oracle["hash"] != current_hash
    assert journal.save(snapshot, rebase=True)
    assert journal.sequence == 2
    journal.close()
    before = open_resident_journal(root, read_only=True).read()

    cold = _run(executable, root, "/quit\n")
    assert cold[0]["restored"] and cold[0]["checkpoint"] == 2 and len(seen) == 1
    assert open_resident_journal(root, read_only=True).read() == before
    async def resume_common():
        proc = await asyncio.create_subprocess_exec(*_command(executable, root, entry="dialogue-resident-socket"),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment())
        errors = asyncio.create_task(proc.stderr.read())
        session = None
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["restored"] and ready["common_resident"] and ready["checkpoint"] == 2, ready
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            ids = count()
            session = SocketSession(reader, writer, read_socket_message, lambda: f"legacy-clock-{next(ids)}")
            async def send(line):
                identity = await session.send(line)
                async def collect():
                    return [frame async for frame in session.stream_response(identity)]
                return await asyncio.wait_for(collect(), 30)
            frames = await send("second legacy question")
            assert frames[-1]["type"] == "llm_done" and "".join(frame.get("text", "") for frame in frames) == "answer 2"
            assert (await send("/quit"))[-1]["type"] == "done"
            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
            assert await asyncio.wait_for(proc.wait(), 30) == 0
        finally:
            if session:
                await session.aclose()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            stderr = (await errors).decode(errors="replace")
            if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(stderr)

    asyncio.run(resume_common())
    assert len(seen) == 2
    wire = json.dumps(seen[-1])
    assert "first legacy question" in wire and "answer 1" in wire and "retired private projection" not in wire
    after = open_resident_journal(root, read_only=True).read()
    assert after["sequence"] == 5 and after["runtime_spec_hash"] == current_hash
    assert {name: module["schema_version"] for name, module in after["modules"].items()} == {"memory": "6", "checklist": "1", "execution": "2"}
    restored = after["modules"]["memory"]["payload"]
    assert restored["context_epoch"] == oracle["epoch"]
    assert not restored.get("l2_entries") and not restored.get("l2_top_of_mind_refs") and not restored.get("l2_heat")
    assert restored["l1_turns"][0]["turn_id"] == oracle["original_fields"]["l1_turns"][0]["turn_id"]
    assert restored["history_root"]["incarnation"]
    if version >= 3:
        assert restored["history_root"]["incarnation"] == oracle["root"]["incarnation"]
    assert _run(executable, root, "/quit\n")[0]["checkpoint"] == 5
    assert open_resident_journal(root, read_only=True).read() == after


@pytest.mark.parametrize("mode", ["relabeled_current", "relabeled_predecessor", "unknown_schema", "invalid_retired_projection"])
def test_bundle_refuses_noncanonical_legacy_memory_identity(tmp_path, provider, mode):
    from hashlib import sha256
    from pal.memory.persistence.journal import open_resident_journal

    root = tmp_path / "runtime"
    url, seen = provider
    executable = _build() / "pal-native"
    _seed(root, url)
    assert _run(executable, root, "private first turn\n/quit\n")[1]["checkpoint"] == 1
    journal = open_resident_journal(root)
    snapshot = journal.read()
    module = snapshot["modules"]["memory"]
    module["schema_version"] = "7" if mode == "unknown_schema" else "5"
    if mode.startswith("relabeled"):
        if mode == "relabeled_predecessor":
            snapshot["modules"].pop("execution")
            recorded = [("checklist", "1"), ("memory", "4")]
        else:
            recorded = None  # Head still advertises the actual current hash.
    else:
        recorded = sorted((name, value["schema_version"]) for name, value in snapshot["modules"].items())
        if mode == "invalid_retired_projection":
            module["payload"]["l2_top_of_mind_refs"] = ["missing-old-entry"]
    if recorded is not None:
        snapshot["runtime_spec_hash"] = sha256(json.dumps({"identity": {"host": "pal:resident"}, "modules": recorded},
                                                          sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    assert journal.save(snapshot, rebase=True)
    journal.close()
    before = open_resident_journal(root, read_only=True).read()
    refused = _run(executable, root, "must not reach provider\n/quit\n", expected=1)
    assert refused[0]["stage"] == "restore"
    assert refused[0]["fault"]["recovery_stage"] == ("memory_metadata" if mode == "invalid_retired_projection" else "manifest")
    assert len(seen) == 1 and open_resident_journal(root, read_only=True).read() == before


@pytest.mark.parametrize("fresh_native", [False, True])
def test_resident_bootstrap_library(tmp_path, provider, fresh_native):
    """Independent executable links the actual composition, not the old CLI consumer."""
    import select
    import socket

    from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync

    images = _build()
    executable = images / "native_resident_bootstrap_driver"
    assert executable.is_file(), "independent Resident Bootstrap driver is required"
    url, seen = provider
    root = tmp_path / "r"
    if fresh_native:
        from tests.isolated_demo.developer.test_native_storage_initialize import invoke as initialize
        from tests.isolated_demo.developer.test_native_endpoint_insert import declaration
        from tests.isolated_demo.developer.test_native_initial_selection import insert

        root.mkdir(mode=0o700)
        result = initialize(root)
        assert result.returncode == 0, result.stderr
        result = insert(root, {**declaration(), "base_url": url, "credential_ref": "PAL_SYNTHETIC_HOST_KEY"})
        assert result.returncode == 0, result.stderr
        with sqlite3.connect(root / "pal.sqlite3") as db:
            assert db.execute("SELECT count(*) FROM channel_endpoints").fetchone() == (0,)
    else:
        _seed(root, url)
    command = _command(executable, root, entry="dialogue-resident-socket")
    for iteration in range(2):
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                    bufsize=1, env=_environment())
        try:
            assert select.select([process.stdout], [], [], 30)[0]
            ready = json.loads(process.stdout.readline())
            assert ready["event"] == "ready" and ready["common_resident"], ready
            assert ready["restored"] == bool(iteration) and ready["checkpoint"] == iteration * 3
            maps = Path(f"/proc/{process.pid}/maps")
            if maps.is_file():
                assert "libpython" not in maps.read_text()
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
                peer.settimeout(30)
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
                            if reply["type"] in ("llm_done", "done", "error"):
                                return replies

                    status = send("status", "/status")
                    assert status[-1]["type"] == "done"
                    reply = send("question", f"independent composition question {iteration}")
                    assert reply[-1]["type"] == "llm_done" and reply[-1]["finish_reason"] == "stop"
                    assert "".join(frame.get("text", "") for frame in reply if frame["type"] == "text_delta") == f"answer {iteration + 1}"
                    assert send("quit", "/quit")[-1]["type"] == "done"
            assert select.select([process.stdout], [], [], 30)[0]
            closed = json.loads(process.stdout.readline())
            assert closed["event"] == "closed" and closed["common_resident"], closed
            assert closed["outbox_accepted"] == closed["delivered"]
            # Valgrind may emit more than a pipe buffer during process
            # teardown. Join while draining stderr instead of waiting for
            # an exit whose diagnostics cannot yet be written.
            _, errors = process.communicate(timeout=45)
            assert process.returncode == 0, errors
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                assert "ERROR SUMMARY: 0 errors" in errors
            assert not (root / "pal.sock").exists()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=10)
    assert len(seen) == 2 and all(not body.get("tools") for body in seen)
    assert "independent composition question 0" in json.dumps(seen[1])
    with sqlite3.connect(root / "pal.sqlite3") as db:
        assert db.execute("SELECT endpoint_id,channel_kind,enabled,detached_at FROM channel_endpoints").fetchall() == [
            ("socket_default", "socket", 1, None)
        ]


@pytest.mark.parametrize("mode", ["external-only", "mixed", "bad-route", "setup-refused", "bad-receipt", "lost-receipt", "queued-native"])
def test_common_resident_external_physical_provider(tmp_path, provider, mode):
    """The real common Native owner drives a distinct typed physical adapter."""
    executable = _build() / "native_resident_bootstrap_driver"
    assert executable.is_file()
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    mixed = mode in ("mixed", "setup-refused")
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        rows = [("fixture-external", "fixture_provider", "private-provider-binding")]
        if mode != "external-only":
            rows.append(("fixture-socket", "socket", str(root / "pal.sock")))
        if mixed:
            rows.append(("fixture-sink", "null", "/dev/null"))
        for identity, kind, binding in rows:
            connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                               (identity, kind, binding, 1, None, None, 0, 1, 0, 0, 0, '{}', '{}', "created", "original", None))
        before = connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall()
        for operation in ("INSERT", "UPDATE", "DELETE"):
            connection.execute(f"CREATE TRIGGER deny_external_{operation.lower()} BEFORE {operation} ON channel_endpoints "
                               "BEGIN SELECT RAISE(ABORT, 'configured adapter must not write the roster'); END")

    # The default executable has no external factory registration, so it
    # must refuse rather than implicitly activating a provider from config.
    denied = subprocess.run(_command(_build() / "pal-native", root, entry="dialogue-configured-socket"),
                            capture_output=True, text=True, env=_environment(), timeout=30)
    assert denied.returncode != 0 and json.loads(denied.stdout.splitlines()[0])["stage"] == "configured_channel"
    assert not seen

    entry = {"bad-route": "dialogue-external-invalid-route", "setup-refused": "dialogue-external-refused",
             "bad-receipt": "dialogue-external-invalid-receipt", "lost-receipt": "dialogue-external-lost-receipt",
             "queued-native": "dialogue-queued-fixture"}.get(mode, "dialogue-external-fixture")
    command = _command(executable, root, entry=entry)
    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
    if mode == "setup-refused":
        # A failed optional endpoint remains visible. The recovery socket and
        # passive endpoint stay mounted until an explicit shutdown request.
        import select
        import socket

        from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync

        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   text=True, env=_environment())
        try:
            assert select.select([process.stdout], [], [], 30)[0]
            ready = json.loads(process.stdout.readline())
            assert ready["event"] == "ready" and "fixture-socket" in ready["channel_endpoints"], ready
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
                peer.settimeout(10)
                peer.connect(str(root / "pal.sock"))
                with peer.makefile("rb") as stream:
                    for line in ("/status", "/quit"):
                        peer.sendall(pack_sidecar_message({
                            "type": "user_message", "request_id": line[1:], "text": line, "attachments": [],
                        }))
                        while True:
                            frame = read_sidecar_message_sync(stream)
                            assert frame["request_id"] == line[1:]
                            assert frame["type"] != "error", frame
                            if frame["type"] == "done":
                                break
            output, errors = process.communicate(timeout=30)
            assert process.returncode == 0, (output, errors)
            assert "channel endpoint=fixture-external startup refused" in errors, errors
            events = [json.loads(line) for line in output.splitlines()]
            assert events[-1]["event"] == "closed" and not any(e["event"] == "external_reply" for e in events)
            assert not seen and not (root / "pal.sock").exists()
            with sqlite3.connect(db) as connection:
                assert connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall() == before
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
        return
    for iteration in range(2 if mode in ("external-only", "mixed", "queued-native") else 1):
        result = subprocess.run(command, capture_output=True, text=True, env=_environment(), timeout=45)
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            print(result.stderr)
        messages = [json.loads(line) for line in result.stdout.splitlines()]
        assert not (root / "pal.sock").exists()
        config = root / "data" / "control" / "config.sock"
        assert not config.exists()
        with sqlite3.connect(db) as connection:
            assert connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall() == before
        if mode == "external-only":
            assert result.returncode != 0 and messages[0]["stage"] == "recovery_socket_required", messages
            assert not seen and not (root / "channel" / "last_user_route.json").exists()
            return
        if mode == "bad-route":
            assert result.returncode == 1, (messages, result.stderr)
            assert not seen and not (root / "channel" / "last_user_route.json").exists()
            assert not any(message["event"] == "external_reply" for message in messages)
            assert any(message.get("channel_closed") is False for message in messages), messages
            return
        if mode in ("bad-receipt", "lost-receipt"):
            assert result.returncode == 1 and len(seen) == 1, (messages, result.stderr)
            replies = [item for item in messages if item["event"] == "external_reply"]
            assert len(replies) == 1 and replies[0]["request"] == "fixture-private-0"
            assert any(item.get("channel_closed") is False and item.get("remaining_hubs") == 1 for item in messages), messages
            from pal.channel.user_route import load_user_route
            route = load_user_route(root / "channel" / "last_user_route.json")
            assert route.correlation_id == "fixture-private-0"
            return
        assert result.returncode == 0, (messages, result.stderr)
        ready, *replies, closed = messages
        assert ready["event"] == "ready" and ready["restored"] == bool(iteration)
        assert ready["channel_endpoints"] == (["fixture-socket", "fixture-sink", "fixture-external"] if mixed else ["fixture-socket", "fixture-external"])
        assert ready["checkpoint"] == iteration * 3
        # /status can overtake an active turn. Shutdown fences both replies.
        assert replies[-1]["request"] == "fixture-private-2"
        replies = sorted(replies, key=lambda item: item["request"])
        assert [item["request"] for item in replies] == ["fixture-private-0", "fixture-private-1", "fixture-private-2"]
        assert replies[0]["generation"] and not replies[0]["failed"]
        assert all(not item["generation"] and not item["failed"] for item in replies[1:])
        assert "Pal status" in replies[1]["text"] and "> **State**:" in replies[1]["text"]
        assert replies[2]["text"] == "Closing native dialogue."
        assert closed["event"] == "closed" and closed["outbox_accepted"] == closed["delivered"] == 3
        assert closed["route_writes"] == closed["route_committed"] == 1
        wire = json.dumps(seen[-1])
        assert "/status as ordinary user text" in wire and "external fixture question" in wire
        assert "private-fixture-peer" not in wire and "fixture-private-" not in wire
        assert "opaque_peer" not in wire and "control_scope_key" not in wire
        from pal.channel.user_route import load_user_route
        route = load_user_route(root / "channel" / "last_user_route.json")
        assert route.endpoint_id == "fixture-external" and route.channel_kind == "fixture_provider"
        assert route.correlation_id == "fixture-private-0"
        assert route.control_scope_key == ("fixture-external:fixture-actor" if mode == "queued-native" else "fixture:fixture-external:actor")
        assert route.reply_target == {"opaque_peer": "private-fixture-peer", "private_request": "fixture-private-0"}
    assert len(seen) == 2
