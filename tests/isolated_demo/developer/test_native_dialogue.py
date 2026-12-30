"""Actual independent ordinary-dialogue owner: typed receipts and durable closure."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sqlite3
import sys
import threading
import select
import time

import pytest

from tests.isolated_demo.developer.resident_preamble import REPOSITORY_WORK_GUIDANCE, CORE_SYSTEM_INSTRUCTIONS


def _interactive_dialogue(invocation, env, stderr_path):
    # The driver alternates commands and stdout frames. A second unread pipe
    # can fill with ABI diagnostics or Memcheck output before the next frame.
    with stderr_path.open("wb") as log:
        return subprocess.Popen(invocation, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=log, text=True, bufsize=1, env=env)


def create_channel_endpoint_schema(db):
    with sqlite3.connect(db) as connection:
        connection.executescript("""
            CREATE TABLE channel_endpoints(endpoint_id TEXT PRIMARY KEY,channel_kind TEXT NOT NULL,binding_key TEXT NOT NULL,
                enabled INTEGER NOT NULL,max_message_chars INTEGER,preferred_parse_mode TEXT,segment_by_default INTEGER NOT NULL,
                preserve_code_blocks INTEGER NOT NULL,supports_typing INTEGER NOT NULL,supports_receipt_marker INTEGER NOT NULL,
                supports_message_edit INTEGER NOT NULL,binding_metadata TEXT NOT NULL,send_policy_blob TEXT NOT NULL,
                created_at TEXT NOT NULL,updated_at TEXT NOT NULL,detached_at TEXT,
                UNIQUE(channel_kind,binding_key));
        """)


def create_identity_profile(db):
    with sqlite3.connect(db) as connection:
        connection.executescript("""
            CREATE TABLE pal_personas(persona_id TEXT PRIMARY KEY,display_name TEXT NOT NULL,language TEXT NOT NULL,
                vibe TEXT,tone TEXT,core_policy TEXT NOT NULL,created_at TEXT NOT NULL,updated_at TEXT NOT NULL);
            CREATE TABLE user_preferences(preference_id TEXT PRIMARY KEY,style_preference TEXT,timezone TEXT,
                preferences_blob TEXT NOT NULL,created_at TEXT NOT NULL,updated_at TEXT NOT NULL);
            INSERT INTO pal_personas VALUES('default','Original Pal','en','warm',NULL,'["Verify facts."]','initial','initial');
            INSERT INTO user_preferences VALUES('default','concise','UTC','{"favorite":"tea"}','initial','initial');
        """)


def update_identity_profile(db):
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE pal_personas SET display_name='Updated Pal',language='zh' WHERE persona_id='default'")
        connection.execute("UPDATE user_preferences SET style_preference='detailed' WHERE preference_id='default'")


def assert_native_control_panel(panel, *, common=False):
    assert panel["event"] == "control_panel"
    commands = panel["commands"]
    assert [item["name"] for item in commands] == [
        "btw", "control", "status", "interrupt", "model", "refresh_llm_endpoint", "log", "think", "cache_policy", "compact", "reset", "confirm", "quit",
    ] + (["memory_review"] if common else [])
    assert all(item["usage"].startswith("/" + item["name"]) and item["description"] for item in commands)
    assert next(item for item in commands if item["name"] == "reset")["usage"] == "/reset [all | confirm <request-id>]"


@pytest.mark.parametrize("mode", ["json", "stream", "failures", "storage-conflict", "opening-checkpoint", "opening-conflict", "opening-continue", "round-conflict", "admission-crash", "round-crash", "restore-conflict", "resident-effects", "controls", "isolated-text", "portal-text", "persisted", "cli", "cli-compact", "cli-profile", "cli-guidance-upgrade", "cli-declared-models", "cli-model-refresh", "cli-unselected", "cli-unselected-empty", "cli-unselected-socket", "cli-common-unselected", "cli-passive", "cli-passive-fresh", "cli-passive-upgrade", "cli-reset", "cli-mailbox", "cli-common-resident", "cli-common-configured", "cli-common-configured-side", "cli-common-configured-null", "cli-common-configured-null-disabled", "cli-common-compact-switch", "cli-common-compact-profile", "cli-common-reset", "cli-common-refresh", "cli-common-preview", "cli-common-side", "cli-socket", "cli-socket-timeout", "cli-socket-stream-timeout", "cli-socket-stream-failure", "cli-socket-interrupt", "cli-socket-side-interrupt", "cli-identity-config", "cli-common-config", "human-session", "cli-human-session", "owner-compact", "owner-compact-modules", "owner-personal-epoch", "human-host"])
def test_native_dialogue_owner(mode, tmp_path, monkeypatch):
    portal_text = mode == "portal-text"
    if portal_text:
        mode = "isolated-text"
    configured_sink = mode in ("cli-common-configured-null", "cli-common-configured-null-disabled")
    sink_disabled = mode == "cli-common-configured-null-disabled"
    configured_channel = configured_sink or mode in ("cli-common-configured", "cli-common-configured-side")
    if configured_channel:
        # Exercise the same real turn/control/restart scenario through the
        # non-mutating configured startup path.
        mode = "cli-common-side" if mode == "cli-common-configured-side" else "cli-common-resident"
    side_interrupt = mode == "cli-socket-side-interrupt"
    if side_interrupt:
        mode = "cli-socket-interrupt"
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model build not supplied")
    root = Path(root).resolve()
    stderr_path = tmp_path / "dialogue.stderr"
    driver = root / ("native_text_portal_driver" if portal_text else "native_dialogue_driver")
    if mode not in ("cli", "cli-compact", "cli-profile", "cli-guidance-upgrade", "cli-declared-models", "cli-model-refresh", "cli-unselected", "cli-unselected-empty", "cli-unselected-socket", "cli-common-unselected", "cli-passive", "cli-passive-fresh", "cli-passive-upgrade", "cli-reset", "cli-mailbox", "cli-common-resident", "cli-common-compact-switch", "cli-common-compact-profile", "cli-common-reset", "cli-common-refresh", "cli-common-preview", "cli-common-side", "cli-socket", "cli-socket-timeout", "cli-socket-stream-timeout", "cli-socket-stream-failure", "cli-socket-interrupt", "cli-identity-config", "cli-common-config", "cli-human-session") and not driver.exists():
        pytest.skip("independent dialogue owner not built")
    if (mode.startswith("cli-passive") or mode in ("cli-reset", "cli-common-reset")) and not driver.exists():
        pytest.skip("native passive module fixture not built")
    if mode == "resident-effects":
        capability = subprocess.run([str(driver), "--resident-effects-enabled"], capture_output=True, timeout=10)
        if capability.returncode == 77:
            pytest.skip("common Resident owner disabled in this build")
        assert capability.returncode == 0, capability.stderr
    seen = []
    bindings = []
    authorizations = []
    mailbox_entered = threading.Event()
    mailbox_release = threading.Event()
    socket_disconnected_entered = threading.Event()
    socket_disconnected_release = threading.Event()
    socket_preview_sent = threading.Event()
    socket_preview_release = threading.Event()
    side_release = {n: threading.Event() for n in range(1, 7)}

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            bindings.append(self.headers.get("X-Fixture-Binding"))
            authorizations.append(self.headers.get("Authorization"))
            number = len(seen)
            if mode in ("cli-mailbox", "cli-socket", "cli-common-resident") and number == 1:
                mailbox_entered.set()
                assert mailbox_release.wait(10), "fixture failed to release the first model request"
            status = 200
            answer = ("private first answer" if number == 1 else "private second answer")
            if mode == "cli-common-resident":
                answer = {1: "discarded cancellation", 2: "private first answer", 3: "", 4: "private fourth answer", 5: "private restarted answer", 6: "private diagnostic refusal answer"}[number]
            if mode in ("cli-common-compact-switch", "cli-common-compact-profile"):
                persisted = mode == "cli-common-compact-profile"
                portable_number = 8 if persisted else 2
                if number == portable_number:
                    mailbox_entered.set()
                    assert mailbox_release.wait(10), "fixture failed to release the portable checkpoint"
                if number == portable_number or persisted and number == 4:
                    answer = json.dumps({
                        "schema": "pal.compaction.continuity.v1", "kind": "pal",
                        "summary": {"summary": "Private portable switch summary." if number == portable_number else "Private explicit compact summary."},
                        "continuity": {"constraints": [], "state": ["Prior question answered"],
                                       "decisions": [], "references": []}, "retained_result_refs": [],
                    })
                else:
                    answer = {1: "before compact handoff", portable_number + 1: "after compact handoff",
                              **({2: "invalid continuity checkpoint", 3: "after refused compact", 5: "after explicit compact",
                                  6: "invalid handoff checkpoint", 7: "after refused handoff"} if persisted else {})}[number]
            if mode == "cli-common-side":
                answer = {1: "main first answer", 2: "parallel side answer", 3: "main second answer",
                          4: "cancelled side answer", 5: "fault side preview", 6: "idle side discarded", 7: "after side shutdown"}[number]
            if mode == "cli-common-preview":
                answer = {1: "first canonical answer", 2: "failed preview only", 3: "interrupted preview only discarded suffix",
                          4: "recovered answer " + "x" * 70000}[number]
            if mode == "failures":
                answer = {3: "cancelled answer", 4: "discarded staged answer", 5: "private first answer", 6: "private second answer"}.get(number, "")
            if mode in ("human-session", "cli-human-session"):
                answer = "/think high"
            if mode in ("cli-reset", "cli-common-reset"):
                answer = {1: "/reset", 2: "private second answer", 3: "private third answer"}[number]
            if mode in ("cli-socket-timeout", "cli-socket-stream-timeout"):
                answer = "x" * (512 * 1024)
            if mode == "cli-socket-stream-failure":
                answer = "partial preview" if number == 1 else "recovered answer"
            if mode == "cli-socket":
                if number == 4:
                    socket_disconnected_entered.set()
                    assert socket_disconnected_release.wait(10)
                answer = {1: "/reset", 2: "private second answer", 3: "private third answer",
                          4: "durable undeliverable reply", 5: "x" * (512 * 1024)}[number]
            if mode == "isolated-text":
                answer = {1: "private first answer", 2: "merge answer", 3: "truncated", 4: "review answer",
                          5: "private second answer", 6: "private third answer", 7: "private plugin result",
                          8: "partial plugin result", 9: "", 10: "private plugin result"}[number]
            if mode == "controls":
                answer = {1: "private first answer", 2: "private second answer", 3: "private third answer"}[number]
            if mode == "cli-compact":
                answer = {1: "private first answer", 2: "not valid compact JSON", 3: json.dumps({
                    "schema": "pal.compaction.continuity.v1", "kind": "pal",
                    "summary": {"summary": "Private fixture dialogue was summarized."},
                    "continuity": {"constraints": [], "state": ["One ordinary question answered"],
                                   "decisions": [], "references": []}, "retained_result_refs": [],
                }), 4: "private second answer", 5: json.dumps({
                    "schema": "pal.compaction.continuity.v1", "kind": "pal",
                    "summary": {"summary": "Both fixture questions were summarized."},
                    "continuity": {"constraints": [], "state": ["Two ordinary questions answered"],
                                   "decisions": [], "references": []}, "retained_result_refs": [],
                }), 6: "private third answer"}[number]
            if mode in ("cli-model-refresh", "cli-common-refresh"):
                answer = {1: "/model refresh", 2: "private second answer", 3: "private third answer"}[number]
            if mode == "cli-guidance-upgrade":
                answer = {1: "private first answer", 2: "private second answer", 3: json.dumps({
                    "schema": "pal.compaction.continuity.v1", "kind": "pal",
                    "summary": {"summary": "Private upgraded dialogue."},
                    "continuity": {"constraints": [], "state": ["Two exchanges"], "decisions": [], "references": []},
                    "retained_result_refs": []}), 4: "private third answer"}[number]
            if mode in ("cli-identity-config", "cli-common-config"):
                if mode == "cli-common-config" and number == 3:
                    mailbox_entered.set()
                    assert mailbox_release.wait(30), "fixture did not release the compact request"
                answer = {1: "private first answer", 2: "private second answer", 3: json.dumps({
                    "schema": "pal.compaction.continuity.v1", "kind": "pal",
                    "summary": {"summary": "Private identity fixture."},
                    "continuity": {"constraints": [], "state": ["Two exchanges"], "decisions": [], "references": []},
                    "retained_result_refs": []}), 4: "private third answer"}[number]
            if mode == "cli-profile":
                answer = {1: "private first answer", 2: "not valid compact JSON", 3: "private second answer",
                          4: json.dumps({"schema": "pal.compaction.continuity.v1", "kind": "pal",
                              "summary": {"summary": "Portable profile history."},
                              "continuity": {"constraints": [], "state": ["Two questions answered"],
                                             "decisions": [], "references": []}, "retained_result_refs": []}),
                          5: "private third answer", 6: "private fourth answer"}[number]
                if number == 1:
                    update_identity_profile(db)
                if number == 6:
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE pal_personas SET core_policy='invalid'")
            if mode == "owner-personal-epoch":
                answer = {1: "private first answer", 2: json.dumps({
                    "schema": "pal.compaction.continuity.v1", "kind": "pal",
                    "summary": {"summary": "Fixture conversation."},
                    "continuity": {"constraints": [], "state": [], "decisions": [], "references": []},
                    "retained_result_refs": [],
                    "personal_semantics_update": {
                        "text": "Works at Example Labs.", "source_excerpt": "I work at Example Labs.",
                    },
                }), 3: "private second answer"}[number]
            if mode in ("owner-compact", "owner-compact-modules", "cli-passive", "cli-passive-fresh", "cli-passive-upgrade"):
                answer = {1: "private first answer", 2: json.dumps({
                    "schema": "pal.compaction.continuity.v1", "kind": "pal",
                    "summary": {"summary": "Private fixture dialogue was summarized."},
                    "continuity": {"constraints": [], "state": ["One ordinary question answered"],
                                   "decisions": [], "references": []}, "retained_result_refs": [],
                }), 3: "private second answer"}[number]
            if mode == "persisted":
                answer = {1: "private first answer", 2: "private second answer", 3: json.dumps({
                    "schema": "pal.compaction.continuity.v1", "kind": "pal",
                    "summary": {"summary": "Private fixture dialogue was summarized."},
                    "continuity": {"constraints": [], "state": ["Two ordinary questions answered"],
                                   "decisions": [], "references": []},
                }), 4: "private third answer"}[number]
            stream = mode == "stream" or ((mode.startswith("cli-common") or mode in ("cli-socket", "cli-socket-stream-timeout", "cli-socket-stream-failure", "cli-socket-interrupt", "cli-identity-config", "cli-common-config")) and body.get("stream"))
            preview_split = 0
            if ((mode == "failures" and number == 1) or (mode == "isolated-text" and number == 9)
                    or (mode in ("cli", "resident-effects", "cli-common-resident") and number == 3)):
                status = 429
                data = json.dumps({"error": {"code": "fixture_limit", "message": "fixture refusal"}}).encode()
            elif mode == "failures" and number == 2:
                # An unsolicited, inert call is not an operation. The
                # ordinary dialogue owner has no execution/tool surface.
                data = json.dumps({"id": "provider-2", "model": "offline", "choices": [{
                    "index": 0, "message": {"role": "assistant", "content": None, "tool_calls": [{
                        "id": "fixture", "type": "function", "function": {"name": "fixture_noop", "arguments": "{}"}}]},
                    "finish_reason": "tool_calls"}]}).encode()
            elif stream:
                chunks = [answer[i:i + 32 * 1024] for i in range(0, len(answer), 32 * 1024)]
                if mode == "cli-common-side":
                    chunks = [answer[:5], answer[5:]]
                if mode == "cli-common-preview":
                    chunks = {1: ["first ", "canonical answer"], 2: ["failed preview only"],
                              3: ["interrupted preview only", " discarded suffix"], 4: [answer]}[number]
                if mode == "cli-socket" and number == 1:
                    chunks = ["/", "reset"]
                if mode == "cli-socket-interrupt" and number == 1:
                    chunks = ["partial preview", " cancelled suffix"]
                frames = [{"id": f"provider-{number}", "model": body["model"], "choices": [
                    {"index": 0, "delta": {"role": "assistant", "content": None}}]}]
                frames.extend({"choices": [{"index": 0, "delta": {"content": chunk}}]} for chunk in chunks)
                frames.extend([{"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
                               {"choices": [], "usage": {"prompt_tokens": 20, "completion_tokens": 4}}])
                encoded = [f"data: {json.dumps(frame)}\n\n".encode() for frame in frames]
                if (mode in ("cli-socket", "cli-socket-stream-failure", "cli-socket-interrupt", "cli-identity-config", "cli-common-config") and number == 1) or (mode == "cli-common-preview" and number <= 3) or (mode == "cli-common-side" and number <= 6):
                    # Physically hold back the provider terminal until the
                    # local TTY has observed the actual first preview.
                    preview_split = len(encoded[0]) + len(encoded[1])
                if (mode == "cli-socket-stream-failure" and number == 1) or (mode == "cli-common-preview" and number == 2) or (mode == "cli-common-side" and number == 5):
                    data = b"".join(encoded[:2]) + b"data: not valid json\n\n"
                else:
                    data = b"".join(encoded) + b"data: [DONE]\n\n"
            else:
                data = json.dumps({"id": f"provider-{number}", "model": body["model"], "choices": [
                    {"index": 0, "message": {"role": "assistant", "content": answer},
                     "finish_reason": "length" if mode == "isolated-text" and number in (3, 8) else "stop"}],
                    "usage": {"prompt_tokens": 20, "completion_tokens": 4}}).encode()
            self.send_response(status)
            self.send_header("Content-Type", "text/event-stream" if stream else "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            if preview_split:
                self.wfile.write(data[:preview_split])
                self.wfile.flush()
                socket_preview_sent.set()
                release = side_release[number] if mode == "cli-common-side" else socket_preview_release
                assert release.wait(15), "TTY never observed the first native preview"
                self.wfile.write(data[preview_split:])
            else:
                self.wfile.write(data)

        def log_message(self, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        command = [str(driver), str(root / "pal_model_openai_completion.so"),
                   f"http://127.0.0.1:{server.server_port}/v1", mode]
        if mode in ("persisted", "cli", "cli-compact", "cli-profile", "cli-guidance-upgrade", "cli-declared-models", "cli-model-refresh", "cli-unselected", "cli-unselected-empty", "cli-unselected-socket", "cli-common-unselected", "cli-passive", "cli-passive-fresh", "cli-passive-upgrade", "cli-reset", "cli-mailbox", "cli-common-resident", "cli-common-compact-switch", "cli-common-compact-profile", "cli-common-reset", "cli-common-refresh", "cli-common-preview", "cli-common-side", "cli-socket", "cli-socket-timeout", "cli-socket-stream-timeout", "cli-socket-stream-failure", "cli-socket-interrupt", "cli-identity-config", "cli-common-config", "cli-human-session", "owner-compact", "owner-compact-modules", "owner-personal-epoch", "human-host"):
            db = tmp_path / ("pal.sqlite3" if mode in ("cli", "cli-compact", "cli-profile", "cli-guidance-upgrade", "cli-declared-models", "cli-model-refresh", "cli-unselected", "cli-unselected-empty", "cli-unselected-socket", "cli-common-unselected", "cli-passive", "cli-passive-fresh", "cli-passive-upgrade", "cli-reset", "cli-mailbox", "cli-common-resident", "cli-common-compact-switch", "cli-common-compact-profile", "cli-common-reset", "cli-common-refresh", "cli-common-preview", "cli-common-side", "cli-socket", "cli-socket-timeout", "cli-socket-stream-timeout", "cli-socket-stream-failure", "cli-socket-interrupt", "cli-identity-config", "cli-common-config", "cli-human-session", "human-host") else "fixture.sqlite")
            # Private schema identical to the typed endpoint row and settings
            # storage contracts. No credential material is persisted.
            with sqlite3.connect(db) as connection:
                connection.executescript("""
                    CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);
                    INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','fixture-offline','initial');
                    INSERT INTO pal_runtime_settings VALUES('think_level:fixture-offline','off','initial');
                    CREATE TABLE llm_endpoints(
                        endpoint_id TEXT PRIMARY KEY,provider TEXT,model_id TEXT,display_name TEXT,wire_shape TEXT,transport TEXT,
                        base_url TEXT,auth_kind TEXT,credential_ref TEXT,context_window INTEGER,max_output_tokens INTEGER,
                        thinking_levels_blob TEXT,default_thinking_level TEXT,supports_tools INTEGER,supports_streaming INTEGER,
                        supports_vision INTEGER,input_modalities_blob TEXT,output_modalities_blob TEXT,priority INTEGER,enabled INTEGER,
                        capabilities_blob TEXT,notes TEXT);
                """)
                connection.execute("INSERT INTO llm_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                    ("fixture-offline","fixture","offline",None,"openai_completion","http",
                     f"http://127.0.0.1:{server.server_port}/v1","api_key_ref","PAL_SYNTHETIC_HOST_KEY",4096,64,
                     '["off","low","high"]',"off",0,1,0,'["text"]','["text"]',0,1,'{}',None))
                connection.execute("INSERT INTO llm_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                    ("mirror-offline","mirror","offline",None,"openai_completion","http",
                     f"http://127.0.0.1:{server.server_port}/v1","api_key_ref","PAL_SYNTHETIC_HOST_KEY",4096,64,
                     '["off","low","high"]',"off",0,1,0,'["text"]','["text"]',1,1,'{}',None))
            if mode in ("cli-common-compact-switch", "cli-common-compact-profile"):
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE llm_endpoints SET base_url=? WHERE endpoint_id='mirror-offline'",
                                       (f"http://127.0.0.1:{server.server_port}/mirror/v1",))
            if mode in ("cli-unselected", "cli-unselected-empty", "cli-unselected-socket", "cli-common-unselected"):
                with sqlite3.connect(db) as connection:
                    connection.execute("DELETE FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'")
                    if mode == "cli-unselected-empty":
                        connection.execute("UPDATE llm_endpoints SET enabled=0")
                    if mode == "cli-common-unselected":
                        connection.execute("UPDATE llm_endpoints SET supports_streaming=0")
            if mode == "cli-socket-timeout":
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE llm_endpoints SET supports_streaming=0")
            command.append(str(db))
        if mode in ("cli", "cli-compact", "cli-profile", "cli-guidance-upgrade", "cli-declared-models", "cli-model-refresh", "cli-unselected", "cli-unselected-empty", "cli-unselected-socket", "cli-common-unselected", "cli-passive", "cli-passive-fresh", "cli-passive-upgrade", "cli-reset", "cli-mailbox", "cli-common-resident", "cli-common-compact-switch", "cli-common-compact-profile", "cli-common-reset", "cli-common-refresh", "cli-common-preview", "cli-common-side", "cli-socket", "cli-socket-timeout", "cli-socket-stream-timeout", "cli-socket-stream-failure", "cli-socket-interrupt", "cli-identity-config", "cli-common-config", "cli-human-session", "human-host"):
            if mode.startswith("cli-common-"):
                create_channel_endpoint_schema(db)
            cli = Path(os.environ.get("PAL_NATIVE_DIALOGUE_CLI", str(root / "pal-native")))
            if not cli.exists() or "--deployment" not in subprocess.check_output([cli, "--help"], text=True):
                pytest.skip("independent dialogue executable not built")
            def artifact(name):
                return {"identity": name, "path": str(root / f"pal_model_{name}.so"), "revision": "fixture-v1"}
            manifest = tmp_path / "deployment.json"
            spec = {"schema": "pal.native.dialogue.v1", "system": "native fixed prompt",
                    "shapes": [artifact("openai_completion")], "assemblies": [artifact("default_assembly")],
                    "strategies": [artifact("common_strategies")],
                    "selections": [{"endpoint": endpoint, "assembly": "default_assembly",
                                    "strategy": "common_strategies", "ca": "", "direct": True}
                                   for endpoint in ("fixture-offline", "mirror-offline")]}
            if mode in ("cli-profile", "cli-common-compact-profile", "cli-common-reset", "cli-common-refresh", "cli-guidance-upgrade", "cli-declared-models", "cli-model-refresh", "cli-reset", "cli-identity-config", "cli-common-config") or mode.startswith("cli-passive"):
                create_identity_profile(db)
                if mode == "cli-common-compact-profile":
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE user_preferences SET timezone='Pacific/Kiritimati'")
                spec["schema"] = "pal.native.dialogue.v2"
                del spec["system"]
            if mode.startswith("cli-passive") or mode in ("cli-reset", "cli-common-reset"):
                spec["schema"] = "pal.native.dialogue.v3"
                spec["modules"] = ["memory", "checklist"]
            manifest.write_text(json.dumps(spec))
            configuration = tmp_path / "config.toml"
            configuration.write_text("[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n[llm]\nrequest_timeout_seconds=3\n")
            command = [str(cli), "dialogue", "--runtime-root", str(tmp_path), "--deployment", str(manifest)]
            def invoke(text, expected=0):
                invocation = command
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    invocation = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
                result = subprocess.run(invocation, input=text, capture_output=True, text=True, timeout=60,
                                        env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python",
                                             "PYTHONPATH": "/pal-fixture-no-python",
                                             "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key"})
                assert result.returncode == expected, (result.stdout, result.stderr)
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    print(result.stderr)
                return [json.loads(line) for line in result.stdout.splitlines()]
            if mode == "human-host":
                invocation = [str(driver), "human-host", str(tmp_path), str(manifest)]
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    invocation = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *invocation]
                result = subprocess.run(invocation, capture_output=True, text=True, timeout=60,
                                        env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python",
                                             "PYTHONPATH": "/pal-fixture-no-python",
                                             "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key"})
                assert result.returncode == 0, (result.stdout, result.stderr)
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    print(result.stderr)
                assert len(seen) == 2 and all(not body.get("tools") for _, body in seen)
                assert "first question" in str(seen[1][1]) and "second question" in str(seen[1][1])
                return
            if mode in ("cli-unselected", "cli-unselected-empty"):
                env = {**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python",
                       "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key"}
                invocation = command
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    invocation = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]

                def current():
                    with sqlite3.connect(db) as connection:
                        row = connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone()
                        return row[0] if row else None

                def launch():
                    return _interactive_dialogue(invocation, env, stderr_path)

                process = launch()
                def receive(kind):
                    assert select.select([process.stdout], [], [], 30)[0], (kind, stderr_path.read_text(errors="replace")[-4000:])
                    line = process.stdout.readline()
                    assert line, (kind, process.poll(), stderr_path.read_text(errors="replace") if process.poll() is not None else "")
                    event = json.loads(line)
                    assert event["event"] == kind, event
                    return event
                def send(line, kind):
                    process.stdin.write(line + "\n")
                    process.stdin.flush()
                    return receive(kind)
                def finish(expected):
                    process.stdin.close()
                    assert process.wait(timeout=30) == expected, stderr_path.read_text(errors="replace")
                    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                        print(stderr_path.read_text(errors="replace"))
                try:
                    ready = receive("ready")
                    assert ready["endpoint"] == "" and ready["effort"] == "" and ready["checkpoint"] == 0
                    assert current() is None
                    status = send("/status", "status")
                    assert status["endpoint"] is None and status["effort"] is None and status["active_turns"] == 0
                    refused = send("not admitted without a model", "refused")
                    assert refused["reason"] == "no_active_model" and "/model" in refused["message"]
                    assert send("/think", "refused")["reason"] == "no_active_model"
                    assert send("/think high", "refused")["reason"] == "effort"
                    send("/compact", "compact_refused")
                    catalogue = send("/model", "models")
                    assert catalogue["selected"] == ""
                    if mode == "cli-unselected-empty":
                        assert catalogue["entries"] == []
                        with sqlite3.connect(db) as connection:
                            connection.execute("UPDATE llm_endpoints SET enabled=1")
                    else:
                        assert len(catalogue["entries"]) == 2
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE llm_endpoints SET thinking_levels_blob='[\"invalid\"]' WHERE endpoint_id='fixture-offline'")
                    refused_refresh = send("/model refresh", "model_refresh_failed")
                    assert refused_refresh["ready"] and not refused_refresh["published"] and refused_refresh["generation"] == 1
                    assert current() is None and not seen
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE llm_endpoints SET thinking_levels_blob=? WHERE endpoint_id='fixture-offline'",
                                           ('["off","low","high"]',))
                    refreshed = send("/refresh_llm_endpoint", "model_refreshed")
                    assert refreshed["generation"] == 2 and refreshed["ready"] and refreshed["endpoint"] == ""
                    catalogue = send("/model", "models")
                    assert catalogue["selected"] == "" and len(catalogue["entries"]) == 2
                    assert current() is None and not seen
                    advice = send("/model fixture-offline off", "advice")
                    assert advice["confirmable"] and not advice["compact_required"]
                    assert current() is None and not seen
                    selected = send("/confirm", "selected")
                    assert selected["endpoint"] == "fixture-offline" and current() == "fixture-offline"
                    assert not seen
                    assert send("first question", "reply")["checkpoint"] == 1
                    send("/quit", "closed")
                    finish(0)
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait(timeout=10)
                assert len(seen) == 1 and "not admitted" not in json.dumps(seen)
                with sqlite3.connect(db) as connection:
                    connection.execute("DELETE FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'")
                resumed = invoke("/model fixture-offline off\n/confirm\nsecond question\n/quit\n")
                assert [event["event"] for event in resumed] == ["ready", "advice", "selected", "reply", "closed"]
                assert resumed[0]["restored"] and resumed[0]["endpoint"] == "" and resumed[0]["checkpoint"] == 1
                assert resumed[1]["confirmable"] and resumed[3]["checkpoint"] == 2
                assert len(seen) == 2 and "first question" in json.dumps(seen[-1][1]) and "second question" in json.dumps(seen[-1][1])
                # Reopen a warm journal after the user explicitly cleared
                # the setting. A different persisted value cannot be silently
                # adopted by refresh, including when the old selection is absent.
                with sqlite3.connect(db) as connection:
                    connection.execute("DELETE FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'")
                process = launch()
                try:
                    ready = receive("ready")
                    assert ready["restored"] and ready["checkpoint"] == 2 and ready["endpoint"] == ""
                    assert send("another refused question", "refused")["reason"] == "no_active_model"
                    with sqlite3.connect(db) as connection:
                        connection.execute("INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','mirror-offline','external')")
                    failed = send("/model refresh", "model_refresh_failed")
                    assert failed["code"] == 3 and not failed["published"] and not failed["ready"] and failed["generation"] == 1
                    finish(1)
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait(timeout=10)
                assert current() == "mirror-offline" and len(seen) == 2
                return
            if mode == "cli-human-session":
                log_events = invoke("/log\n/log start\n/LOG@Pal END\n/log invalid\n/quit\n")
                assert [event["event"] for event in log_events] == ["ready", "log_state", "log_state", "log_state", "refused", "closed"]
                assert [event["enabled"] for event in log_events[1:4]] == [False, True, False]
                assert not seen
                panel = invoke("/model mirror-offline low\n/CONTROL@Pal\n/confirm\n/control unexpected\n/status\n/model\n/model mirror-offline\n/model non-existing-endpoint\n/quit\n")
                assert [item["event"] for item in panel] == ["ready", "advice", "control_panel", "refused", "refused", "status", "models", "effort_view", "refused", "closed"], panel
                assert_native_control_panel(panel[2], common=mode.startswith("cli-common"))
                assert panel[3]["reason"] == "no_confirmation" and panel[4]["reason"] == "unknown_command"
                assert panel[5]["endpoint"] == "fixture-offline" and panel[5]["effort"] == "off"
                assert panel[5]["usage"]["total"]["request_count"] == 0 and not seen
                assert panel[6]["selected"] == "fixture-offline"
                assert panel[7]["entries"][0]["endpoint"] == "mirror-offline"
                assert panel[8]["reason"] == "unknown_endpoint"
                events = invoke("/MODEL@Pal mirror-offline low\n/confirm\n/confirm\n/model fixture-offline high\nfirst question\n/confirm\n/think\n/think nonexistent\n/quit extra\n/status\n/quit\n")
                assert [event["event"] for event in events] == ["ready", "advice", "selected", "refused", "advice", "reply", "refused", "effort_view", "refused", "refused", "status", "closed"], events
                assert events[2]["endpoint"] == "mirror-offline" and events[2]["effort"] == "low"
                assert events[3]["reason"] == events[6]["reason"] == "no_confirmation"
                assert events[5] == {"event": "reply", "text": "/think high", "checkpoint": 1}
                assert events[7]["entries"][0]["level"] == "low"
                assert events[8]["reason"] == "effort" and events[9]["reason"] == "unknown_command"
                assert events[10]["event"] == "status" and events[10]["activity"] == "idle"
                assert events[10]["endpoint"] == "mirror-offline" and events[10]["effort"] == "low"
                assert events[10]["queued_messages"] is None
                usage = events[10]["usage"]
                assert usage["scope"] == "joined_human_model_submissions" and usage["total"]["successful_request_count"] == 1
                assert len(seen) == 1 and not seen[0][1].get("tools")
                assert "/control" not in json.dumps(seen[0][1]).lower()
                assert "control_panel" not in json.dumps(seen[0][1])
                with sqlite3.connect(db) as connection:
                    assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("mirror-offline",)
                    assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='think_level:mirror-offline'").fetchone() == ("low",)
                return
            if mode in ("cli-common-resident", "cli-common-compact-switch", "cli-common-compact-profile", "cli-common-reset", "cli-common-refresh", "cli-common-preview", "cli-common-side", "cli-socket", "cli-socket-timeout", "cli-socket-stream-timeout", "cli-socket-stream-failure", "cli-socket-interrupt", "cli-identity-config", "cli-common-config", "cli-unselected-socket", "cli-common-unselected"):
                import asyncio
                from itertools import count
                import signal
                from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message
                from pal.tty.session import SocketSession

                if mode in ("cli-identity-config", "cli-common-config"):
                    from tests.isolated_demo.developer.test_native_l3_inventory import seed as seed_memory, snapshot as memory_snapshot
                    memory_storage, memory_generation = seed_memory(tmp_path)
                    from pal.memory.swap_store import SwapJob, SwapStore
                    from pal.memory.swap_state import SwapPhase
                    swap_store = SwapStore(memory_storage)
                    pending_job = SwapJob("swap_fixture_pending", "sqlite_vec_l3", "fixture-target", memory_generation,
                        report={"exact": 2**63 + 7, "note": "私有任务"}, paused=True)
                    committed_job = SwapJob("swap_fixture_committed", "fixture-source", "sqlite_vec_l3", "previous-generation",
                        candidate_generation=memory_generation, phase=SwapPhase.INDEXING, error="fixture index failure")
                    wide_job = SwapJob("swap_fixture_wide", "sqlite_vec_l3", "fixture-target", memory_generation,
                        report={"wide": 2**100})
                    corrupt_job = SwapJob("swap_fixture_corrupt", "sqlite_vec_l3", "fixture-target", memory_generation)
                    cancel_job = SwapJob("swap_fixture_cancel", "sqlite_vec_l3", "fixture-target", memory_generation,
                        report={"exact": 2**63 + 7}, phase=SwapPhase.COPYING)
                    terminal_job = SwapJob("swap_fixture_terminal", "fixture-source", "sqlite_vec_l3", "previous-generation",
                        candidate_generation=memory_generation, phase=SwapPhase.COMPLETE, indexes_ready=True)
                    dreaming_job = SwapJob("swap_fixture_dreaming", "sqlite_vec_l3", "fixture-target", memory_generation,
                        dreaming_run_id="external-owner")
                    for job in (pending_job, committed_job, wide_job, corrupt_job, cancel_job, terminal_job, dreaming_job):
                        swap_store.save(job)
                    with sqlite3.connect(memory_storage.catalog_path) as connection:
                        connection.execute("UPDATE memory_swap_jobs SET phase='complete' WHERE job_id=?", (corrupt_job.job_id,))
                        swap_before = connection.execute("SELECT * FROM memory_swap_jobs ORDER BY job_id").fetchall()
                    from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
                    swap_oracle = _legacy(tmp_path, """
import json,sys
from pathlib import Path
from types import SimpleNamespace
from pal.memory.storage import MemoryStorage
from pal.memory.swap import MemorySwapManager
storage = MemoryStorage(Path(sys.argv[1]))
provider = SimpleNamespace(generation_port=SimpleNamespace(storage=storage))
manager = MemorySwapManager(SimpleNamespace(providers=SimpleNamespace(plugins={'sqlite_vec_l3':provider})), None)
print(json.dumps([manager.status(job) for job in json.load(sys.stdin)], ensure_ascii=False))
""", [pending_job.job_id, committed_job.job_id])
                    memory_before = memory_snapshot(memory_storage, memory_generation)
                if mode == "cli-common-reset":
                    subprocess.run([driver, "--seed-passive", tmp_path], check=True, timeout=10)
                if mode == "cli-common-refresh":
                    declared_spec = {key: value for key, value in spec.items() if key != "selections"}
                    declared_spec.update(schema="pal.native.dialogue.v4", modules=["memory"], transport={"ca": "", "direct": True})
                    manifest.write_text(json.dumps(declared_spec))
                    declaration = {"native_model": {"assembly": "default_assembly", "common_strategy": "common_strategies",
                                                    "replay_contract": "fixture:refresh", "options": {}}}
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE llm_endpoints SET capabilities_blob=?", (json.dumps(declaration),))
                tmp_path.chmod(0o700)
                configuration.write_text(configuration.read_text().replace("request_timeout_seconds=3", "request_timeout_seconds=15"))
                command[1] = "dialogue-resident-socket" if mode in ("cli-common-resident", "cli-common-compact-switch", "cli-common-compact-profile", "cli-common-reset", "cli-common-refresh", "cli-common-preview", "cli-common-side", "cli-common-config", "cli-common-unselected") else "dialogue-socket"
                if mode in ("cli-common-resident", "cli-common-compact-switch", "cli-common-compact-profile", "cli-common-reset", "cli-common-refresh", "cli-common-preview", "cli-common-side", "cli-common-config", "cli-common-unselected"):
                    capability = subprocess.run([command[0], "--help"], capture_output=True, text=True, timeout=10)
                    if "dialogue-resident-socket" not in capability.stdout:
                        pytest.skip("common resident socket disabled in this build")
                socket_path = tmp_path / "pal.sock"
                env = {**os.environ, "PYTHONHOME": "/pal-fixture-no-python",
                       "PYTHONPATH": "/pal-fixture-no-python", "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key",
                       "PAL_LOG_ROOT": str(tmp_path / "private-debug")}
                if configured_channel:
                    command[1] = "dialogue-configured-socket"
                    assert command[1] in capability.stdout
                    def channel_rows():
                        with sqlite3.connect(db) as connection:
                            return connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall()

                    def declare(rows):
                        with sqlite3.connect(db) as connection:
                            connection.execute("DELETE FROM channel_endpoints")
                            for name, kind, binding, enabled, detached in rows:
                                connection.execute(
                                    "INSERT INTO channel_endpoints VALUES(?,?,?,?,NULL,NULL,0,1,0,0,0,?,?,?, ?,?)",
                                    (name, kind, binding, enabled, '{"extension":true}', '{}', "created", "untouched", detached))

                    secondary_path = tmp_path / "second.sock"
                    exact = ("configured-fixture-endpoint", "socket", str(socket_path), 1, None)
                    secondary = ("configured-secondary", "socket", str(secondary_path), 1, None)
                    dormant = ("unrelated-disabled", "fixture-provider", "opaque-private-binding", 0, None)
                    detached = ("unrelated-detached", "fixture-provider", "other-private-binding", 1, "detached")
                    sink = ("null", "null", "/dev/null", 1, None)
                    refusals = [
                        ([dormant, detached], 1),
                        ([sink], 1),
                        ([exact, ("null", "null", str(tmp_path / "not-a-discard-sink"), 1, None)], 4),
                        ([exact, ("other", "fixture-provider", "different", 1, None)], 2),
                        ([exact, ("second", "socket", "unmounted-socket", 1, None)], 4),
                        ([(f"many-{i:02}", "socket", str(tmp_path / f"socket-{i}"), 1, None) for i in range(65)], 3),
                        ([("wrong", "socket", str(tmp_path.parent / "other.sock"), 1, None)], 4),
                        ([("invalid", "socket", str(socket_path), 2, None)], 0),
                    ]
                    # Exact cold refusal before any model owner opens, no
                    # socket publication or endpoint mutation, no fallback.
                    for rows, code in refusals:
                        declare(rows)
                        before = channel_rows()
                        denied = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
                        assert denied.returncode != 0, denied.stdout
                        failure = json.loads(denied.stdout.splitlines()[0])
                        assert failure["stage"] == "configured_channel" and failure["channel_code"] == code, failure
                        assert channel_rows() == before and not seen and not socket_path.exists()
                    configured_rows = [exact, secondary, dormant, detached]
                    if configured_sink:
                        configured_rows.append(sink)
                        # An invalid first-party enable preference is typed
                        # refusal, never interpreted as default or ignored.
                        declare(configured_rows)
                        with sqlite3.connect(db) as connection:
                            connection.execute("INSERT INTO pal_runtime_settings VALUES('plugin.enabled:null_channel','[]','fixture')")
                        denied = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
                        assert denied.returncode != 0 and not socket_path.exists()
                        failure = json.loads(denied.stdout.splitlines()[0])
                        assert failure["stage"] == "configured_channel" and failure["channel_code"] == 0, failure
                        with sqlite3.connect(db) as connection:
                            if sink_disabled:
                                connection.execute("UPDATE pal_runtime_settings SET setting_value='false' WHERE setting_key='plugin.enabled:null_channel'")
                            else:
                                connection.execute("DELETE FROM pal_runtime_settings WHERE setting_key='plugin.enabled:null_channel'")
                    declare(configured_rows)
                    configured_before = channel_rows()
                    expected_sinks = ["null"] if configured_sink and not sink_disabled else []
                    expected_channel_ids = ["configured-fixture-endpoint", "configured-secondary", *expected_sinks]
                    # The second physical bind refuses. The already mounted
                    # first listener must be joined before reporting startup
                    # failure, with no replacement or file deletion.
                    secondary_path.write_text("existing private file")
                    denied = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
                    assert denied.returncode == 1 and not socket_path.exists(), denied.stdout
                    assert secondary_path.read_text() == "existing private file"
                    assert channel_rows() == configured_before and not seen
                    secondary_path.unlink()
                    with sqlite3.connect(db) as connection:
                        for operation in ("INSERT", "UPDATE", "DELETE"):
                            connection.execute(f"CREATE TRIGGER deny_configured_{operation.lower()} BEFORE {operation} ON channel_endpoints "
                                               "BEGIN SELECT RAISE(ABORT, 'configured startup must not write the endpoint roster'); END")
                invocation = command
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    invocation = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]

                async def exercise():
                    proc = await asyncio.create_subprocess_exec(*invocation, stdout=asyncio.subprocess.PIPE,
                        stderr=asyncio.subprocess.PIPE, env=env)
                    # Drain stderr concurrently, including full Memcheck diagnostics.
                    stderr_task = asyncio.create_task(proc.stderr.read())
                    sessions = []
                    async def connect(path=socket_path):
                        reader, writer = await asyncio.open_unix_connection(path)
                        numbers = count()
                        session = SocketSession(reader, writer, read_socket_message, lambda: f"shared-{next(numbers)}")
                        sessions.append(session)
                        return session

                    async def receive(session, request):
                        async def collect():
                            return [frame async for frame in session.stream_response(request)]
                        frames = await asyncio.wait_for(collect(), 30)
                        assert all(frame["request_id"] == request for frame in frames)
                        assert sum(frame["type"] in ("done", "error", "llm_done") for frame in frames) == 1
                        return frames

                    async def send(session, line):
                        return await receive(session, await session.send(line))

                    try:
                        ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                        assert ready["event"] == "ready", ready
                        assert socket_path.stat().st_mode & 0o777 == 0o600
                        # A running Native host must also exclude the
                        # portable host and every offline configuration CLI.
                        from pal.packages.process import PackageError, runtime_lease
                        with pytest.raises(PackageError, match="Pal is running"):
                            with runtime_lease(tmp_path):
                                pytest.fail("offline lease was acquired under a live native host")
                        first = await connect()
                        if mode in ("cli-common-compact-switch", "cli-common-compact-profile"):
                            persisted = mode == "cli-common-compact-profile"
                            assert ready["common_resident"] and ready["checkpoint"] == 0
                            empty = await send(first, "/compact")
                            assert empty[-1]["type"] == "error" and not seen
                            initial = await send(first, "question before portable handoff")
                            assert initial[0]["text"] == "before compact handoff" and initial[-1]["type"] == "llm_done"
                            if persisted:
                                with sqlite3.connect(db) as connection:
                                    connection.execute("UPDATE pal_personas SET core_policy='invalid'")
                                refused = await send(first, "/compact UTC")
                                assert refused[-1]["type"] == "error" and len(seen) == 1
                                facts = json.loads(refused[-1]["error_text"])[-1]
                                assert facts["reason"] == "identity_profile" and "identity" in facts
                                with sqlite3.connect(db) as connection:
                                    connection.execute("UPDATE pal_personas SET core_policy=?", ('["Verify facts."]',))
                                update_identity_profile(db)
                                failed = await send(first, "/compact UTC")
                                assert failed[-1]["type"] == "error" and len(seen) == 2
                                failure = json.loads(failed[-1]["error_text"])[-1]
                                assert failure["event"] == "compact_failed" and failure["ready"] and not failure["installed"]
                                following = await send(first, "question after refused compact")
                                assert following[0]["text"] == "after refused compact" and following[-1]["type"] == "llm_done"
                                unchanged = json.dumps(seen[2][1])
                                assert "Original Pal" in unchanged and "Updated Pal" not in unchanged
                                assert "invalid continuity checkpoint" not in unchanged and "question before portable handoff" in unchanged
                                explicit = await send(first, "/compact Etc/GMT+12")
                                assert explicit[-1]["type"] == "done", explicit
                                compacted = json.loads(explicit[0]["text"])
                                assert compacted["event"] == "compacted" and compacted["installed"] and len(seen) == 4
                                following = await send(first, "question after explicit compact")
                                assert following[0]["text"] == "after explicit compact" and following[-1]["type"] == "llm_done"
                                assert all("Original Pal" in json.dumps(body) for _, body in seen[:4])
                                wire = json.dumps(seen[4][1])
                                assert "Updated Pal" in wire and "Original Pal" not in wire and "Private explicit compact summary." in wire
                                assert "question before portable handoff" not in wire
                                with sqlite3.connect(db) as connection:
                                    connection.execute("UPDATE pal_personas SET display_name='Later Pal', core_policy='invalid'")
                                bad_advice = await send(first, "/model mirror-offline low")
                                assert "/confirm" in bad_advice[0]["text"]
                                refused = await send(first, "/confirm")
                                assert refused[-1]["type"] == "error" and len(seen) == 5
                                facts = json.loads(refused[-1]["error_text"])[-1]
                                assert facts["reason"] == "identity_profile" and "identity" in facts
                                assert (await send(first, "/confirm"))[-1]["type"] == "error"
                                with sqlite3.connect(db) as connection:
                                    connection.execute("UPDATE pal_personas SET core_policy=?", ('["Verify facts."]',))
                            advice = await send(first, "/model mirror-offline low")
                            advised = json.loads(advice[0]["text"].splitlines()[0])
                            assert advised["compact_required"] and advised["compact_confirmable"] and not advised["confirmable"]
                            assert (advised["target_endpoint"], advised["target_effort"]) == ("mirror-offline", "low")
                            assert "/confirm" in advice[0]["text"] and len(seen) == (5 if persisted else 1)
                            if persisted:
                                failed = await send(first, "/confirm")
                                assert failed[-1]["type"] == "error" and len(seen) == 6
                                failure = json.loads(failed[-1]["error_text"])[-1]
                                assert failure["event"] == "handoff_failed" and failure["ready"] and not failure["compact_installed"]
                                following = await send(first, "question after refused handoff")
                                assert following[0]["text"] == "after refused handoff" and following[-1]["type"] == "llm_done"
                                assert seen[-1][0] == "/v1/chat/completions"
                                assert "Updated Pal" in json.dumps(seen[-1][1]) and "Later Pal" not in json.dumps(seen[-1][1])
                                assert "invalid handoff checkpoint" not in json.dumps(seen[-1][1])
                                advice = await send(first, "/model mirror-offline low")
                                assert advice[-1]["type"] == "done" and "/confirm" in advice[0]["text"]
                            # Physically hold the portable checkpoint request
                            # while shutdown is requested. The entire admitted
                            # compact/selection/rebind chain must still join.
                            observer = await connect()
                            request = await first.send("/confirm")
                            assert await asyncio.to_thread(mailbox_entered.wait, 10)
                            status = await send(observer, "/status")
                            assert json.loads(status[0]["text"])["activity"] == "memory_maintenance (sleeping)"
                            proc.terminate()
                            await asyncio.sleep(0.1)
                            mailbox_release.set()
                            committed = await receive(first, request)
                            assert committed[-1]["type"] == "done", committed
                            selected = json.loads(committed[0]["text"])
                            assert selected["endpoint"] == "mirror-offline" and selected["effort"] == "low"
                            assert selected["compact_checkpoint"] > 0 and len(seen) == (8 if persisted else 2)
                            if persisted:
                                wire = json.dumps(seen[7][1])
                                assert "Updated Pal" in wire and "Later Pal" not in wire
                            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
                            assert await asyncio.wait_for(proc.wait(), 30) == 0 and not socket_path.exists()
                            # Verify the physically joined successor can start
                            # from the actual committed compact history and model.
                            again = await asyncio.create_subprocess_exec(*invocation, stdout=asyncio.subprocess.PIPE,
                                stderr=asyncio.subprocess.PIPE, env=env)
                            again_stderr = asyncio.create_task(again.stderr.read())
                            try:
                                recovered = json.loads(await asyncio.wait_for(again.stdout.readline(), 30))
                                assert recovered["endpoint"] == "mirror-offline" and recovered["effort"] == "low" and recovered["restored"]
                                assert recovered["checkpoint"] == selected["compact_checkpoint"]
                                successor = await connect()
                                following = await send(successor, "question after portable handoff")
                                assert following[0]["text"] == "after compact handoff" and following[-1]["type"] == "llm_done"
                                assert [path for path, _ in seen] == ["/v1/chat/completions"] * (8 if persisted else 2) + ["/mirror/v1/chat/completions"]
                                wire = json.dumps(seen[-1][1])
                                if persisted:
                                    assert "Later Pal" in wire and "Updated Pal" not in wire and "Original Pal" not in wire
                                    assert all(json.dumps(body).count(REPOSITORY_WORK_GUIDANCE) == 1 for _, body in seen)
                                    archive_zones = {}
                                    for file in (tmp_path / "data/conversation-history").glob("*.jsonl"):
                                        header, *rows = [json.loads(line) for line in file.read_text().splitlines()]
                                        for row in rows:
                                            if row["type"] == "message":
                                                archive_zones[row["text"]] = header["timezone"]
                                    assert archive_zones["question before portable handoff"] == "Etc/GMT+12"
                                    assert archive_zones["question after explicit compact"] == "Pacific/Kiritimati"
                                    assert archive_zones["question after refused handoff"] == "Pacific/Kiritimati"
                                assert "Private portable switch summary." in wire and "question after portable handoff" in wire
                                assert "question before portable handoff" not in wire and seen[-1][1]["reasoning_effort"] == "low"
                                assert (await send(successor, "/quit"))[-1]["type"] == "done"
                                assert json.loads(await asyncio.wait_for(again.stdout.readline(), 30))["event"] == "closed"
                                assert await asyncio.wait_for(again.wait(), 30) == 0
                            finally:
                                if again.returncode is None:
                                    again.kill()
                                    await again.wait()
                                stderr = await again_stderr
                                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" or again.returncode:
                                    print(stderr.decode(errors="replace"))
                            return
                        if mode == "cli-common-resident":
                            assert ready["common_resident"] and ready["checkpoint"] == 0
                            assert ready["configured_channel"] == configured_channel
                            if configured_channel:
                                assert ready["channel_endpoint"] == "configured-fixture-endpoint"
                                assert ready["unmounted_channels"] == int(sink_disabled)
                                assert ready["channel_endpoints"] == expected_channel_ids
                                assert ready["passive_channel_endpoints"] == expected_sinks
                                assert channel_rows() == configured_before
                            second = await connect(secondary_path) if configured_channel else await connect()
                            from pal.channel.user_route import load_user_route
                            route_path = tmp_path / "channel" / "last_user_route.json"
                            with sqlite3.connect(db) as connection:
                                route_endpoint = connection.execute(
                                    "SELECT endpoint_id FROM channel_endpoints WHERE channel_kind='socket' AND binding_key=?",
                                    (str(socket_path),)).fetchone()[0]
                            def observed_route(request_id, alternate=False):
                                route = load_user_route(route_path)
                                assert route.endpoint_id == ("configured-secondary" if configured_channel and alternate else route_endpoint) and route.channel_kind == "socket"
                                assert route.correlation_id == request_id
                                target = route.reply_target
                                assert target["request_id"] == request_id
                                assert route.control_scope_key == target["control_scope_key"] == f"socket:{route.endpoint_id}:{target['session_id']}"
                                assert set(target) == {"session_id", "request_id", "control_scope_key"}
                                return target["session_id"]
                            panel = await send(second, "/CONTROL@Pal")
                            assert panel[-1]["type"] == "done"
                            assert_native_control_panel(json.loads(panel[0]["text"]), common=mode.startswith("cli-common"))
                            second_session = observed_route(panel[-1]["request_id"], alternate=True)
                            bad = await send(first, "/control extra")
                            assert bad[-1]["type"] == "error"
                            first_session = observed_route(bad[-1]["request_id"])
                            assert first_session != second_session
                            assert route_path.stat().st_mode & 0o777 == 0o600
                            assert not seen
                            log_path = tmp_path / "private-debug" / "pal.log"
                            async def log_state(command, enabled):
                                frames = await send(second, command)
                                assert frames[-1]["type"] == "done", frames
                                assert json.loads(frames[0]["text"]) == {"event": "log_state", "enabled": enabled}
                            await log_state("/log", False)
                            assert (await send(second, "/log invalid"))[-1]["type"] == "error"
                            assert not log_path.exists() and not seen
                            # A real publication failure must return to exactly
                            # its human route without starting generation.
                            backup = route_path.with_suffix(".backup")
                            route_path.rename(backup)
                            route_path.mkdir()
                            denied_route = await send(first, "unpublished route fixture")
                            assert denied_route[-1]["type"] == "error"
                            assert "Native user route persistence refused" in denied_route[-1]["error_text"]
                            assert not seen and route_path.is_dir()
                            assert not list(route_path.parent.glob(".last_user_route.*.tmp"))
                            route_path.rmdir()
                            backup.rename(route_path)
                            cancelled = await first.send("cancelled question")
                            assert await asyncio.to_thread(mailbox_entered.wait, 10)
                            assert observed_route(cancelled) == first_session
                            status = await send(second, "/status")
                            assert observed_route(status[-1]["request_id"], alternate=True) == second_session
                            assert json.loads(status[0]["text"])["active_turns"] == 1
                            interrupt = await send(second, "/interrupt")
                            assert interrupt[-1]["type"] == "done" and "Interrupt requested" in interrupt[0]["text"]
                            mailbox_release.set()
                            interrupted = await receive(first, cancelled)
                            assert interrupted[-1]["type"] == "llm_done" and interrupted[-1]["finish_reason"] == "interrupted"
                            assert not any("discarded cancellation" in frame.get("text", "") for frame in interrupted)
                            catalogue = await send(second, "/MODEL@Pal")
                            assert catalogue[-1]["type"] == "done"
                            models = json.loads(catalogue[0]["text"])
                            assert models["selected"] == "fixture-offline" and len(models["entries"]) == 2
                            target = await send(first, "/model mirror-offline")
                            assert json.loads(target[0]["text"])["entries"][0]["endpoint"] == "mirror-offline"
                            assert (await send(first, "/model missing"))[-1]["type"] == "error"
                            current = await send(second, "/think")
                            assert json.loads(current[0]["text"])["entries"][0]["level"] == "off"
                            assert (await send(first, "/think invalid"))[-1]["type"] == "error"
                            changed = await send(second, "/think high")
                            assert changed[-1]["type"] == "done" and json.loads(changed[0]["text"])["level"] == "high"
                            assert len(seen) == 1  # no catalogue command reaches the model
                            assert not log_path.exists()
                            await log_state("/LOG@Pal START", True)
                            await log_state("/log", True)
                            success = await send(first, "first question")
                            assert success[0]["text"] == "private first answer" and success[-1]["type"] == "llm_done"
                            # The interrupted turn already pinned this root-only route to off.
                            # Like legacy, /think updates the setting for the next prefix.
                            assert "reasoning_effort" not in seen[0][1] and "reasoning_effort" not in seen[1][1]
                            # The socket can receive its accepted terminal before
                            # the optional diagnostic worker joins the Reply effect.
                            await log_state("/log end", False)
                            assert log_path.stat().st_mode & 0o777 == 0o600
                            logged = log_path.read_text()
                            assert logged.count("=== PAL PROMPT DEBUG ===") == 1
                            assert logged.count("=== PAL LLM OUTCOME ===") == 1
                            lines = logged.splitlines()
                            replies = [json.loads(lines[i + 1]) for i, line in enumerate(lines) if line == "=== PAL REPLY ==="]
                            assert len(replies) == 1
                            assert replies[0]["turn_id"] and replies[0]["text"] == "private first answer"
                            assert replies[0]["delivery"] == "local_outbox_accepted"
                            assert "first question" in logged and "private first answer" in logged
                            assert "/LOG@" not in logged and '"metadata"' not in logged and '"replay"' not in logged
                            await log_state("/log", False)
                            failure = await send(second, "failing question")
                            assert failure[-1]["type"] == "error"
                            diagnostic = json.loads(failure[-1]["error_text"])[0]
                            assert diagnostic["failure"]["http_status"] == 429 and diagnostic["failure"]["model_extent"] == 2
                            advice = await send(second, "/model mirror-offline low")
                            assert advice[-1]["type"] == "done" and "/confirm" in advice[0]["text"]
                            assert json.loads(advice[0]["text"].splitlines()[0])["confirmable"]
                            panel = await send(second, "/control")
                            assert_native_control_panel(json.loads(panel[0]["text"]), common=mode.startswith("cli-common"))
                            assert (await send(second, "/confirm"))[-1]["type"] == "error"
                            advice = await send(second, "/model mirror-offline low")
                            assert advice[-1]["type"] == "done" and "/confirm" in advice[0]["text"]
                            # A different exact human scope cannot consume a
                            # pending confirmation, and invalidates that draft.
                            assert (await send(first, "/confirm"))[-1]["type"] == "error"
                            assert (await send(second, "/confirm"))[-1]["type"] == "error"
                            advice = await send(second, "/model mirror-offline low")
                            assert advice[-1]["type"] == "done" and "/confirm" in advice[0]["text"]
                            committed = await send(second, "/confirm")
                            assert committed[-1]["type"] == "done"
                            selected = json.loads(committed[0]["text"])
                            assert selected["endpoint"] == "mirror-offline" and selected["effort"] == "low"
                            assert (await send(second, "/confirm"))[-1]["type"] == "error"
                            assert len(seen) == 3
                            current = await send(first, "/think")
                            entry = json.loads(current[0]["text"])["entries"][0]
                            assert entry["endpoint"] == "mirror-offline" and entry["level"] == "low"
                            resumed = await send(second, "after failure")
                            assert resumed[0]["text"] == "private fourth answer" and resumed[-1]["type"] == "llm_done"
                            assert len(seen) == 4 and all(not body.get("tools") for _, body in seen)
                            assert log_path.read_text() == logged
                            assert "reasoning_effort" not in seen[2][1] and seen[3][1]["reasoning_effort"] == "low"
                            assert all(path == "/v1/chat/completions" for path, _ in seen)
                            with sqlite3.connect(db) as external:
                                assert external.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='think_level:fixture-offline'").fetchone() == ("high",)
                            frozen = seen[1][1]["messages"]
                            assert seen[2][1]["messages"][:len(frozen)] == frozen
                            assert seen[3][1]["messages"][:len(frozen)] == frozen
                            wire = json.dumps(seen[-1][1])
                            assert "/think" not in wire and "/model" not in wire
                            assert "private first answer" in wire and "discarded cancellation" not in wire
                            assert "failing question" in wire and "after failure" in wire
                            assert "unpublished route fixture" not in wire
                            assert first_session not in wire and second_session not in wire and "control_scope_key" not in wire
                            quit_frames = await send(first, "/quit")
                            assert quit_frames[-1]["type"] == "done"
                            assert observed_route(quit_frames[-1]["request_id"]) == first_session
                            closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                            assert closed["event"] == "closed" and closed["common_resident"]
                            assert closed["offered"] == 4 and closed["delivery_failed"] == 0
                            assert closed["route_write_failed"] == 1
                            assert closed["route_committed"] == closed["route_writes"] - 1
                            assert closed["outbox_accepted"] == closed["delivered"]
                            assert await asyncio.wait_for(proc.wait(), 30) == 0
                            assert not socket_path.exists()
                            if configured_channel:
                                assert not secondary_path.exists()
                            # A fresh actual native host restores the
                            # common Resident's durable points.
                            again = await asyncio.create_subprocess_exec(*invocation, stdout=asyncio.subprocess.PIPE,
                                stderr=asyncio.subprocess.PIPE, env=env)
                            again_stderr = asyncio.create_task(again.stderr.read())
                            try:
                                recovered = json.loads(await asyncio.wait_for(again.stdout.readline(), 30))
                                if configured_channel:
                                    assert recovered["channel_endpoints"] == expected_channel_ids
                                    assert recovered["passive_channel_endpoints"] == expected_sinks
                                    assert recovered["unmounted_channels"] == int(sink_disabled)
                                assert recovered["event"] == "ready" and recovered["common_resident"] and recovered["restored"]
                                assert recovered["checkpoint"] == 10 and recovered["effort"] == "low"
                                assert recovered["endpoint"] == "mirror-offline"
                                peer = await connect(secondary_path) if configured_channel else await connect()
                                reply = await send(peer, "question after restart")
                                assert reply[0]["text"] == "private restarted answer" and reply[-1]["type"] == "llm_done"
                                assert len(seen) == 5
                                replayed = json.dumps(seen[-1][1])
                                assert "private first answer" in replayed and "private fourth answer" in replayed
                                assert "discarded cancellation" not in replayed
                                assert seen[-1][1]["reasoning_effort"] == "low"
                                assert log_path.read_text() == logged
                                state = await send(peer, "/log")
                                assert json.loads(state[0]["text"]) == {"event": "log_state", "enabled": False}
                                # A diagnostic failure cannot gate a model request.
                                # The unsafe file destination is refused unchanged.
                                target = tmp_path / "protected-log-target"
                                target.write_text("do not change")
                                log_path.unlink()
                                log_path.symlink_to(target)
                                assert (await send(peer, "/log start"))[-1]["type"] == "done"
                                denied = await send(peer, "diagnostic write refused")
                                assert denied[-1]["type"] == "llm_done" and len(seen) == 6
                                assert denied[0]["text"] == "private diagnostic refusal answer"
                                assert target.read_text() == "do not change"
                                assert (await send(peer, "/log end"))[-1]["type"] == "done"
                                # Hold the real settings writer. A second socket may
                                # observe the pending control while the owner loop
                                # stays responsive. SIGTERM must drain the exact
                                # receipt before the model/root/socket are retired.
                                observer = await connect()
                                with sqlite3.connect(db) as external:
                                    external.execute("BEGIN IMMEDIATE")
                                    request = await peer.send("/think high")
                                    deadline = time.monotonic() + 3
                                    while True:
                                        status = await send(observer, "/status")
                                        if json.loads(status[0]["text"])["activity"] == "control":
                                            break
                                        assert time.monotonic() < deadline, status
                                        await asyncio.sleep(0.01)
                                    again.terminate()
                                    await asyncio.sleep(0.1)
                                    external.rollback()
                                committed = await receive(peer, request)
                                assert committed[-1]["type"] == "done" and json.loads(committed[0]["text"])["level"] == "high"
                                assert json.loads(await asyncio.wait_for(again.stdout.readline(), 30))["event"] == "closed"
                                with sqlite3.connect(db) as external:
                                    assert external.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='think_level:mirror-offline'").fetchone() == ("high",)
                                    assert external.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("mirror-offline",)
                                assert await asyncio.wait_for(again.wait(), 30) == 0
                                assert not socket_path.exists()
                            finally:
                                if again.returncode is None:
                                    again.kill()
                                    await again.wait()
                                stderr = await again_stderr
                                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" or again.returncode:
                                    print(stderr.decode(errors="replace"))
                            assert b"native private prompt debug log write failed" in stderr
                            return
                        if mode == "cli-common-side":
                            assert ready["common_resident"] and ready["checkpoint"] == 0
                            side_peer = await connect(secondary_path) if configured_channel else await connect()
                            observer = await connect(secondary_path) if configured_channel else await connect()
                            assert_native_control_panel(json.loads((await send(observer, "/control"))[0]["text"]), common=mode.startswith("cli-common"))
                            assert (await send(observer, "/btw  "))[-1]["type"] == "error"
                            assert (await send(observer, "/log start"))[-1]["type"] == "done"

                            async def begin_preview(peer, question, expected):
                                request = await peer.send(question)
                                iterator = peer.stream_response(request)
                                preview = await asyncio.wait_for(iterator.__anext__(), 30)
                                assert preview == {"type": "text_delta", "request_id": request, "text": expected}
                                return iterator, preview

                            async def finish_preview(iterator, preview, answer):
                                frames = [preview, *[frame async for frame in iterator]]
                                assert frames[-1]["type"] == "llm_done" and frames[-1]["finish_reason"] == "stop", frames
                                assert "".join(frame.get("text", "") for frame in frames) == answer

                            main, main_preview = await begin_preview(first, "first ordinary question", "main ")
                            side, side_preview = await begin_preview(side_peer, "/btw first transient question", "paral")
                            status = json.loads((await send(observer, "/status"))[0]["text"])
                            assert status["active_turns"] == 2 and len(seen) == 2
                            side_release[2].set()
                            await asyncio.wait_for(finish_preview(side, side_preview, "parallel side answer"), 30)
                            assert not side_release[1].is_set()
                            assert json.loads((await send(observer, "/status"))[0]["text"])["active_turns"] == 1
                            side_release[1].set()
                            await asyncio.wait_for(finish_preview(main, main_preview, "main first answer"), 30)
                            assert json.loads((await send(observer, "/log"))[0]["text"])["enabled"]
                            text = (tmp_path / "private-debug" / "pal.log").read_text()
                            assert text.count("=== PAL PROMPT DEBUG ===") == 2
                            assert text.count("=== PAL LLM OUTCOME ===") == 2
                            lines = text.splitlines()
                            replies = [json.loads(lines[i + 1]) for i, line in enumerate(lines) if line == "=== PAL REPLY ==="]
                            assert len(replies) == 1 and replies[0]["text"] == "main first answer"
                            assert replies[0]["delivery"] == "local_outbox_accepted"
                            assert "first transient question" in text and "parallel side answer" in text
                            assert "first ordinary question" in text and "main first answer" in text

                            main, main_preview = await begin_preview(first, "second ordinary question", "main ")
                            side, side_preview = await begin_preview(side_peer, "/btw second transient question", "cance")
                            side_release[3].set()
                            await asyncio.wait_for(finish_preview(main, main_preview, "main second answer"), 30)
                            deadline = time.monotonic() + 5
                            while True:
                                status = json.loads((await send(observer, "/StAtUs@Pal"))[0]["text"])
                                if status["active_turns"] == 1 and "side question" in status["activity"]:
                                    break
                                assert time.monotonic() < deadline, status
                                await asyncio.sleep(0.01)
                            interrupted = await send(observer, "/InTeRrUpT@Pal")
                            assert "Interrupt requested" in interrupted[0]["text"]
                            side_release[4].set()
                            remainder = [frame async for frame in side]
                            assert [frame["type"] for frame in remainder] == ["llm_error", "llm_done"], remainder
                            assert remainder[-1]["finish_reason"] == "interrupted"

                            failed, failed_preview = await begin_preview(first, "/btw failed transient question", "fault")
                            side_release[5].set()
                            remainder = [frame async for frame in failed]
                            assert len(remainder) == 1 and remainder[0]["type"] == "error", remainder
                            assert "side_failed" in remainder[0]["error_text"]

                            idle, idle_preview = await begin_preview(first, "/btw idle transient question", "idle ")
                            assert json.loads((await send(observer, "/status"))[0]["text"])["active_turns"] == 1
                            proc.terminate()
                            await asyncio.sleep(0.1)
                            assert proc.returncode is None
                            side_release[6].set()
                            remainder = [frame async for frame in idle]
                            assert [frame["type"] for frame in remainder] == ["llm_error", "llm_done"], remainder
                            assert remainder[-1]["finish_reason"] == "interrupted"
                            closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                            assert closed["event"] == "closed" and closed["offered"] == 2, closed
                            assert closed["preview_accepted"] == closed["preview_delivered"]
                            assert closed["outbox_accepted"] == closed["delivered"] and not closed["delivery_failed"]
                            assert await asyncio.wait_for(proc.wait(), 30) == 0

                            again = await asyncio.create_subprocess_exec(*invocation, stdout=asyncio.subprocess.PIPE,
                                stderr=asyncio.subprocess.PIPE, env=env)
                            again_stderr = asyncio.create_task(again.stderr.read())
                            try:
                                restored = json.loads(await asyncio.wait_for(again.stdout.readline(), 30))
                                assert restored["event"] == "ready" and restored["restored"]
                                peer = await connect()
                                frames = await send(peer, "after side questions")
                                assert "".join(frame.get("text", "") for frame in frames) == "after side shutdown"
                                body = json.dumps(seen[-1][1])
                                assert "main first answer" in body and "main second answer" in body
                                assert "transient question" not in body and "parallel side answer" not in body and "cancelled side answer" not in body
                                assert len(seen) == 7 and all(not request.get("tools") for _, request in seen)
                                assert (await send(peer, "/quit"))[-1]["type"] == "done"
                                assert json.loads(await asyncio.wait_for(again.stdout.readline(), 30))["event"] == "closed"
                                assert await asyncio.wait_for(again.wait(), 30) == 0
                            finally:
                                if again.returncode is None:
                                    again.kill()
                                    await again.wait()
                                stderr = await again_stderr
                                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" or again.returncode:
                                    print(stderr.decode(errors="replace"))
                            return
                        if mode == "cli-common-preview":
                            assert ready["common_resident"] and ready["checkpoint"] == 0
                            observer = await connect()
                            assert json.loads((await send(observer, "/log start"))[0]["text"])["enabled"]
                            async def start_preview(text, expected):
                                socket_preview_sent.clear()
                                socket_preview_release.clear()
                                request = await first.send(text)
                                stream = first.stream_response(request).__aiter__()
                                prefix = await asyncio.wait_for(anext(stream), 20)
                                assert prefix["type"] == "text_delta" and prefix["text"] == expected and prefix["request_id"] == request
                                assert await asyncio.to_thread(socket_preview_sent.wait, 5)
                                assert not socket_preview_release.is_set()
                                status = json.loads((await send(observer, "/status"))[0]["text"])
                                assert status["active_turns"] == 1 and status["endpoint"] == "fixture-offline"
                                assert status["effort"] == "off" and status["usage_status"] == "joined_human_model_submissions"
                                return request, stream, prefix
                            async def remainder(request, stream):
                                async def collect():
                                    return [frame async for frame in stream]
                                frames = await asyncio.wait_for(collect(), 30)
                                assert all(frame["request_id"] == request for frame in frames)
                                assert sum(frame["type"] in ("done", "error", "llm_done") for frame in frames) == 1
                                return frames
                            request, stream, prefix = await start_preview("first preview question", "first ")
                            socket_preview_release.set()
                            frames = [prefix] + await remainder(request, stream)
                            assert frames[-1]["type"] == "llm_done"
                            assert "".join(frame.get("text", "") for frame in frames) == "first canonical answer"
                            idle = json.loads((await send(observer, "/status"))[0]["text"])
                            assert idle["usage"]["total"]["successful_request_count"] == 1
                            request, stream, prefix = await start_preview("failed preview question", "failed preview only")
                            socket_preview_release.set()
                            failed = await remainder(request, stream)
                            assert failed[-1]["type"] == "error"
                            request, stream, prefix = await start_preview("interrupted preview question", "interrupted preview only")
                            assert (await send(observer, "/interrupt"))[-1]["type"] == "done"
                            socket_preview_release.set()
                            interrupted = await remainder(request, stream)
                            assert interrupted[-1]["type"] == "llm_done" and interrupted[-1]["finish_reason"] == "interrupted"
                            assert not any("discarded suffix" in frame.get("text", "") for frame in interrupted)
                            # Oversized optional preview is declined; the canonical
                            # terminal body still arrives once and in full.
                            recovered = await send(first, "question after rejected previews")
                            assert recovered[-1]["type"] == "llm_done"
                            assert "".join(frame.get("text", "") for frame in recovered) == "recovered answer " + "x" * 70000
                            assert len(seen) == 4
                            wire = json.dumps(seen[-1][1])
                            assert "first canonical answer" in wire and "failed preview only" not in wire and "interrupted preview only" not in wire
                            assert not json.loads((await send(observer, "/log end"))[0]["text"])["enabled"]
                            lines = (tmp_path / "private-debug" / "pal.log").read_text().splitlines()
                            replies = [json.loads(lines[i + 1]) for i, line in enumerate(lines) if line == "=== PAL REPLY ==="]
                            # Failed/interrupted previews must not be reported as
                            # accepted final replies; oversized preview refusal
                            # still produces exactly one complete final record.
                            assert [r["text"] for r in replies] == ["first canonical answer", "recovered answer " + "x" * 70000]
                            assert len({r["turn_id"] for r in replies}) == 2
                            assert all(r["delivery"] == "local_outbox_accepted" for r in replies)
                            assert (await send(first, "/quit"))[-1]["type"] == "done"
                            closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                            assert closed["event"] == "closed" and closed["delivery_failed"] == 0
                            assert closed["preview_accepted"] >= 3 and closed["preview_delivered"] == closed["preview_accepted"]
                            assert closed["preview_failed"] == 0 and closed["preview_refused"] >= 1
                            assert await asyncio.wait_for(proc.wait(), 30) == 0
                            return
                        if mode == "cli-common-refresh":
                            assert ready["common_resident"] and ready["endpoint"] == "fixture-offline"
                            async def control_event(line, event, failed=False):
                                frames = await send(first, line)
                                if failed:
                                    assert frames[-1]["type"] == "error", frames
                                    matches = [item for item in json.loads(frames[-1]["error_text"]) if item.get("event") == event]
                                    assert len(matches) == 1, frames
                                    return matches[0]
                                assert frames[-1]["type"] == "done", frames
                                value = json.loads(frames[0]["text"].splitlines()[0])
                                assert value["event"] == event, frames
                                return value
                            first_reply = await send(first, "first question")
                            assert first_reply[0]["text"] == "/model refresh" and first_reply[-1]["type"] == "llm_done"
                            assert (await control_event("/model mirror-offline low", "advice"))["confirmable"]
                            new_declaration = {"native_model": {"assembly": "deepseek_assembly", "common_strategy": "common_strategies",
                                                               "replay_contract": "fixture:third", "options": {}}}
                            with sqlite3.connect(db) as connection:
                                connection.execute("INSERT INTO llm_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                                    ("deepseek-deepseek-v4-pro","deepseek","deepseek-v4-pro",None,"anthropic_messages","http",
                                     f"http://127.0.0.1:{server.server_port}/v1","api_key_ref","PAL_SYNTHETIC_HOST_KEY",4096,64,
                                     '["off","low","high"]',"off",0,1,0,'["text"]','["text"]',2,1,json.dumps(new_declaration),None))
                            refused = await control_event("/model refresh", "model_refresh_failed", True)
                            assert refused["generation"] == 1 and refused["ready"] and not refused["published"]
                            assert refused["policy_code"] == 4 and refused["refused"] == "deepseek-deepseek-v4-pro"
                            assert (await control_event("/confirm", "refused", True))["reason"] == "no_confirmation"
                            assert len((await control_event("/model", "models"))["entries"]) == 2
                            expanded = {**declared_spec,
                                        "shapes": declared_spec["shapes"] + [artifact("anthropic_messages")],
                                        "assemblies": declared_spec["assemblies"] + [artifact("deepseek_assembly")]}
                            manifest.write_text(json.dumps(expanded))
                            refreshed = await control_event("/refresh_llm_endpoint", "model_refreshed")
                            assert refreshed["generation"] == 2 and refreshed["ready"] and refreshed["published"]
                            assert refreshed["added"] == ["deepseek-deepseek-v4-pro"] and refreshed["endpoint"] == "fixture-offline"
                            assert refreshed["effort"] == "off" and refreshed["transports_retired"]
                            assert {row["endpoint"] for row in (await control_event("/model", "models"))["entries"]} == {
                                "fixture-offline", "mirror-offline", "deepseek-deepseek-v4-pro"}
                            with sqlite3.connect(db) as connection:
                                connection.execute("UPDATE llm_endpoints SET enabled=0 WHERE endpoint_id='fixture-offline'")
                            refused = await control_event("/REFRESH_LLM_ENDPOINTS@Pal", "model_refresh_failed", True)
                            assert refused["catalogue_code"] == 3 and refused["ready"] and refused["generation"] == 2
                            with sqlite3.connect(db) as connection:
                                connection.execute("UPDATE llm_endpoints SET enabled=1 WHERE endpoint_id='fixture-offline'")
                                changed = {"native_model": {**declaration["native_model"], "replay_contract": "fixture:incompatible"}}
                                connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id='fixture-offline'", (json.dumps(changed),))
                            refused = await control_event("/model refresh", "model_refresh_failed", True)
                            assert refused["catalogue_code"] == 3 and refused["ready"] and not refused["published"]
                            with sqlite3.connect(db) as connection:
                                connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id='fixture-offline'", (json.dumps(declaration),))
                            manifest.write_text(json.dumps({**expanded, "modules": ["memory", "checklist"]}))
                            assert (await control_event("/model refresh", "model_refresh_refused", True))["source_code"] == 2
                            manifest.unlink()
                            os.mkfifo(manifest)
                            assert (await control_event("/model refresh", "model_refresh_refused", True))["source_code"] == 1
                            manifest.unlink()
                            manifest.write_text(json.dumps(expanded))
                            reply = await send(first, "second question")
                            assert reply[0]["text"] == "private second answer" and reply[-1]["type"] == "llm_done"
                            assert len(seen) == 2 and seen[0][1]["messages"][0] == seen[1][1]["messages"][0]
                            assert (await control_event("/model mirror-offline low", "advice"))["confirmable"]
                            assert (await control_event("/confirm", "selected"))["endpoint"] == "mirror-offline"
                            assert (await control_event("/think high", "effort"))["level"] == "high"
                            assert (await control_event("/llm_refresh", "model_refreshed"))["generation"] == 3
                            answer = await send(first, "third question")
                            assert answer[0]["text"] == "private third answer" and answer[-1]["type"] == "llm_done"
                            assert len(seen) == 3 and seen[2][1]["reasoning_effort"] == "high"
                            assert all(not body.get("tools") for _, body in seen)
                            with sqlite3.connect(db) as connection:
                                connection.execute("UPDATE pal_runtime_settings SET setting_value='fixture-offline' WHERE setting_key='active_llm_endpoint_id'")
                            failed = await control_event("/model refresh", "model_refresh_failed", True)
                            assert failed["code"] == 3 and failed["generation"] == 3 and not failed["ready"] and not failed["published"]
                            observed = json.loads((await send(first, "/status"))[0]["text"])
                            assert observed["activity"] == "faulted" and observed["endpoint"] is None
                            assert (await send(first, "must not generate after lost readiness"))[-1]["type"] == "error" and len(seen) == 3
                            assert (await send(first, "/quit"))[-1]["type"] == "done"
                            closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                            assert closed["event"] == "error" and closed["unresolved_control"] is not None
                            assert await asyncio.wait_for(proc.wait(), 30) == 1
                            return
                        if mode == "cli-common-reset":
                            assert ready["common_resident"] and ready["checkpoint"] == 1
                            second = await connect()
                            def reset_token(frames):
                                assert frames[-1]["type"] == "done", frames
                                line = frames[0]["text"].splitlines()[-1]
                                assert line.startswith("/reset confirm ")
                                return line.removeprefix("/reset confirm ")
                            token = reset_token(await send(first, "/reset"))
                            assert reset_token(await send(first, "/reset")) == token
                            assert (await send(first, "/reset confirm wrong"))[-1]["type"] == "error"
                            assert (await send(second, "/reset confirm " + token))[-1]["type"] == "error"
                            assert (await send(first, "/reset confirm " + token))[-1]["type"] == "error"
                            fresh = reset_token(await send(first, "/reset"))
                            assert fresh != token
                            assert (await send(first, "/confirm"))[-1]["type"] == "error"
                            assert (await send(first, "/reset confirm " + fresh))[-1]["type"] == "error"
                            panel_token = reset_token(await send(first, "/reset"))
                            panel = await send(first, "/control")
                            assert panel[-1]["type"] == "done"
                            assert_native_control_panel(json.loads(panel[0]["text"]), common=mode.startswith("cli-common"))
                            assert (await send(first, "/reset confirm " + panel_token))[-1]["type"] == "error"
                            assert reset_token(await send(first, "/reset")) != panel_token
                            assert not seen
                            initial = await send(first, "first question")
                            assert initial[0]["text"] == "/reset" and initial[-1]["type"] == "llm_done"
                            assert len(seen) == 1
                            token = reset_token(await send(first, "/reset"))
                            with sqlite3.connect(db) as connection:
                                connection.execute("UPDATE pal_personas SET core_policy='invalid'")
                            refused = await send(first, "/reset confirm " + token)
                            assert refused[-1]["type"] == "error"
                            assert json.loads(refused[-1]["error_text"])[-1]["reason"] == "identity_profile"
                            assert (await send(first, "/reset confirm " + token))[-1]["type"] == "error"
                            assert len(seen) == 1
                            with sqlite3.connect(db) as connection:
                                connection.execute("UPDATE pal_personas SET core_policy=?", ('["Verify facts."]',))
                            update_identity_profile(db)
                            token = reset_token(await send(first, "/reset"))
                            reset = await send(first, "/reset CONFIRM " + token)
                            assert reset[-1]["type"] == "done", reset
                            result = json.loads(reset[0]["text"])
                            assert result["event"] == "reset" and result["ready"] and result["published"] and not result["already_empty"]
                            sequence = result["checkpoint"]
                            subprocess.run([driver, "--verify-empty-passive", tmp_path, str(sequence)], check=True, timeout=10)
                            assert (await send(first, "/reset confirm " + token))[-1]["type"] == "error"
                            answer = await send(second, "second question")
                            assert answer[0]["text"] == "private second answer" and answer[-1]["type"] == "llm_done"
                            assert len(seen) == 2 and "Original Pal" in json.dumps(seen[0][1])
                            wire = json.dumps(seen[1][1])
                            assert "Updated Pal" in wire and "Original Pal" not in wire and "first question" not in wire
                            assert "private checklist note" in json.dumps(seen[0][1]) and "private checklist note" not in wire
                            # A genuine post-commit archive failure must not
                            # admit ordinary generation on a stale recipe.
                            calendar = tmp_path / "data/conversation-history"
                            backup = tmp_path / "private-calendar-backup"
                            calendar.rename(backup)
                            calendar.write_text("private fixture obstruction")
                            try:
                                pending = reset_token(await send(first, "/reset"))
                                refused = await send(first, "/reset confirm " + pending)
                                assert refused[-1]["type"] == "error"
                                failure = json.loads(refused[-1]["error_text"])[-1]
                                assert failure["event"] == "reset_failed" and failure["published"] and not failure["ready"]
                                assert failure["save_code"] == 0 and failure["archive_stage"] != 0
                                sequence = failure["checkpoint"]
                                blocked = await send(second, "must not run after unresolved reset")
                                assert blocked[-1]["type"] == "error" and len(seen) == 2
                                assert (await send(first, "/quit"))[-1]["type"] == "done"
                                closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                                assert closed["event"] == "error" and closed["stage"] == "common_resident_close" and closed["unresolved_control"] is not None, closed
                                assert await asyncio.wait_for(proc.wait(), 30) == 1
                                subprocess.run([driver, "--verify-empty-passive", tmp_path, str(sequence)], check=True, timeout=10)
                            finally:
                                calendar.unlink()
                                backup.rename(calendar)
                            # Cold restore retains the committed reset epoch,
                            # not either archived dialogue or consumed permit.
                            again = await asyncio.create_subprocess_exec(*invocation, stdout=asyncio.subprocess.PIPE,
                                stderr=asyncio.subprocess.PIPE, env=env)
                            again_stderr = asyncio.create_task(again.stderr.read())
                            try:
                                recovered = json.loads(await asyncio.wait_for(again.stdout.readline(), 30))
                                assert recovered["restored"] and recovered["checkpoint"] == sequence
                                peer = await connect()
                                assert (await send(peer, "/reset confirm " + token))[-1]["type"] == "error"
                                reply = await send(peer, "third question")
                                assert reply[0]["text"] == "private third answer" and reply[-1]["type"] == "llm_done"
                                wire = json.dumps(seen[-1][1])
                                assert "Updated Pal" in wire and "second question" not in wire and "first question" not in wire
                                assert "must not run after unresolved reset" not in wire
                                assert all(json.dumps(body).count(REPOSITORY_WORK_GUIDANCE) == 1 for _, body in seen)
                                assert (await send(peer, "/quit"))[-1]["type"] == "done"
                                assert json.loads(await asyncio.wait_for(again.stdout.readline(), 30))["event"] == "closed"
                                assert await asyncio.wait_for(again.wait(), 30) == 0
                            finally:
                                if again.returncode is None:
                                    again.kill()
                                    await again.wait()
                                stderr = await again_stderr
                                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" or again.returncode:
                                    print(stderr.decode(errors="replace"))
                            return
                        if mode in ("cli-unselected-socket", "cli-common-unselected"):
                            assert ready["endpoint"] == "" and ready["checkpoint"] == 0
                            refusal = await send(first, "no model socket question")
                            assert refusal[-1]["type"] == "error"
                            assert "No active model." in refusal[-1]["error_text"]
                            if mode == "cli-common-unselected":
                                side = await send(first, "/btw no active model side question")
                                assert side[-1]["type"] == "error" and "No active model." in side[-1]["error_text"]
                                assert not seen
                                offered = await send(first, "/reset")
                                confirm_command = offered[0]["text"].splitlines()[-1]
                                assert confirm_command.startswith("/reset confirm ")
                                reset = await send(first, confirm_command)
                                assert reset[-1]["type"] == "done"
                                assert json.loads(reset[0]["text"]) == {"event": "reset", "ready": True, "published": False,
                                                                      "already_empty": True, "checkpoint": 0}
                                again = await send(first, "another unselected question")
                                assert again[-1]["type"] == "error" and "No active model." in again[-1]["error_text"]
                                refreshed = await send(first, "/model refresh")
                                assert refreshed[-1]["type"] == "done", refreshed
                                observed = json.loads(refreshed[0]["text"])
                                assert observed["event"] == "model_refreshed" and observed["generation"] == 2 and observed["endpoint"] == ""
                            assert (await send(first, "/think"))[-1]["type"] == "error"
                            catalogue = await send(first, "/model")
                            assert catalogue[-1]["type"] == "done"
                            assert json.loads(catalogue[0]["text"])["selected"] == ""
                            assert not seen
                            advice = await send(first, "/model fixture-offline off")
                            assert "/confirm" in advice[0]["text"]
                            selected = await send(first, "/confirm")
                            assert selected[-1]["type"] == "done"
                            assert json.loads(selected[0]["text"])["endpoint"] == "fixture-offline"
                            answer = await send(first, "first socket question")
                            assert answer[-1]["type"] == "llm_done"
                            assert len(seen) == 1 and "no model socket question" not in json.dumps(seen)
                            if mode == "cli-common-unselected":
                                assert not seen[0][1].get("stream")
                            assert (await send(first, "/quit"))[-1]["type"] == "done"
                            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
                            assert await asyncio.wait_for(proc.wait(), 30) == 0
                            return
                        if mode in ("cli-identity-config", "cli-common-config"):
                            import sys
                            from pal.control.configuration import configuration_endpoint
                            from pal.foundation.sidecar import SidecarRpcClient, SidecarRpcError
                            config_path = configuration_endpoint(tmp_path).socket_path
                            assert config_path.stat().st_mode & 0o777 == 0o600
                            config = SidecarRpcClient(configuration_endpoint(tmp_path), request_timeout_seconds=10, unix_only=True)
                            async def legacy_command(operation, group="identity", *, extra=()):
                                # Actual existing CLI, preferably the fixed independent legacy tree.
                                legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
                                cli_env = dict(os.environ)
                                if legacy:
                                    cli_env["PYTHONPATH"] = str(Path(legacy) / "src")
                                child = await asyncio.create_subprocess_exec(
                                    sys.executable, "-m", "pal.main", group, operation, *extra, "--runtime-root", str(tmp_path), "--json",
                                    stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=cli_env)
                                out, err = await asyncio.wait_for(child.communicate(), 15)
                                assert child.returncode == 0, (out, err)
                                return json.loads(out)
                            async def native_command(operation, group="identity", *, expect=0, extra=()):
                                command = [str(Path(root) / "pal-native"), group, operation, *extra, "--runtime-root",
                                           str(tmp_path), "--json", "--timeout-seconds", "10"]
                                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                                    command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                                               "--errors-for-leak-kinds=definite,indirect,possible", *command]
                                child = await asyncio.create_subprocess_exec(*command,
                                    stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE)
                                out, err = await asyncio.wait_for(child.communicate(), 30)
                                assert child.returncode == expect, (out, err)
                                return json.loads(out)
                            before = await legacy_command("show")
                            assert await native_command("show") == before
                            assert before["activation"] == "live" and before["state"]["persona"]["display_name"] == "Original Pal"
                            assert before["prompt_activation"] == "next_committed_compact_epoch"
                            assert before["state"]["preferences"]["preferences_blob"] == {"favorite": "tea"}
                            control_state = await legacy_command("status", "control")
                            assert await native_command("status", "control") == control_state
                            expected_commands = sorted(["btw", "control", "status", "interrupt", "model", "refresh_llm_endpoint", "log", "think", "cache_policy", "compact", "reset", "confirm", "quit"] + (["memory_review"] if mode == "cli-common-config" else []))
                            assert control_state == {"status": "ok", "activation": "live", "state": {
                                "command_count": len(expected_commands), "alias_count": 2,
                                "commands": expected_commands, "source": "resident_control_registry"}}
                            with pytest.raises(SidecarRpcError, match="inspect takes no arguments"):
                                await config.request("control.inspect", {"name": "model"})
                            memory_state = await config.request("memory.inspect", {})
                            assert memory_state["activation"] == "live"
                            assert memory_state["state"]["source"] == "resident_storage"
                            assert memory_state["state"]["generation_id"] == memory_generation
                            assert memory_state["state"]["mounted"] is False and memory_state["state"]["read_only"] is True
                            assert memory_state["state"]["inventory"]["fact_count"] == 1
                            assert memory_state["state"]["inventory"]["retryable_embeddings"] == 9
                            assert await native_command("inspect", "memory", extra=("sqlite_vec_l3",)) == memory_state
                            assert await legacy_command("inspect", "memory", extra=("sqlite_vec_l3",)) == memory_state
                            memory_providers = await config.request("memory.providers", {})
                            assert memory_providers["state"] == {"active_provider_id": None,
                                "committed_provider_id": "sqlite_vec_l3",
                                "items": [{"provider_id": "sqlite_vec_l3", "mounted": False}]}
                            assert await native_command("providers", "memory") == memory_providers
                            assert await legacy_command("providers", "memory") == memory_providers
                            with pytest.raises(SidecarRpcError, match="Unknown or invalid memory provider"):
                                await config.request("memory.inspect", {"name": "absent"})
                            with pytest.raises(SidecarRpcError, match="Native configuration owner unavailable"):
                                await config.request("memory.refresh-indexes", {})
                            assert memory_snapshot(memory_storage, memory_generation) == memory_before
                            for job, expected in zip((pending_job, committed_job), swap_oracle):
                                state = await config.request("memory.swap-status", {"job_id": job.job_id})
                                assert state == expected
                                assert await native_command("swap-status", "memory", extra=(job.job_id,),
                                    expect=2 if job.error else 0) == expected
                                assert state["state"]["running"] is False
                            # The status reader must not initialize or take a writer
                            # transaction, and cannot observe an uncommitted row.
                            with sqlite3.connect(memory_storage.catalog_path) as writer:
                                writer.execute("BEGIN IMMEDIATE")
                                writer.execute("UPDATE memory_swap_jobs SET phase='complete' WHERE job_id=?", (pending_job.job_id,))
                                assert await config.request("memory.swap-status", {"job_id": pending_job.job_id}) == swap_oracle[0]
                                writer.rollback()
                            for bad in ({}, {"job_id": 17}, {"job_id": "x", "extra": True}):
                                with pytest.raises(SidecarRpcError, match="Migration job_id is required"):
                                    await config.request("memory.swap-status", bad)
                            for refused, diagnostic in (("absent", "Unknown memory swap job"),
                                    (wide_job.job_id, "Invalid or unrepresentable memory swap job record"),
                                    (corrupt_job.job_id, "Invalid or unrepresentable memory swap job record"),
                                    ("../escape", "Invalid memory swap job identity")):
                                with pytest.raises(SidecarRpcError, match=diagnostic) as error:
                                    await config.request("memory.swap-status", {"job_id": refused})
                                assert error.value.payload["details"]["extent"] == 0
                            with sqlite3.connect(memory_storage.catalog_path) as connection:
                                assert connection.execute("SELECT * FROM memory_swap_jobs ORDER BY job_id").fetchall() == swap_before
                            before_cancel = await config.request("memory.swap-status", {"job_id": cancel_job.job_id})
                            expected_cancel = {**before_cancel, "status": "error", "state": {**before_cancel["state"],
                                "paused": True, "error": "Migration paused; resume this job to continue"}}
                            assert await native_command("swap-cancel", "memory", extra=(cancel_job.job_id,), expect=2) == expected_cancel
                            assert await config.request("memory.swap-status", {"job_id": cancel_job.job_id}) == expected_cancel
                            before_terminal = await config.request("memory.swap-status", {"job_id": terminal_job.job_id})
                            assert before_terminal["status"] == "ok"
                            assert await config.request("memory.swap-cancel", {"job_id": terminal_job.job_id}) == before_terminal
                            if mode == "cli-common-config":
                                assert await config.request("memory.swap-resume", {"job_id": terminal_job.job_id}) == before_terminal
                                with pytest.raises(SidecarRpcError, match="Native committed migration provider unavailable") as unavailable:
                                    await config.request("memory.swap-resume", {"job_id": pending_job.job_id})
                                assert unavailable.value.payload["details"]["extent"] == 0
                                assert await config.request("memory.swap-status", {"job_id": pending_job.job_id}) == swap_oracle[0]
                            for job, diagnostic in ((dreaming_job, "not owned"), (wide_job, "Invalid or unrepresentable"),
                                                    (corrupt_job, "Invalid or unrepresentable")):
                                with pytest.raises(SidecarRpcError, match=diagnostic) as refusal:
                                    await config.request("memory.swap-cancel", {"job_id": job.job_id})
                                assert refusal.value.payload["details"]["extent"] == 0
                            with sqlite3.connect(memory_storage.catalog_path) as connection:
                                after = connection.execute("SELECT * FROM memory_swap_jobs ORDER BY job_id").fetchall()
                                old_rows = {row[0]:row for row in swap_before}
                                assert all(row == old_rows[row[0]] for row in after if row[0] != cancel_job.job_id)
                                assert connection.execute("SELECT generation_id FROM memory_head").fetchone() == (memory_generation,)
                            # This isolated fixture trigger targets only this
                            # job. Close the connection before the owner reads it.
                            from contextlib import closing
                            with closing(sqlite3.connect(memory_storage.catalog_path)) as connection:
                                connection.execute("CREATE TRIGGER refuse_fixture_pause BEFORE UPDATE ON memory_swap_jobs "
                                                   "WHEN OLD.job_id='swap_fixture_pending' BEGIN SELECT RAISE(ABORT,'fixture'); END")
                                connection.commit()
                            with pytest.raises(SidecarRpcError, match="Native memory swap pause refused") as blocked:
                                await config.request("memory.swap-cancel", {"job_id": pending_job.job_id})
                            assert blocked.value.payload["details"]["extent"] == 0
                            assert await config.request("memory.swap-status", {"job_id": pending_job.job_id}) == swap_oracle[0]
                            assert not seen
                            cache = await config.request("cache_reminder.inspect", {})
                            assert cache == {"status": "ok", "activation": "on_start", "timer_owner": "not_mounted",
                                             "state": {"mode": "reminder", "enabled": True, "lead_seconds": 300,
                                                       "min_prefix_tokens": 32768, "cache": {
                                                           "eligible": False, "estimated": True, "reason": "no_successful_response"}}}
                            assert await native_command("cache-reminder", "core", extra=("show",)) == cache
                            assert await legacy_command("cache-reminder", "core", extra=("show",)) == cache

                            async def cache_policy(line, *, refused=False):
                                frames = await send(first, line)
                                if refused:
                                    assert frames[-1]["type"] == "error", frames
                                    (event,) = json.loads(frames[-1]["error_text"])
                                    return event
                                assert frames[-1]["type"] == "done", frames
                                return json.loads(frames[0]["text"])

                            assert await cache_policy("/cache_policy") == {"event": "cache_policy", **cache}
                            for malformed in ("/cache_policy invalid", "/cache_policy reminder extra"):
                                refused = await cache_policy(malformed, refused=True)
                                assert refused["reason"] == "cache_policy_usage"
                                assert await config.request("cache_reminder.inspect", {}) == cache
                            changed = await cache_policy("/cache_policy keep-alive")
                            assert changed["event"] == "cache_policy"
                            assert changed["state"]["mode"] == "keep-alive"
                            assert changed["timer_owner"] == "not_mounted" and changed["activation"] == "on_start"
                            assert changed == {"event": "cache_policy", **await config.request("cache_reminder.inspect", {})}
                            assert changed == {"event": "cache_policy", **await legacy_command("cache-reminder", "core", extra=("show",))}
                            assert await cache_policy("/cache_policy reminder") == {"event": "cache_policy", **cache}
                            assert not seen
                            with pytest.raises(SidecarRpcError, match="Invalid cache configuration field"):
                                await config.request("cache_reminder.configure", {"other": "no"})
                            with pytest.raises(SidecarRpcError, match="Native cache configuration refused") as invalid:
                                await config.request("cache_reminder.configure", {"enabled": False, "lead_seconds": 29})
                            assert invalid.value.payload["details"]["extent"] == 0
                            assert await config.request("cache_reminder.inspect", {}) == cache
                            cache = await native_command("cache-reminder", "core",
                                extra=("configure", "--no-enabled", "--lead-seconds", "45"))
                            assert cache["state"]["enabled"] is False and cache["state"]["lead_seconds"] == 45
                            assert await legacy_command("cache-reminder", "core", extra=("show",)) == cache
                            wide_patch = await native_command("cache-reminder", "core", expect=2,
                                extra=("configure", "--min-prefix-tokens", str(2**140)))
                            assert wide_patch["outcome"] == "not_submitted" and wide_patch["stage"] == "cache_presentation_range"
                            assert await config.request("cache_reminder.inspect", {}) == cache
                            with sqlite3.connect(db) as connection:
                                connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                                    ("cache_warm_deadline_min_prefix_tokens", str(2**140), "fixture"))
                            with pytest.raises(SidecarRpcError, match="exceed local presentation range") as wide_cache:
                                await config.request("cache_reminder.inspect", {})
                            assert wide_cache.value.payload["details"]["extent"] == 0
                            refused = await cache_policy("/cache_policy", refused=True)
                            assert refused["event"] == "cache_policy_refused"
                            assert refused["error"]["details"]["extent"] == 0
                            with sqlite3.connect(db) as connection:
                                assert connection.execute(
                                    "SELECT setting_value FROM pal_runtime_settings WHERE setting_key='cache_warm_deadline_min_prefix_tokens'").fetchone() == (str(2**140),)
                                connection.execute("DELETE FROM pal_runtime_settings WHERE setting_key='cache_warm_deadline_min_prefix_tokens'")
                            assert await config.request("cache_reminder.inspect", {}) == cache
                            # A detached settings observation must not retire
                            # the already-admitted human selection permit.
                            advice = await send(first, "/model fixture-offline off")
                            assert "/confirm" in advice[0]["text"]
                            assert await config.request("cache_reminder.inspect", {}) == cache
                            selected = await send(first, "/confirm")
                            assert json.loads(selected[0]["text"])["endpoint"] == "fixture-offline"
                            assert not seen
                            # Closing one peer can deliver data for the other
                            # listener inside libuv. Exercise repeated fresh
                            # peers and mixed concurrent human/config requests.
                            for _ in range(8):
                                assert await config.request("identity.inspect", {}) == before
                            observations = await asyncio.gather(*(config.request("identity.inspect", {}) for _ in range(6)),
                                                                send(first, "/status"))
                            assert observations[:-1] == [before] * 6
                            assert observations[-1][-1]["type"] == "done"
                            with pytest.raises(SidecarRpcError, match="Unknown configuration operation"):
                                await config.request("invalid.method", {})
                            with pytest.raises(SidecarRpcError, match="refresh takes no arguments"):
                                await config.request("identity.refresh", {"name": "forbidden"})
                            from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message
                            reader, writer = await asyncio.open_unix_connection(config_path)
                            writer.write(pack_sidecar_message({"type": "user_message", "id": "wrong-profile", "text": "not a turn"}))
                            await writer.drain()
                            rejected = await asyncio.wait_for(read_sidecar_message(reader), 10)
                            assert rejected["id"] == "wrong-profile" and not rejected["ok"]
                            writer.close()
                            await writer.wait_closed()
                            reader, writer = await asyncio.open_unix_connection(socket_path)
                            writer.write(pack_socket_message({"type": "request", "request_id": "wrong-profile",
                                "method": "identity.refresh", "text": "not a turn", "params": {}}))
                            await writer.drain()
                            rejected = await asyncio.wait_for(read_socket_message(reader), 10)
                            assert rejected["request_id"] == "wrong-profile" and rejected["type"] == "error"
                            writer.close()
                            await writer.wait_closed()
                            assert not seen
                            request = await first.send("first question")
                            iterator = first.stream_response(request)
                            preview = await asyncio.wait_for(iterator.__anext__(), 30)
                            # The reader can receive the bytes before the server thread
                            # resumes from flush() to publish its notification.
                            assert preview["type"] == "text_delta"
                            assert await asyncio.to_thread(socket_preview_sent.wait, 5)
                            assert not socket_preview_release.is_set()
                            update_identity_profile(db)
                            # The exact same live projection is reachable during
                            # a held model stream; inspect never reads new data.
                            assert await config.request("identity.inspect", {}) == before
                            assert await config.request("control.inspect", {}) == control_state
                            assert await native_command("show") == before
                            # The memory owner reads a real native snapshot while
                            # the provider is still waiting, without submitting
                            # a model request or mounting an embedding provider.
                            assert await config.request("memory.inspect", {}) == memory_state
                            import fcntl
                            with (memory_storage.path(memory_generation).parent / "readers.lock").open("rb") as held:
                                fcntl.flock(held, fcntl.LOCK_EX)
                                with pytest.raises(SidecarRpcError, match="Native memory inventory refused") as busy_memory:
                                    await asyncio.wait_for(config.request("memory.inspect", {}), 3)
                                assert busy_memory.value.payload["details"]["stage"] == 3
                                assert await config.request("memory.providers", {}) == memory_providers
                            assert await config.request("memory.inspect", {}) == memory_state
                            journal = memory_storage.root / "embedding-migration.json"
                            journal.write_text(json.dumps({"run_id": "fixture", "refreshed": 2**150}))
                            with pytest.raises(SidecarRpcError, match="presentation range"):
                                await config.request("memory.inspect", {})
                            assert await config.request("memory.providers", {}) == memory_providers
                            journal.unlink()
                            assert await config.request("memory.inspect", {}) == memory_state
                            with sqlite3.connect(memory_storage.path(memory_generation)) as stored:
                                stored.execute("UPDATE memory_facts SET lifecycle='retired' WHERE fact_id='one'")
                            changed_memory = await config.request("memory.inspect", {})
                            assert changed_memory["state"]["inventory"]["fact_count"] == 0
                            assert await config.request("memory.swap-status", {"job_id": pending_job.job_id}) == swap_oracle[0]
                            if mode == "cli-common-config":
                                with pytest.raises(SidecarRpcError, match="Native memory swap pause is busy"):
                                    await config.request("memory.swap-cancel", {"job_id": pending_job.job_id})
                            assert not socket_preview_release.is_set() and len(seen) == 1
                            with pytest.raises(SidecarRpcError, match="Native cache configuration refused") as busy_cache:
                                await config.request("cache_reminder.configure", {"enabled": True})
                            assert busy_cache.value.payload["details"]["storage_code"] == 5
                            assert busy_cache.value.payload["details"]["extent"] == 0
                            with sqlite3.connect(db) as connection:
                                assert connection.execute(
                                    "SELECT setting_value FROM pal_runtime_settings WHERE setting_key='cache_warm_deadline_enabled'").fetchone() == ("false",)
                            refreshed = await native_command("refresh")
                            assert await legacy_command("refresh") == refreshed
                            assert refreshed["state"]["persona"]["display_name"] == "Updated Pal"
                            assert refreshed["state"]["preferences"]["style_preference"] == "detailed"
                            assert not socket_preview_release.is_set() and len(seen) == 1
                            with sqlite3.connect(db) as connection:
                                connection.execute("BEGIN EXCLUSIVE")
                                # No five-second SQLite busy wait on the resident loop.
                                with pytest.raises(SidecarRpcError) as busy:
                                    await asyncio.wait_for(config.request("identity.refresh", {}), 3)
                                assert busy.value.payload["details"]["storage_code"] == 4
                                busy_cli = await native_command("refresh", expect=2)
                                assert busy_cli["owner_error"]["details"]["storage_code"] == 4
                            with sqlite3.connect(db) as connection:
                                connection.execute("UPDATE pal_personas SET core_policy='invalid'")
                            with pytest.raises(SidecarRpcError, match="configuration refused"):
                                await config.request("identity.refresh", {})
                            assert await config.request("identity.inspect", {}) == refreshed
                            with sqlite3.connect(db) as connection:
                                connection.execute("UPDATE pal_personas SET core_policy='[\"Verify facts.\"]'")
                                connection.execute("UPDATE user_preferences SET preferences_blob=?", (json.dumps({"wide": 2**90}),))
                            with pytest.raises(SidecarRpcError, match="cannot be represented") as wide:
                                await config.request("identity.refresh", {})
                            assert wide.value.payload["details"]["projection_available"]
                            wide_cli = await native_command("show", expect=2)
                            assert wide_cli["owner_error"]["details"]["projection_available"]
                            with pytest.raises(SidecarRpcError, match="cannot be represented"):
                                await config.request("identity.inspect", {})
                            with sqlite3.connect(db) as connection:
                                connection.execute("UPDATE user_preferences SET preferences_blob=?", (json.dumps({"favorite": "tea"}),))
                            assert await config.request("identity.refresh", {}) == refreshed
                            socket_preview_release.set()
                            async def collect_terminal():
                                return [frame async for frame in iterator]
                            joined = await asyncio.gather(collect_terminal(),
                                *(config.request("identity.inspect", {}) for _ in range(5)))
                            assert joined[0][-1]["type"] == "llm_done" and joined[1:] == [refreshed] * 5
                            assert (await send(first, "second question"))[-1]["type"] == "llm_done"
                            if mode == "cli-common-config":
                                compact = asyncio.create_task(send(first, "/compact"))
                                assert await asyncio.to_thread(mailbox_entered.wait, 15)
                                with sqlite3.connect(db) as connection:
                                    connection.execute("UPDATE pal_personas SET display_name='Late Pal'")
                                late = await config.request("identity.refresh", {})
                                assert late["state"]["persona"]["display_name"] == "Late Pal"
                                assert await config.request("identity.inspect", {}) == late
                                assert await config.request("control.inspect", {}) == control_state
                                assert (await config.request("memory.inspect", {}))["state"]["inventory"]["fact_count"] == 0
                                mailbox_release.set()
                                assert (await compact)[-1]["type"] == "done"
                            else:
                                assert (await send(first, "/compact"))[-1]["type"] == "done"
                            assert (await send(first, "third question"))[-1]["type"] == "llm_done"
                            assert len(seen) == 4
                            assert all("Original Pal" in json.dumps(body) for _, body in seen[:2])
                            assert "Updated Pal" in json.dumps(seen[3][1])
                            if mode == "cli-common-config":
                                assert "Late Pal" not in json.dumps(seen[3][1])
                                # Terminal text can arrive before its ordinary
                                # checkpoint settles. Observe true owner idleness
                                # before taking the model settings writer lock.
                                deadline = time.monotonic() + 10
                                observer = await connect()
                                while True:
                                    activity = json.loads((await send(observer, "/status"))[0]["text"])
                                    if activity["activity"] == "idle" and not activity["active_turns"]:
                                        break
                                    assert time.monotonic() < deadline, activity
                                    await asyncio.sleep(0.02)
                                # Read the actual joined native observation, not
                                # just the persisted reminder configuration.
                                live_cache = await config.request("cache_reminder.inspect", {})
                                assert live_cache["activation"] == "on_start" and live_cache["timer_owner"] == "not_mounted"
                                assert live_cache["state"]["enabled"] is False
                                observation = live_cache["state"]["cache"]
                                assert observation["eligible"] and observation["estimated"]
                                assert observation["reason"] == "estimated_response_lifetime"
                                assert observation["endpoint_id"] == "fixture-offline" and observation["model_id"] == "offline"
                                assert observation["context_tokens"] == observation["prefix_tokens"] == 20
                                assert observation["tokens_source"] == "provider_usage"
                                assert observation["anchor_epoch"] and observation["response_returned_at"]
                                assert 0 < observation["anchor_remaining_ttl_seconds"] <= observation["anchor_ttl_seconds"]
                                policy = await cache_policy("/cache_policy")
                                assert policy["state"]["cache"]["anchor_epoch"] == observation["anchor_epoch"]
                                assert policy["state"]["cache"]["context_tokens"] == observation["context_tokens"]
                                assert policy["timer_owner"] == "not_mounted"
                                for command in (native_command, legacy_command):
                                    shown = await command("cache-reminder", "core", extra=("show",))
                                    assert shown["state"]["cache"]["anchor_epoch"] == observation["anchor_epoch"]
                                    assert shown["state"]["cache"]["context_tokens"] == 20
                                    assert shown["state"]["cache"]["anchor_remaining_ttl_seconds"] <= observation["anchor_remaining_ttl_seconds"]
                                assert len(seen) == 4
                                # The model settings writer is a real native lane.
                                # SIGTERM must retain the exact configuration route
                                # and finish its receipt before either listener closes.
                                with sqlite3.connect(db) as external:
                                    external.execute("BEGIN IMMEDIATE")
                                    configuring = asyncio.create_task(config.request("cache_reminder.configure", {"enabled": True}))
                                    await asyncio.sleep(0.2)
                                    if configuring.done():
                                        pytest.fail(f"held configuration settled prematurely: {configuring.exception()!r}")
                                    proc.terminate()
                                    await asyncio.sleep(0.1)
                                    external.rollback()
                                committed = await asyncio.wait_for(configuring, 15)
                                assert committed["state"]["enabled"] is True
                                assert committed["state"]["cache"]["anchor_epoch"] == observation["anchor_epoch"]
                                assert committed["state"]["cache"]["anchor_remaining_ttl_seconds"] <= observation["anchor_remaining_ttl_seconds"]
                                assert len(seen) == 4
                                closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                                assert closed["event"] == "closed" and closed["configuration_closed"], closed
                                assert closed["configuration_accepted"] == closed["configuration_delivered"] and not closed["configuration_failed"]
                            else:
                                assert (await send(first, "/quit"))[-1]["type"] == "done"
                                assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
                            assert await asyncio.wait_for(proc.wait(), 30) == 0
                            assert not config_path.exists()
                            return
                        if mode == "cli-socket-interrupt":
                            idle = await send(first, "/interrupt")
                            assert idle[-1]["type"] == "done" and "No active turn" in idle[0]["text"]
                            request = await first.send("/btw first question" if side_interrupt else "first question")
                            iterator = first.stream_response(request)
                            preview = await asyncio.wait_for(iterator.__anext__(), 30)
                            assert preview == {"type": "text_delta", "request_id": request, "text": "partial preview"}
                            assert socket_preview_sent.is_set() and not socket_preview_release.is_set()
                            # FIFO on a separate peer is preserved; its queued
                            # ordinary control cannot be skipped to steal a stop.
                            fifo = await connect()
                            pending = await fifo.send("/think")
                            late_stop = await fifo.send("/interrupt")
                            control = await connect()
                            accepted = await asyncio.wait_for(send(control, "/INTERRUPT"), 10)
                            assert accepted[-1]["type"] == "done"
                            assert "Interrupt requested" in accepted[0]["text"]
                            assert not socket_preview_release.is_set() and len(seen) == 1
                            # Physical provider terminal must still join before
                            # the interrupted turn can publish a durable closure.
                            socket_preview_release.set()
                            result = [frame async for frame in iterator]
                            assert result == [
                                {"type": "llm_error", "request_id": request, "error_text": "interrupted"},
                                {"type": "llm_done", "request_id": request, "finish_reason": "interrupted"},
                            ]
                            assert (await receive(fifo, pending))[-1]["type"] == "done"
                            no_active = await receive(fifo, late_stop)
                            assert "No active turn" in no_active[0]["text"]
                            recovered = await send(first, "second question")
                            assert recovered[-1]["type"] == "llm_done"
                            assert len(seen) == 2
                            assert "cancelled suffix" not in json.dumps(seen[1][1])
                            assert "second question" in json.dumps(seen[1][1])
                            if side_interrupt:
                                assert "first question" not in json.dumps(seen[1][1])
                            assert (await send(first, "/quit"))[-1]["type"] == "done"
                            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
                            assert await asyncio.wait_for(proc.wait(), 30) == 0
                            if side_interrupt:
                                checked = subprocess.check_output([str(root / "pal-native"), "check-checkpoint", "--runtime-root",str(tmp_path)], text=True)
                                assert checked == "checkpoint: authenticated\nsequence: 1\n"
                            return
                        if mode == "cli-socket-stream-failure":
                            request = await first.send("first question")
                            iterator = first.stream_response(request)
                            preview = await asyncio.wait_for(iterator.__anext__(), 30)
                            assert preview == {"type": "text_delta", "request_id": request, "text": "partial preview"}
                            assert socket_preview_sent.is_set() and not socket_preview_release.is_set()
                            socket_preview_release.set()
                            result = [frame async for frame in iterator]
                            assert result[-1]["type"] == "error" and result[-1]["request_id"] == request
                            assert not any(frame["type"] == "llm_done" for frame in result)
                            recovered = await send(first, "second question")
                            assert "".join(frame.get("text", "") for frame in recovered if frame["type"] == "text_delta") == "recovered answer"
                            assert recovered[-1]["type"] == "llm_done" and len(seen) == 2
                            assert all(body.get("stream") for _, body in seen)
                            usage = json.loads((await send(first, "/status"))[0]["text"])["usage"]["total"]
                            assert usage["request_count"] == 2 and usage["successful_request_count"] == 1
                            assert usage["failed_request_count"] == 1 and usage["failed_attempt_count"] == 1
                            assert usage["provider_response_count"] == 1
                            assert (await send(first, "/quit"))[-1]["type"] == "done"
                            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
                            assert await asyncio.wait_for(proc.wait(), 30) == 0
                            return
                        if mode in ("cli-socket-timeout", "cli-socket-stream-timeout"):
                            reader, writer = await asyncio.open_unix_connection(socket_path)
                            writer.transport.pause_reading()
                            writer.write(pack_socket_message({"type": "user_message", "request_id": "timeout",
                                                              "text": "first question"}))
                            await writer.drain()
                            try:
                                deadline = time.monotonic() + 10
                                while not seen and time.monotonic() < deadline:
                                    await asyncio.sleep(0.05)
                                assert len(seen) == 1
                                # A different peer receives its control
                                # result before the blocked output's timer.
                                await asyncio.sleep(0.2)
                                fast = await asyncio.wait_for(send(first, "/think"),
                                    15 if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" else 2)
                                assert fast[-1]["type"] == "done"
                                failure = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                                assert failure["event"] == "delivery_failed" and failure["accepted"]
                                assert failure["code"] == 7 and 0 <= failure["written"] < failure["total"]
                                if mode == "cli-socket-timeout":
                                    assert failure["written"] > 0
                                assert len(seen) == 1
                                streaming = mode == "cli-socket-stream-timeout"
                                assert bool(seen[0][1].get("stream")) == streaming
                                if streaming:
                                    # The partial accepted preview wave was
                                    # sealed with the terminal; the receipt
                                    # records its exact prior preview extent.
                                    assert failure["preview_bytes"] > 0
                                writer.transport.resume_reading()
                                partial = await asyncio.wait_for(reader.read(), 10)
                                assert len(partial) > 0
                                if not streaming:
                                    assert len(partial) <= failure["written"]
                            finally:
                                writer.close()
                                await writer.wait_closed()
                            assert (await send(first, "/quit"))[-1]["type"] == "done"
                            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
                            assert await asyncio.wait_for(proc.wait(), 30) == 0
                            assert not socket_path.exists()
                            return
                        second = await connect()
                        panel_peer = await connect()
                        control_panel = await send(panel_peer, "/control")
                        assert control_panel[-1]["type"] == "done"
                        assert_native_control_panel(json.loads(control_panel[0]["text"]), common=mode.startswith("cli-common"))
                        assert not seen
                        r1 = await first.send("first question")
                        assert await asyncio.to_thread(mailbox_entered.wait, 10)
                        r2 = await second.send("second question")
                        assert r1 == r2
                        await asyncio.sleep(0.05)
                        assert len(seen) == 1
                        observer = await connect()
                        status = await asyncio.wait_for(send(observer, "/STATUS"), 10)
                        assert status[-1]["type"] == "done"
                        snapshot = json.loads(status[0]["text"])
                        assert snapshot["activity"] == "in_turn (processing a turn)"
                        assert snapshot["active_turns"] == 1 and snapshot["queued_messages"] == 1
                        assert snapshot["queue_scope"] == "buffered_local_messages"
                        assert snapshot["endpoint"] == "fixture-offline" and snapshot["effort"] == "off"
                        assert snapshot["usage"]["scope"] == "joined_human_model_submissions"
                        assert snapshot["usage"]["total"]["request_count"] == 0
                        assert not mailbox_release.is_set() and len(seen) == 1
                        mailbox_release.set()
                        iterator = first.stream_response(r1)
                        preview = await asyncio.wait_for(iterator.__anext__(), 30)
                        assert preview == {"type": "text_delta", "request_id": r1, "text": "/"}
                        assert socket_preview_sent.is_set() and not socket_preview_release.is_set()
                        socket_preview_release.set()
                        async def rest():
                            return [preview, *[frame async for frame in iterator]]
                        one, two = await asyncio.gather(rest(), receive(second, r2))
                        assert "".join(frame.get("text", "") for frame in one if frame["type"] == "text_delta") == "/reset"
                        assert one[-1] == {"type": "llm_done", "request_id": r1, "finish_reason": "stop"}
                        assert "".join(frame.get("text", "") for frame in two if frame["type"] == "text_delta") == "private second answer"
                        advice = await send(first, "/model mirror-offline low")
                        assert "/confirm" in advice[0]["text"]
                        assert (await send(second, "/confirm"))[-1]["type"] == "error"
                        assert (await send(first, "/confirm"))[-1]["type"] == "error"
                        await send(first, "/model mirror-offline low")
                        selected = await send(first, "/confirm")
                        assert '"endpoint":"mirror-offline"' in selected[0]["text"]
                        status = await send(first, "/status")
                        snapshot = json.loads(status[0]["text"])
                        assert snapshot["activity"] == "idle" and snapshot["active_turns"] == 0
                        assert snapshot["endpoint"] == "mirror-offline" and snapshot["effort"] == "low"
                        assert snapshot["queued_messages"] == 0 and len(seen) == 2
                        usage = snapshot["usage"]
                        assert usage["total"]["successful_request_count"] == 2
                        assert usage["total"]["provider_response_count"] == 2
                        assert usage["total"]["input_tokens"] == 40 and usage["total"]["output_tokens"] == 8
                        assert usage["by_endpoint"][0]["endpoint_id"] == "fixture-offline"
                        changed = await send(first, "/think high")
                        assert changed[-1]["type"] == "done"
                        snapshot = json.loads((await send(first, "/status"))[0]["text"])
                        assert snapshot["effort"] == "high" and len(seen) == 2
                        offered = await send(first, "/reset")
                        confirmation = offered[0]["text"].splitlines()[-1]
                        assert confirmation.startswith("/reset confirm ")
                        assert (await send(second, confirmation))[-1]["type"] == "error"
                        assert (await send(first, confirmation))[-1]["type"] == "error"
                        # Unsupported attachment payload is a scoped error, not a model turn.
                        first.writer.write(pack_socket_message({"type": "user_message", "request_id": "attachment",
                                                                "text": "not submitted", "attachments": ["x"]}))
                        await first.writer.drain()
                        assert (await receive(first, "attachment"))[-1]["type"] == "error"
                        # A corrupt/incomplete local peer does not stop the host.
                        reader, writer = await asyncio.open_unix_connection(socket_path)
                        writer.write((16 * 1024 * 1024 + 1).to_bytes(4, "big"))
                        await writer.drain()
                        assert await asyncio.wait_for(reader.read(), 10) == b""
                        writer.close()
                        await writer.wait_closed()
                        # More than one administrative batch buffered before a real
                        # message must not strand the accepted message.
                        reader, writer = await asyncio.open_unix_connection(socket_path)
                        frames = [pack_socket_message({"type": "session_ready", "delivery_ack_v1": True})] * 20
                        frames += [pack_socket_message({"type": "user_message", "request_id": "third",
                                                       "text": "third question", "session_id": "external-only"})]
                        writer.write(b"".join(frames))
                        await writer.drain()
                        async def raw_reply(reader, request_id):
                            text = []
                            while True:
                                frame = await asyncio.wait_for(read_socket_message(reader), 30)
                                assert frame["request_id"] == request_id
                                if frame["type"] == "llm_done":
                                    return "".join(text)
                                assert frame["type"] == "text_delta", frame
                                text.append(frame["text"])
                        assert await raw_reply(reader, "third") == "private third answer"
                        writer.close()
                        await writer.wait_closed()
                        assert len(seen) == 3 and all(not body.get("tools") for _, body in seen)
                        assert "external-only" not in json.dumps(seen)
                        assert "first question" in json.dumps(seen[2]) and "third question" in json.dumps(seen[2])
                        # A peer that disconnects during an already submitted
                        # model request must not cause a resend or delivery to
                        # a different peer; History still owns the durable turn.
                        departed = await connect()
                        await departed.send("fourth question")
                        assert await asyncio.to_thread(socket_disconnected_entered.wait, 10)
                        await departed.aclose()
                        socket_disconnected_release.set()
                        failure = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                        # If the preview already hit the disconnected peer,
                        # its physical receipt precedes terminal refusal.
                        if failure["event"] == "presentation_failed":
                            assert failure["accepted"] and failure["written"] < failure["total"]
                            failure = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                            assert not failure["accepted"]
                        else:
                            assert failure["accepted"] and failure["written"] < failure["total"]
                        assert failure["event"] == "delivery_failed", failure
                        assert (await send(second, "/think"))[-1]["type"] == "done"
                        assert len(seen) == 4
                        # Exercise physical write backpressure with an actual
                        # large response. Do not start the TTY reader until the
                        # native owner has had a chance to fill the socket.
                        reader, writer = await asyncio.open_unix_connection(socket_path)
                        writer.transport.pause_reading()
                        writer.write(pack_socket_message({"type": "user_message", "request_id": "large",
                                                          "text": "fifth question"}))
                        await writer.drain()
                        deadline = time.monotonic() + 10
                        while len(seen) < 5 and time.monotonic() < deadline:
                            await asyncio.sleep(0.05)
                        assert len(seen) == 5
                        await asyncio.sleep(0.3)
                        # The first peer is still not reading. Its accepted
                        # outbox is independent of the next human operation.
                        fast = await asyncio.wait_for(send(second, "/think"),
                            15 if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" else 2)
                        assert fast[-1]["type"] == "done"
                        proc.send_signal(signal.SIGTERM)
                        writer.transport.resume_reading()
                        assert await raw_reply(reader, "large") == "x" * (512 * 1024)
                        writer.close()
                        await writer.wait_closed()
                        assert "durable undeliverable reply" in json.dumps(seen[4])
                        assert len(seen) == 5 and all(body.get("stream") for _, body in seen)
                        assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
                        assert await asyncio.wait_for(proc.wait(), 30) == 0
                        assert not socket_path.exists()
                    finally:
                        mailbox_release.set()
                        socket_disconnected_release.set()
                        socket_preview_release.set()
                        for session in sessions:
                            await session.aclose()
                        if proc.returncode is None:
                            proc.kill()
                            await proc.wait()
                        stderr = await stderr_task
                        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" or proc.returncode != 0:
                            print(stderr.decode(errors="replace"))

                asyncio.run(exercise())
                if configured_channel:
                    assert channel_rows() == configured_before
                    assert not socket_path.exists() and not secondary_path.exists()

                from pal.packages.process import runtime_lease
                with runtime_lease(tmp_path):
                    assert (tmp_path / "packages" / ".runtime.lock").is_file()
                if mode in ("cli-common-resident", "cli-common-compact-switch", "cli-common-compact-profile", "cli-common-reset", "cli-common-refresh", "cli-common-preview", "cli-common-side", "cli-common-config", "cli-common-unselected"):
                    assert not socket_path.exists()
                    config_path = tmp_path / "data" / "control" / "config.sock"
                    assert not config_path.exists()
                    if mode == "cli-common-config":
                        config_path.write_text("preserve config path")
                        blocked = subprocess.run(command, capture_output=True, text=True, timeout=30, env=env)
                        assert blocked.returncode == 1
                        assert json.loads(blocked.stdout.splitlines()[0]) == {"event": "error", "stage": "common_configuration_socket_start"}
                        assert config_path.read_text() == "preserve config path" and not socket_path.exists()
                        config_path.unlink()
                    return
                # Never remove an existing path, even a regular file, on bind refusal.
                config_path = tmp_path / "data" / "control" / "config.sock"
                config_path.write_text("do not replace config")
                blocked = subprocess.run(command, capture_output=True, text=True, timeout=30, env=env)
                assert blocked.returncode == 1
                assert json.loads(blocked.stdout.splitlines()[0]) == {"event": "error", "stage": "configuration_socket"}
                assert config_path.read_text() == "do not replace config" and not socket_path.exists()
                config_path.unlink()
                socket_path.write_text("do not replace")
                blocked = subprocess.run(command, capture_output=True, text=True, timeout=30, env=env)
                assert blocked.returncode == 1
                assert json.loads(blocked.stdout.splitlines()[0]) == {"event": "error", "stage": "socket", "hub_stage": 2}
                assert socket_path.read_text() == "do not replace"
                return
            if mode == "cli-mailbox":
                env = {**os.environ, "PYTHONHOME": "/pal-fixture-no-python",
                       "PYTHONPATH": "/pal-fixture-no-python", "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key"}
                invocation = command
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    invocation = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
                # Under Memcheck allow the real local model request to
                # remain open long enough to fill the mailbox.
                configuration.write_text(configuration.read_text().replace("request_timeout_seconds=3", "request_timeout_seconds=15"))
                proc = subprocess.Popen(invocation, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, env=env)
                try:
                    assert select.select([proc.stdout], [], [], 30)[0], "native ready was not emitted"
                    ready = json.loads(proc.stdout.readline())
                    assert ready["event"] == "ready"
                    proc.stdin.write(b"first question\n")
                    proc.stdin.flush()
                    assert mailbox_entered.wait(30), "actual first provider request did not arrive"
                    # The producer must be able to enqueue while the
                    # provider holds its response. Fill the bounded input
                    # buffer, not the business owner; all blank lines will
                    # be skipped by the ordinary stdin contract.
                    fd = proc.stdin.fileno()
                    os.set_blocking(fd, False)
                    import fcntl
                    capacity = fcntl.fcntl(fd, fcntl.F_GETPIPE_SZ) if hasattr(fcntl, "F_GETPIPE_SZ") else 64 * 1024
                    payload = b"\n" * (4 * 1024 * 1024)
                    accepted = 0
                    deadline = time.monotonic() + 5
                    while accepted < len(payload) and time.monotonic() < deadline:
                        try:
                            accepted += os.write(fd, payload[accepted:accepted + 64 * 1024])
                        except BlockingIOError:
                            if not select.select([], [fd], [], 0.25)[1]:
                                break
                    assert accepted > capacity + 128 * 1024, (accepted, capacity)
                    assert accepted < len(payload), "unbounded input buffer admitted all bytes while busy"
                    assert len(seen) == 1
                    mailbox_release.set()
                    os.set_blocking(fd, True)
                    proc.stdin.write(b"second question\r\n/think\n/quit")
                    proc.stdin.close()
                    proc.stdin = None
                    stdout, stderr = proc.communicate(timeout=60)
                    assert proc.returncode == 0, (stdout, stderr, accepted)
                    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                        print(stderr.decode())
                    events = [json.loads(line) for line in stdout.splitlines()]
                    assert [item["event"] for item in events] == ["reply", "reply", "effort_view", "closed"], events
                    assert events[0]["checkpoint"] == 1 and events[1]["checkpoint"] == 2
                    assert len(seen) == 2
                    assert "first question" in json.dumps(seen[0][1])
                    assert "second question" in json.dumps(seen[1][1])
                    assert "/think" not in json.dumps(seen) and "/quit" not in json.dumps(seen)
                finally:
                    mailbox_release.set()
                    if proc.poll() is None:
                        proc.kill()
                        proc.wait(timeout=10)
                    for stream in (proc.stdin, proc.stdout, proc.stderr):
                        if stream is not None:
                            stream.close()

                # Regular-file ingress uses the libuv fs receipt path;
                # an unterminated final line is still one valid turn.
                input_file = tmp_path / "human-input.txt"
                input_file.write_text("\n" * 8191 + "汉字 third question")
                with input_file.open("rb") as obj:
                    result = subprocess.run(invocation, stdin=obj, capture_output=True, timeout=60, env=env)
                assert result.returncode == 0, (result.stdout, result.stderr)
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    print(result.stderr.decode())
                events = [json.loads(line) for line in result.stdout.splitlines()]
                assert [item["event"] for item in events] == ["ready", "reply", "closed"], events
                assert events[1]["checkpoint"] == 3 and len(seen) == 3
                assert "汉字 third question" in json.dumps(seen[-1][1], ensure_ascii=False)
                # /quit can close while the next file read is admitted.
                input_file.write_text("/quit\n" + "\n" * 1024 * 1024)
                with input_file.open("rb") as obj:
                    result = subprocess.run(invocation, stdin=obj, capture_output=True, timeout=60, env=env)
                assert result.returncode == 0, (result.stdout, result.stderr)
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    print(result.stderr.decode())
                assert [json.loads(line)["event"] for line in result.stdout.splitlines()] == ["ready", "closed"]
                assert len(seen) == 3

                # Real TTY ingress restores the inherited descriptor's
                # status flags and joins the poll handle at /quit.
                import pty
                master, slave = pty.openpty()
                try:
                    original_flags = fcntl.fcntl(slave, fcntl.F_GETFL)
                    os.write(master, b"/think\n/quit\n")
                    result = subprocess.run(invocation, stdin=slave, capture_output=True, timeout=60, env=env)
                    assert result.returncode == 0, (result.stdout, result.stderr)
                    assert fcntl.fcntl(slave, fcntl.F_GETFL) == original_flags
                    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                        print(result.stderr.decode())
                    assert [json.loads(line)["event"] for line in result.stdout.splitlines()] == ["ready", "effort_view", "closed"]
                    assert len(seen) == 3
                finally:
                    os.close(slave)
                    os.close(master)

                # Read errors and malformed lines are ordered behind
                # already complete input, not reported as empty messages.
                for bad in (b"/think\n\xff\n", b"/think\nbad\0line\n"):
                    result = subprocess.run(invocation, input=bad, capture_output=True, timeout=60, env=env)
                    assert result.returncode == 1, (result.stdout, result.stderr)
                    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                        print(result.stderr.decode())
                    events = [json.loads(line) for line in result.stdout.splitlines()]
                    assert [item["event"] for item in events] == ["ready", "effort_view", "error"], events
                    assert events[-1]["stage"] == "stdin" and len(seen) == 3
                result = subprocess.run(invocation, stdin=subprocess.DEVNULL, capture_output=True, timeout=60, env=env)
                assert result.returncode == 0, (result.stdout, result.stderr)
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    print(result.stderr.decode())
                assert [json.loads(line)["event"] for line in result.stdout.splitlines()] == ["ready", "closed"]
                assert len(seen) == 3
                return
            if mode == "cli-reset":
                subprocess.run([driver, "--seed-passive", tmp_path], check=True, timeout=10)
                invocation = command
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    invocation = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
                env = {**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python",
                       "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key"}
                process = _interactive_dialogue(invocation, env, stderr_path)
                calendar = tmp_path / "data/conversation-history"
                backup = tmp_path / "private-calendar-backup"
                def receive(kind):
                    assert select.select([process.stdout], [], [], 30)[0], (kind, stderr_path.read_text(errors="replace")[-4000:])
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
                    assert receive("ready")["checkpoint"] == 1
                    offered = send("/reset", "reset_confirmation")
                    assert offered["checkpoint"] == 1 and offered["expires_in"] == 60
                    token = offered["request_id"]
                    assert send("/reset", "reset_confirmation")["request_id"] == token
                    assert send("/reset confirm wrong", "refused")["reason"] == "no_confirmation"
                    assert send("/confirm", "refused")["reason"] == "no_confirmation"
                    assert send("/reset confirm " + token, "refused")["reason"] == "no_confirmation"
                    assert not seen
                    reply = send("first question", "reply")
                    assert reply["text"] == "/reset" and reply["checkpoint"] == 2
                    # Provider output is merely text, never a reset request.
                    assert send("/reset confirm " + token, "refused")["reason"] == "no_confirmation"
                    update_identity_profile(db)
                    offered = send("/reset", "reset_confirmation")
                    assert offered["checkpoint"] == 2 and offered["request_id"] != token
                    token = offered["request_id"]
                    reset = send("/reset CONFIRM " + token, "reset")
                    assert reset == {"event": "reset", "ready": True, "published": True, "already_empty": False, "checkpoint": 3}
                    subprocess.run([driver, "--verify-empty-passive", tmp_path, "3"], check=True, timeout=10)
                    assert send("/reset confirm " + token, "refused")["reason"] == "no_confirmation"
                    assert send("second question", "reply")["checkpoint"] == 4
                    assert len(seen) == 2
                    # A real post-commit calendar failure is reported as
                    # durable reset plus unresolved publication, not success
                    # or a purported rollback of the already committed head.
                    calendar.rename(backup)
                    calendar.write_text("private fixture obstruction")
                    offered = send("/reset", "reset_confirmation")
                    failed = send("/reset confirm " + offered["request_id"], "reset_failed")
                    assert failed["checkpoint"] == 5 and failed["published"] and not failed["ready"]
                    assert failed["save_code"] == 0 and failed["archive_stage"] != 0
                    process.stdin.close()
                    assert process.wait(timeout=30) == 1, stderr_path.read_text(errors="replace")
                    stderr = stderr_path.read_text(errors="replace")
                    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                        print(stderr)
                    subprocess.run([driver, "--verify-empty-passive", tmp_path, "5"], check=True, timeout=10)
                finally:
                    if process.poll() is None:
                        process.terminate()
                        process.wait(timeout=10)
                    if backup.exists():
                        calendar.unlink()
                        backup.rename(calendar)
                resumed = invoke("third question\n/quit\n")
                assert resumed[0]["restored"] and resumed[0]["checkpoint"] == 5
                assert resumed[1] == {"event": "reply", "text": "private third answer", "checkpoint": 6}
                assert len(seen) == 3 and all(not body.get("tools") for _, body in seen)
                wires = [json.dumps(body) for _, body in seen]
                assert "Original Pal" in wires[0] and all("Updated Pal" in wire for wire in wires[1:])
                assert "first question" not in wires[1] and "first question" not in wires[2] and "second question" not in wires[2]
                assert "private checklist note" in wires[0] and all("private checklist note" not in wire for wire in wires[1:])
                assert all(wire.count(REPOSITORY_WORK_GUIDANCE) == 1 for wire in wires)
                assert not list((tmp_path / "data/core/history-outbox").glob("*.json"))
                rows = [json.loads(line) for file in calendar.glob("*.jsonl") for line in file.read_text().splitlines()]
                messages = [row for row in rows if row["type"] == "message"]
                assert len(messages) == 4 and len({row["message_id"] for row in messages}) == 4
                assert sum("first question" in json.dumps(row) for row in messages) == 1
                assert sum("second question" in json.dumps(row) for row in messages) == 1
                return
            if mode.startswith("cli-passive"):
                populated = mode == "cli-passive"
                fresh = mode == "cli-passive-fresh"
                base = 0 if fresh else 1
                verify = "--verify-passive" if populated else "--verify-empty-passive"
                if populated:
                    # This is an explicit owner graph declaration, never a
                    # disk-derived roster or per-request compatibility mode.
                    for invalid in ([], ["checklist"], ["memory", "memory"], ["memory", "missing"],
                                    ["memory", {"id": "checklist"}], "memory"):
                        manifest.write_text(json.dumps({**spec, "modules": invalid}))
                        assert invoke("", 1) == [{"event": "error", "stage": "deployment"}]
                    manifest.write_text(json.dumps(spec))
                    # Create a current authenticated private multi-module
                    # checkpoint with a nonempty passive plan.
                    subprocess.run([driver, "--seed-passive", tmp_path], check=True, timeout=10)
                    legacy_spec = {key: value for key, value in spec.items() if key != "modules"}
                    legacy_spec["schema"] = "pal.native.dialogue.v2"
                    manifest.write_text(json.dumps(legacy_spec))
                    refusal = invoke("", 1)
                    assert refusal[-1]["stage"] == "restore"
                    subprocess.run([driver, verify, tmp_path, "1"], check=True, timeout=10)
                    manifest.write_text(json.dumps(spec))
                elif not fresh:
                    # The existing authenticated Checklist-addition upgrade is
                    # explicitly selected by this new deployment's roster.
                    subprocess.run([driver, "--seed-memory", tmp_path], check=True, timeout=10)
                assert not seen
                first = invoke("first question\n/compact\n/quit\n")
                assert [event["event"] for event in first] == ["ready", "reply", "compacted", "closed"], first
                assert first[0]["restored"] == (not fresh) and first[0]["checkpoint"] == base
                assert first[1]["checkpoint"] == base + 1 and first[2]["checkpoint"] == base + 2
                subprocess.run([driver, verify, tmp_path, str(base + 2)], check=True, timeout=10)
                # Restore order originates in the native declaration and
                # cannot be changed by reordering the input roster.
                manifest.write_text(json.dumps({**spec, "modules": ["checklist", "memory"]}))
                second = invoke("second question\n/quit\n")
                assert [event["event"] for event in second] == ["ready", "reply", "closed"], second
                assert second[0]["restored"] and second[0]["checkpoint"] == base + 2
                assert second[1]["checkpoint"] == base + 3
                subprocess.run([driver, verify, tmp_path, str(base + 3)], check=True, timeout=10)
                assert len(seen) == 3 and authorizations == ["Bearer private-fixture-key"] * 3
                assert all(not body.get("tools") and "Original Pal" in json.dumps(body) for _, body in seen)
                assert all(json.dumps(body).count(REPOSITORY_WORK_GUIDANCE) == 1 for _, body in seen)
                # The mounted checklist owner contributes only its
                # authored active steps through the established history
                # fact. Completed steps and local owner fields stay out.
                for _, body in seen:
                    wire = json.dumps(body)
                    assert wire.count("private checklist note") == int(populated)
                    assert wire.count("second note") == int(populated)
                    assert "completed private note" not in wire
                    assert "checklist_active" not in wire
                return
            if mode == "cli-model-refresh":
                # A live independent resident consumes the real model lane
                # refresh receipt. No model response can invoke this command.
                declared_spec = {key: value for key, value in spec.items() if key != "selections"}
                declared_spec.update(schema="pal.native.dialogue.v4", modules=["memory"],
                                     transport={"ca": "", "direct": True})
                manifest.write_text(json.dumps(declared_spec))
                declaration = {"native_model": {"assembly": "default_assembly", "common_strategy": "common_strategies",
                                                "replay_contract": "fixture:refresh", "options": {}}}
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE llm_endpoints SET capabilities_blob=?", (json.dumps(declaration),))
                env = {**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python",
                       "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key"}
                invocation = command
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    invocation = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
                process = _interactive_dialogue(invocation, env, stderr_path)
                def receive(kind):
                    assert select.select([process.stdout], [], [], 30)[0], (kind, stderr_path.read_text(errors="replace")[-4000:])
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
                    assert receive("ready")["endpoint"] == "fixture-offline"
                    assert send("first question", "reply")["text"] == "/model refresh"
                    assert send("/model mirror-offline low", "advice")["confirmable"]
                    new_declaration = {"native_model": {"assembly": "deepseek_assembly", "common_strategy": "common_strategies",
                                                        "replay_contract": "fixture:third", "options": {}}}
                    with sqlite3.connect(db) as connection:
                        connection.execute("INSERT INTO llm_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                            ("deepseek-deepseek-v4-pro","deepseek","deepseek-v4-pro",None,"anthropic_messages","http",
                             f"http://127.0.0.1:{server.server_port}/v1","api_key_ref","PAL_SYNTHETIC_HOST_KEY",4096,64,
                             '["off","low","high"]',"off",0,1,0,'["text"]','["text"]',2,1,json.dumps(new_declaration),None))
                    # The new row cannot be materialized through an
                    # unregistered SO. Old generation survives the refusal.
                    refused = send("/model refresh", "model_refresh_failed")
                    assert refused["generation"] == 1 and refused["ready"] and not refused["published"]
                    assert refused["policy_code"] == 4 and refused["refused"] == "deepseek-deepseek-v4-pro"
                    assert send("/confirm", "refused")["reason"] == "no_confirmation"
                    assert len(send("/model", "models")["entries"]) == 2
                    # Admit the actual additional shape and assembly from
                    # the changed trusted manifest, without restarting.
                    expanded = {**declared_spec,
                                "shapes": declared_spec["shapes"] + [artifact("anthropic_messages")],
                                "assemblies": declared_spec["assemblies"] + [artifact("deepseek_assembly")]}
                    manifest.write_text(json.dumps(expanded))
                    refreshed = send("/refresh_llm_endpoint", "model_refreshed")
                    assert refreshed["generation"] == 2 and refreshed["ready"] and refreshed["published"]
                    assert refreshed["added"] == ["deepseek-deepseek-v4-pro"] and refreshed["endpoint"] == "fixture-offline"
                    assert refreshed["effort"] == "off" and refreshed["transports_retired"]
                    assert {entry["endpoint"] for entry in send("/model", "models")["entries"]} == {
                        "fixture-offline", "mirror-offline", "deepseek-deepseek-v4-pro"}
                    # Active model removal is not an implicit handoff.
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE llm_endpoints SET enabled=0 WHERE endpoint_id='fixture-offline'")
                    refused = send("/REFRESH_LLM_ENDPOINTS@Pal", "model_refresh_failed")
                    assert refused["catalogue_code"] == 3 and refused["ready"] and refused["generation"] == 2
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE llm_endpoints SET enabled=1 WHERE endpoint_id='fixture-offline'")
                        changed = {"native_model": {**declaration["native_model"], "replay_contract": "fixture:incompatible"}}
                        connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id='fixture-offline'", (json.dumps(changed),))
                    refused = send("/model refresh", "model_refresh_failed")
                    assert refused["catalogue_code"] == 3 and not refused["published"] and refused["ready"] and refused["generation"] == 2
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id='fixture-offline'", (json.dumps(declaration),))
                    manifest.write_text(json.dumps({**expanded, "modules": ["memory", "checklist"]}))
                    assert send("/model refresh", "model_refresh_refused")["source_code"] == 2
                    manifest.unlink()
                    os.mkfifo(manifest)
                    assert send("/model refresh", "model_refresh_refused")["source_code"] == 1
                    manifest.unlink()
                    manifest.write_text(json.dumps(expanded))
                    assert send("second question", "reply")["checkpoint"] == 2
                    with sqlite3.connect(db) as connection:
                        before = connection.execute("SELECT * FROM pal_runtime_settings ORDER BY setting_key").fetchall()
                    target = send("/model mirror-offline", "effort_view")
                    assert len(target["entries"]) == 1
                    assert target["entries"][0]["endpoint"] == "mirror-offline"
                    assert target["entries"][0]["levels"] == ["off", "low", "high"]
                    assert target["entries"][0]["level"] == "off"
                    assert send("/model missing-target", "refused")["reason"] == "unknown_endpoint"
                    assert send("/confirm", "refused")["reason"] == "no_confirmation"
                    assert send("/llm_refresh extra", "refused")["reason"] == "unknown_command"
                    with sqlite3.connect(db) as connection:
                        assert connection.execute("SELECT * FROM pal_runtime_settings ORDER BY setting_key").fetchall() == before
                    assert len(seen) == 2
                    assert send("/model mirror-offline low", "advice")["confirmable"]
                    assert send("/confirm", "selected")["endpoint"] == "mirror-offline"
                    assert send("/think high", "effort")["level"] == "high"
                    assert send("/llm_refresh", "model_refreshed")["generation"] == 3
                    assert send("third question", "reply")["checkpoint"] == 3
                    assert len(seen) == 3 and seen[0][1]["messages"][0] == seen[1][1]["messages"][0]
                    assert seen[2][1]["reasoning_effort"] == "high"
                    # An external settings edit cannot get a new model by
                    # refreshing. No generation is published; readiness is
                    # explicitly lost until the host is re-opened knowingly.
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE pal_runtime_settings SET setting_value='fixture-offline' WHERE setting_key='active_llm_endpoint_id'")
                    failed = send("/model refresh", "model_refresh_failed")
                    assert failed["code"] == 3 and failed["generation"] == 3 and not failed["ready"] and not failed["published"]
                    process.stdin.close()
                    assert process.wait(timeout=30) == 1, stderr_path.read_text(errors="replace")
                    stderr = stderr_path.read_text(errors="replace")
                    if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                        print(stderr)
                    assert len(seen) == 3
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait(timeout=10)
                return
            if mode == "cli-declared-models":
                # No provider-specific strategy inference in the bootstrap.
                # A legacy row without a trusted logical declaration is
                # refused even though all default images exist on disk.
                declared_spec = {key: value for key, value in spec.items() if key != "selections"}
                declared_spec.update(schema="pal.native.dialogue.v4", modules=["memory"],
                                     transport={"ca": "", "direct": True})
                manifest.write_text(json.dumps(declared_spec))
                rejected = invoke("", 1)
                assert rejected[-1]["stage"] == "catalogue" and rejected[-1]["policy_code"] == 4
                assert not seen
                declaration = {"native_model": {"assembly": "default_assembly", "common_strategy": "common_strategies",
                                                "replay_contract": "fixture:declared", "options": {}}}
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE llm_endpoints SET capabilities_blob=?", (json.dumps(declaration),))
                # A logical identity which is not present in the trusted
                # registry cannot become an executable path or default.
                unknown = {"native_model": {**declaration["native_model"], "assembly": "unregistered_assembly"}}
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE llm_endpoints SET capabilities_blob=? WHERE endpoint_id='mirror-offline'", (json.dumps(unknown),))
                refused = invoke("", 1)
                assert refused[-1]["policy_code"] == 4 and refused[-1]["refused"] == "mirror-offline"
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE llm_endpoints SET capabilities_blob=?", (json.dumps(declaration),))
                # Mixing explicit and declared authority is never a fallback.
                manifest.write_text(json.dumps({**declared_spec, "selections": spec["selections"]}))
                assert invoke("", 1)[-1] == {"event": "error", "stage": "deployment"}
                # Warm checkpoint made with the existing explicit mode.
                manifest.write_text(json.dumps(spec))
                first = invoke("first question\n/quit\n")
                assert first[1]["event"] == "reply" and first[1]["checkpoint"] == 1
                manifest.write_text(json.dumps(declared_spec))
                resumed = invoke("second question\n/model mirror-offline low\n/confirm\n/think high\nthird question\n/quit\n")
                assert resumed[0]["restored"] and resumed[0]["checkpoint"] == 1
                assert [event["event"] for event in resumed] == ["ready", "reply", "advice", "selected", "effort", "reply", "closed"], resumed
                assert resumed[3]["endpoint"] == "mirror-offline" and resumed[4]["level"] == "high"
                assert resumed[5]["checkpoint"] == 3
                assert len(seen) == 3 and seen[0][1]["messages"][0] == seen[1][1]["messages"][0]
                assert "first question" in json.dumps(seen[1]) and "third question" in json.dumps(seen[2])
                assert seen[2][1]["reasoning_effort"] == "high"
                return
            if mode == "cli-guidance-upgrade":
                # Produce an actual warm checkpoint without the newly
                # declared built-in author. No synthetic preamble edit.
                old_spec = {**spec, "schema": "pal.native.dialogue.v1", "system": "Old fixed profile"}
                manifest.write_text(json.dumps(old_spec))
                first = invoke("first question\n/quit\n")
                assert [event["event"] for event in first] == ["ready", "reply", "closed"]
                manifest.write_text(json.dumps(spec))
                upgraded = invoke("second question\n/compact\nthird question\n/quit\n")
                assert [event["event"] for event in upgraded] == ["ready", "reply", "compacted", "reply", "closed"], upgraded
                assert upgraded[0]["restored"] and upgraded[0]["checkpoint"] == 1
                assert upgraded[3]["checkpoint"] == 4
                assert len(seen) == 4
                wires = [json.dumps(body) for _, body in seen]
                assert [wire.count(REPOSITORY_WORK_GUIDANCE) for wire in wires] == [0, 0, 0, 1]
                for policy in CORE_SYSTEM_INSTRUCTIONS:
                    expected = json.dumps(policy)[1:-1]
                    assert [wire.count(expected) for wire in wires] == [0, 0, 0, 1]
                assert seen[0][1]["messages"][0] == seen[1][1]["messages"][0]
                assert "Old fixed profile" in wires[1] and "Old fixed profile" not in wires[3]
                assert "Original Pal" in wires[3]
                return
            if mode == "cli-profile":
                # An invalid native persisted profile is rejected before
                # the owning dialogue or its model request is opened.
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE pal_personas SET core_policy='invalid'")
                assert invoke("", 1)[-1] == {"event": "error", "stage": "identity_profile"}
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE pal_personas SET core_policy=?", ('["Verify facts."]',))
                first = invoke("/model mirror-offline off\n/confirm\nfirst question\n/compact\nsecond question\n/compact\n/quit\n")
                assert [event["event"] for event in first] == ["ready", "advice", "selected", "reply", "compact_failed", "reply", "compacted", "closed"], first
                assert first[3]["checkpoint"] == 1 and first[5]["checkpoint"] == 2
                assert not first[4]["installed"] and first[4]["ready"]
                assert first[6]["checkpoint"] == 3
                # Change the database after the durable compact but before
                # the very first generation of the committed new epoch.
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE pal_personas SET display_name='Later Pal',language='later'")
                    connection.execute("UPDATE user_preferences SET style_preference='later'")
                second = invoke("third question\nfourth question\n/model fixture-offline off\n/confirm\n/compact\n/quit\n")
                assert second[0]["restored"] and second[0]["checkpoint"] == 3
                assert second[1]["checkpoint"] == 4 and second[2]["checkpoint"] == 5
                # A broken pending identity is irrelevant to a direct
                # compatible switch on the committed warm preamble.
                assert [event["event"] for event in second] == ["ready", "reply", "reply", "advice", "selected", "refused", "closed"], second
                assert second[3]["confirmable"] and second[4]["endpoint"] == "fixture-offline"
                assert second[5]["reason"] == "identity_profile"
                assert len(seen) == 6 and all(not body.get("tools") for _, body in seen)
                wires = [json.dumps(body) for _, body in seen]
                assert all("Original Pal" in wire and "Updated Pal" not in wire and "Communication style: concise" in wire for wire in wires[:4])
                assert all("Updated Pal" in wire and "Original Pal" not in wire and "Later Pal" not in wire and "Communication style: detailed" in wire for wire in wires[4:])
                assert all("Portable profile history." in wire for wire in wires[4:])
                assert all("favorite: tea" in wire and "Verify facts." in wire for wire in wires)
                assert all(wire.count(REPOSITORY_WORK_GUIDANCE) == 1 for wire in wires)
                assert not list((tmp_path / "data/core/history-outbox").glob("*.json"))
                return
            if mode == "cli-compact":
                log_root = tmp_path / "compact-debug"
                log_path = log_root / "pal.log"
                monkeypatch.setenv("PAL_LOG_ROOT", str(log_root))
                # Explicit compaction uses the same opt-in semantic sink as
                # an ordinary turn. Even a rejected candidate is an observed
                # provider response; do not mistake it for an installed cut.
                first = invoke("/compact\nfirst question\n/log start\n/compact\n/compact\n/log end\n/status\n/quit\n")
                assert [event["enabled"] for event in first if event["event"] == "log_state"] == [True, False]
                first = [event for event in first if event["event"] != "log_state"]
                logged = log_path.read_text()
                lines = logged.splitlines()
                requests = [json.loads(lines[i + 1]) for i, line in enumerate(lines) if line == "=== PAL PROMPT DEBUG ==="]
                outcomes = [json.loads(lines[i + 1]) for i, line in enumerate(lines) if line == "=== PAL LLM OUTCOME ==="]
                assert len(requests) == len(outcomes) == 2
                assert [r["response_id"] for r in requests] == [r["response_id"] for r in outcomes]
                assert len({r["response_id"] for r in requests}) == 2
                assert all(r["submission_extent"] == 2 for r in outcomes)
                assert all("Produce a bounded continuity checkpoint" in json.dumps(r) for r in requests)
                assert "first question" in logged and "private-fixture-key" not in logged
                assert log_path.stat().st_mode & 0o777 == 0o600
                assert [event["event"] for event in first] == ["ready", "compact_refused", "reply", "compact_failed", "compacted", "status", "closed"], first
                assert first[2]["checkpoint"] == 1
                assert first[3]["ready"] and not first[3]["installed"] and first[3]["checkpoint"] is None
                assert "candidate_code" in first[3] and first[3]["extent"] == 2
                assert isinstance(first[3].get("candidate_diagnostic"), str) and first[3]["candidate_diagnostic"]
                assert first[4]["installed"] and first[4]["ready"] and first[4]["checkpoint"] == 2
                usage = first[5]["usage"]
                assert usage["scope"] == "joined_human_model_submissions"
                assert usage["total"]["successful_request_count"] == 3
                assert usage["total"]["provider_response_count"] == 3
                assert usage["total"]["input_tokens"] == 60 and usage["total"]["output_tokens"] == 12
                # A refused diagnostic destination must not refuse the
                # compact, change its extent or interfere with recovery.
                saved = log_root / "saved.log"
                log_path.rename(saved)
                log_path.symlink_to(saved)
                second = invoke("/compact\nsecond question\n/log start\n/compact\n/log end\n/quit\n")
                assert [event["enabled"] for event in second if event["event"] == "log_state"] == [True, False]
                diagnostics = [event for event in second if event["event"] == "prompt_log_failed"]
                assert diagnostics == [{"event": "prompt_log_failed", "diagnostic_only": True, "diagnostic_code": 3}]
                assert saved.read_text() == logged
                second = [event for event in second if event["event"] not in ("log_state", "prompt_log_failed")]
                assert [event["event"] for event in second] == ["ready", "compact_refused", "reply", "compacted", "closed"], second
                assert second[0]["restored"] and second[0]["checkpoint"] == 2
                assert second[2] == {"event": "reply", "text": "private second answer", "checkpoint": 3}
                assert second[3]["installed"] and second[3]["checkpoint"] == 4
                third = invoke("third question\n/quit\n")
                assert third[0]["restored"] and third[0]["checkpoint"] == 4
                assert third[1] == {"event": "reply", "text": "private third answer", "checkpoint": 5}
                assert len(seen) == 6 and authorizations == ["Bearer private-fixture-key"] * 6
                assert all(path == "/v1/chat/completions" and not body.get("tools") for path, body in seen)
                def rows(body):
                    return [(row["role"], row["content"] if isinstance(row["content"], str) else
                             "".join(part["text"] for part in row["content"] if part["type"] == "text")) for row in body["messages"]]
                original, failed, compacted, resumed, compact_again, resumed_again = [rows(body) for _, body in seen]
                assert failed == compacted and failed[:len(original)] == original
                assert failed[len(original)] == ("assistant", "private first answer")
                assert failed[-1][0] == "user" and "Produce a bounded continuity checkpoint" in failed[-1][1]
                assert resumed[0] == original[0]
                assert sum(text.count("Private fixture dialogue was summarized.") for _, text in resumed) == 1
                assert "second question" in resumed[-1][1] and not any("first question" in text for _, text in resumed)
                assert sum(text.count("Private fixture dialogue was summarized.") for _, text in compact_again) == 1
                assert "second question" in str(compact_again) and "private second answer" in str(compact_again)
                assert sum(text.count("Both fixture questions were summarized.") for _, text in resumed_again) == 1
                assert "Private fixture dialogue was summarized." not in str(resumed_again) and "second question" not in str(resumed_again)
                assert not list((tmp_path / "data/core/history-outbox").glob("*.json"))
                archive_files = list((tmp_path / "data/conversation-history").glob("*.jsonl"))
                rows = [json.loads(line) for file in archive_files for line in file.read_text().splitlines()]
                messages = [row for row in rows if row["type"] == "message"]
                assert len(messages) == len({row["message_id"] for row in messages}) == 4
                return
            manifest.write_text("{}")
            assert invoke("", 1)[-1] == {"event": "error", "stage": "deployment"}
            manifest.write_text(json.dumps(spec))
            valid_config = configuration.read_text()
            configuration.write_text("[llm\n")
            rejected = invoke("", 1)[-1]
            assert rejected["event"] == "error" and rejected["stage"] == "configuration"
            assert rejected["config_code"] == 0 and rejected["load_code"] == 3 and rejected["line"] > 0
            configuration.write_text(valid_config + "compaction_timeout_seconds=0\n")
            before = {str(path.relative_to(tmp_path)): path.read_bytes()
                      for path in tmp_path.rglob("*") if path.is_file()}
            rejected = invoke("first question\n", 1)
            assert rejected == [{"event": "error", "stage": "configuration", "config_code": 3,
                                 "load_code": 0, "line": 0, "column": 0, "fields": []}]
            assert not seen
            assert before == {str(path.relative_to(tmp_path)): path.read_bytes()
                              for path in tmp_path.rglob("*") if path.is_file()}
            configuration.write_text(valid_config)
            first = invoke("/model mirror-offline low\n/unknown\n/confirm\n/think high\nfirst question\n/model mirror-offline low\n/confirm\n/confirm\n/quit\n")
            assert [event["event"] for event in first] == ["ready", "advice", "refused", "refused", "effort", "reply", "advice", "selected", "refused", "closed"], first
            assert first[1]["confirmable"] and not first[1]["compact_required"]
            assert first[5] == {"event": "reply", "text": "private first answer", "checkpoint": 1}
            assert first[6]["confirmable"] and not first[6]["compact_required"]
            assert first[7]["endpoint"] == "mirror-offline" and first[7]["effort"] == "low"
            second = invoke("second question\n/quit\n")
            assert second[0] == {"event": "ready", "restored": True, "checkpoint": 1, "endpoint": "mirror-offline", "effort": "low"}
            assert second[1] == {"event": "reply", "text": "private second answer", "checkpoint": 2}
            assert second[2] == {"event": "closed"}
            assert invoke("x" * (1024 * 1024 + 1), 1)[-1] == {"event": "error", "stage": "stdin"}
            assert authorizations == ["Bearer private-fixture-key"] * 2
            assert [body.get("reasoning_effort") for _, body in seen] == ["high", "low"]
            assert all(path == "/v1/chat/completions" and not body.get("tools") for path, body in seen)
            def rows(body):
                return [(row["role"], row["content"] if isinstance(row["content"], str) else
                         "".join(part["text"] for part in row["content"] if part["type"] == "text")) for row in body["messages"]]
            first_request, second_request = [rows(body) for _, body in seen]
            assert first_request == [("system", "<identity>\nnative fixed prompt\n</identity>"), ("user", "first question")]
            assert second_request == first_request + [("assistant", "private first answer"), ("user", "second question")]
            failure = invoke("third question\n/quit\n")
            assert failure[1]["event"] == "turn_failed" and failure[1]["failure"]["http_status"] == 429, failure
            assert failure[1]["extent"] == 2 and len(seen) == 3
            assert failure[1]["cleanup"] is None and failure[1]["persistence"] is None
            assert failure[-1]["event"] == "closed"
            return

        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
        env = {**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python",
               "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key"}
        if portal_text:
            prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
            if prefix:
                site, = Path(prefix).glob("lib/python*/site-packages")
            else:
                import sysconfig
                site = os.pathsep.join((str(Path(__file__).resolve().parents[3] / "python"), sysconfig.get_path("purelib")))
            env.update(PYTHONHOME=sys.base_prefix, PYTHONPATH=str(site), PYTHONNOUSERSITE="1", PYTHONSAFEPATH="1")
        result = subprocess.run(command, capture_output=True, text=True, timeout=60, stdin=subprocess.DEVNULL, env=env)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert "native dialogue lifecycle passed" in result.stdout
        if mode == "human-session":
            assert len(seen) == 1 and bindings == ["first"]
            assert seen[0][0] == "/v1/chat/completions" and seen[0][1]["model"] == "offline-b"
            assert not seen[0][1].get("tools") and "first question" in json.dumps(seen[0][1])
            assert seen[0][1]["reasoning_effort"] == "low"
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        if mode == "resident-effects":
            assert len(seen) == 4
            wire = json.dumps(seen[-1][1])
            assert all(f"private {name} question" in wire for name in ("first", "second", "third", "fourth"))
            assert "private first answer" in wire and "private second answer" in wire
            first = next(message["content"] for message in seen[0][1]["messages"] if message["role"] == "user")
            assert isinstance(first, list) and [part["type"] for part in first] == ["text", "image_url", "text"]
            assert first[0]["text"] == "private first question"
            assert first[1]["image_url"]["url"].startswith("data:image/png;base64,")
            assert first[2]["text"] == "native trailing segment"
            assert "native trailing segment" in wire and "fixture-artifact" not in wire
            assert "invalid-body" not in wire and "bound-first" not in wire
            assert all(not body.get("tools") for _, body in seen)
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        if mode == "restore-conflict":
            assert not seen
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        if mode in ("admission-crash", "round-crash"):
            assert len(seen) == (2 if mode == "round-crash" else 1)
            wire = json.dumps(seen[-1][1])
            assert "user before restart" in wire and "user after restart" in wire
            assert ("private first answer" in wire) == (mode == "round-crash")
            return
        if mode in ("opening-checkpoint", "opening-conflict", "opening-continue", "round-conflict"):
            if mode == "opening-continue":
                assert len(seen) == 1
                wire = json.dumps(seen[0][1])
                assert "private admission" in wire and "clarification after admission" in wire
            elif mode == "round-conflict":
                assert len(seen) == 1 and "private round" in json.dumps(seen[0][1])
            else:
                assert not seen
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        if mode == "isolated-text":
            from pal.llm.contracts import LLMMetadata
            from pal.shared.native_text_endpoint import text_endpoint_from_capture

            payload, = [line.removeprefix("text-endpoint ") for line in result.stdout.splitlines()
                        if line.startswith("text-endpoint ")]
            endpoint = text_endpoint_from_capture("endpoint-b", payload)
            assert endpoint.max_output_tokens == 64 and endpoint.thinking_levels == ("off", "low", "high")
            config = json.loads(endpoint.configuration_json)
            assert config["capabilities"] == {"wide": 2**100, "_pal_native_direct_projection": True}
            assert config["context_window"] == 4096
            assert endpoint.configuration_json == json.dumps(
                LLMMetadata(**config).to_payload(), sort_keys=True, ensure_ascii=False)
            with pytest.raises(ValueError, match="metadata receipt"):
                text_endpoint_from_capture("endpoint-c", payload)
            count = 10 if portal_text else 9
            assert len(seen) == count and bindings == ["first"] * 4 + ["second"] * (count - 4)
            assert all(item == seen[6] for item in seen[7:])
            path, plugin = seen[6]
            del seen[6:], bindings[6:]
            assert path == "/v1/chat/completions" and plugin["model"] == "offline-b"
            assert not plugin.get("tools") and not plugin.get("stream")
            assert [message["role"] for message in plugin["messages"]] == ["system", "user"]
            for message, expected in zip(plugin["messages"], ("Private instructions", "Only this")):
                content = message["content"]
                assert (content if isinstance(content, str) else "".join(part["text"] for part in content)) == expected
            assert seen[2] == seen[3]
            for index, (system, user, tokens) in enumerate([
                ("Merge instructions", '{"clusters":[]}', 48),
                ("Review instructions", '{"candidate":"merged"}', 32),
            ], 1):
                path, body = seen[index]
                assert path == "/v1/chat/completions" and body["model"] == "offline-b"
                assert not body.get("tools") and not body.get("stream")
                assert body.get("max_completion_tokens", body.get("max_tokens")) == tokens
                assert [item["role"] for item in body["messages"]] == ["system", "user"]
                for item, expected in zip(body["messages"], (system, user)):
                    content = item["content"]
                    assert (content if isinstance(content, str) else "".join(p["text"] for p in content)) == expected
            assert seen[1][1]["reasoning_effort"] == "low"
            assert seen[2][1].get("reasoning_effort") in (None, "none", "off")
            # Continue through all normal control, checkpoint and restart assertions.
            del seen[1:4], bindings[1:4]
            mode = "controls"
        assert len(seen) == (6 if mode == "failures" else 1 if mode == "storage-conflict" else 4 if mode == "persisted" else 3 if mode in ("controls", "owner-compact", "owner-compact-modules", "owner-personal-epoch") else 2)
        assert all(path == "/v1/chat/completions" and body["model"] == ("offline-b" if mode == "controls" else "offline") and not body.get("tools")
                   for path, body in seen)

        def rows(body):
            def text(message):
                raw = message["content"]
                return raw if isinstance(raw, str) else "".join(part["text"] for part in raw if part["type"] == "text")
            return [(message["role"], text(message)) for message in body["messages"]]

        if mode == "controls":
            assert bindings == ["first", "second", "second"]
            assert [body.get("reasoning_effort") for _, body in seen] == ["high", "low", "low"]
            first, second, third = [rows(body) for _, body in seen]
            assert first == [("system", "<identity>\nnative fixed prompt\n</identity>"), ("user", "first question")]
            assert second[:len(first)] == first
            assert second[len(first)] == ("assistant", "private first answer")
            assert all(text in second[-1][1] for text in ("wrong route", "second question"))
            assert "wrong options" not in str(second)
            assert third[:len(second)] == second
            assert third[len(second):] == [("assistant", "private second answer"), ("user", "third question")]
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        if mode == "storage-conflict":
            assert rows(seen[0][1]) == [("system", "<identity>\nnative fixed prompt\n</identity>"), ("user", "first question")]
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        if mode == "owner-personal-epoch":
            first, compact, resumed = [rows(body) for _, body in seen]
            assert "I work at Example Labs." in str(first)
            assert "personal_semantics_update" in str(compact)
            assert "Works at Example Labs." in str(resumed)
            assert "I work at Example Labs." not in str(resumed)
            return
        if mode in ("owner-compact", "owner-compact-modules"):
            first, compact, resumed = [rows(body) for _, body in seen]
            assert compact[:len(first)] == first and compact[len(first)] == ("assistant", "private first answer")
            assert compact[-1][0] == "user" and "Produce a bounded continuity checkpoint" in compact[-1][1]
            assert "Private fixture dialogue was summarized." in resumed[-1][1]
            assert "first question" not in str(resumed)
            suffix = "second question"
            if mode == "owner-compact-modules":
                suffix += "Pal runtime: Checklist: 2 unfinished steps.\n- private checklist note\n- second note"
            assert resumed[-1][1].endswith(suffix)
            assert authorizations == ["Bearer private-fixture-key"] * 3
            for _, body in seen:
                wire = json.dumps(body)
                assert wire.count("private checklist note") == int(mode == "owner-compact-modules")
                assert wire.count("second note") == int(mode == "owner-compact-modules")
                assert "completed private note" not in wire
                assert "checklist_active" not in wire
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        if mode == "persisted":
            assert authorizations == ["Bearer private-fixture-key"] * 4
            assert [body.get("reasoning_effort") for _, body in seen] == ["high", "low", "low", "low"]
            with sqlite3.connect(db) as connection:
                assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("mirror-offline",)
            first, second, compact_source, compacted = [rows(body) for _, body in seen]
            assert first == [("system", "<identity>\nnative fixed prompt\n</identity>"), ("user", "first question")]
            assert second[:len(first)] == first
            assert second[len(first):] == [("assistant", "private first answer"), ("user", "second question")]
            assert compact_source[:len(second)] == second
            assert compact_source[len(second)] == ("assistant", "private second answer")
            assert compact_source[-1][0] == "user" and "Produce a bounded continuity checkpoint" in compact_source[-1][1]
            assert len(compact_source) == len(second) + 2
            # The completion shape coalesces adjacent user messages;
            # the native summary seal and new R remain separate in IR.
            assert compacted[0] == ("system", '<identity>\nnext fixture identity\n</identity>\n\n<persona>\n<pal_defaults key="persona">\nnext fixture persona\n</pal_defaults>\n</persona>')
            assert compacted[-1][0] == "user"
            assert compacted[-1][1].endswith("third question")
            assert "".join(text for _, text in compacted).count("Private fixture dialogue was summarized.") == 1
            assert all(text not in str(compacted) for text in ("first question", "second question", "private first answer", "private second answer"))

            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return
        before, after = [rows(body) for _, body in seen[-2:]]
        assert before[0] == ("system", "<identity>\nnative fixed prompt\n</identity>")
        assert "first question" in "".join(text for _, text in before)
        assert "private opening clarification" in "".join(text for _, text in before)
        assert "private clarification" in "".join(text for _, text in before)
        assert "private later clarification" in "".join(text for _, text in before)
        assert after[:len(before)] == before
        assert after[len(before):] == [("assistant", "private first answer"), ("user", "second question")]
        assert "fixture_noop" not in json.dumps(after) and "cancelled answer" not in json.dumps(after) and "discarded staged answer" not in json.dumps(after)
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            print(result.stderr)
    finally:
        for release in side_release.values():
            release.set()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("refuse", ["submit", "successor", "handoff", "handoff-refusal", "handoff-cas", "handoff-profile", "handoff-profile-overflow", "opaque-profile", "opaque-profile-refusal", "retained-items", "invalid-window",
    "policy-direct", "policy-native", "policy-reverse", "policy-stale", "policy-cache", "policy-window", "policy-reasoning", "policy-unknown",
    "policy-verified-reasoning", "policy-retained-reasoning", "policy-declared", "policy-source-only"])
def test_native_dialogue_opaque_compact_cli(tmp_path, refuse, monkeypatch):
    malformed = refuse == "invalid-window"
    if malformed:
        refuse = "submit"
    retained = []
    if refuse == "policy-retained-reasoning":
        retained = [{"type": "reasoning", "id": "rs_window", "encrypted_content": "SYNTHETIC_REASONING", "summary": []}]
    if refuse == "retained-items":
        refuse = "successor"
        retained = [
            {"type": "message", "role": "developer", "content": [{"type": "input_text", "text": "retained instruction"}]},
            {"type": "function_call", "call_id": "retained", "name": "fixture_noop", "arguments": '{"x": 1}'},
            {"type": "function_call", "call_id": "parallel", "name": "fixture_noop", "arguments": "{}"},
            {"type": "function_call_output", "call_id": "parallel", "output": "completed first"},
            {"type": "function_call_output", "call_id": "retained", "output": "historical receipt"},
        ]
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("native model build not supplied")
    root = Path(build).resolve()
    cli = root / "pal-native"
    fixture = root / "pal_model_fixture_opaque_assembly.so"
    if not cli.exists() or not fixture.exists():
        pytest.skip("independent dialogue executable or opaque fixture assembly not built")
    seen = []
    authorizations = []
    compacts = 0
    ordinary = 0
    semantic = 0

    def output(number):
        texts = ["first question"] if number == 1 else ["first question", "second question"]
        return [{"type": "message", "role": "user", "content": [{"type": "input_text", "text": text}]} for text in texts] + retained + [
            {"type": "compaction", "id": f"cmp_{number}", "encrypted_content": f"SYNTHETIC_WINDOW_{number}_" * 10}]

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            nonlocal compacts, ordinary, semantic
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            authorizations.append(self.headers.get("Authorization"))
            status = 200
            if self.path.endswith("/input_tokens"):
                # Refuse precisely the first attempt's successor, not the
                # source count (nor the later explicit user request).
                failed = "SYNTHETIC_WINDOW_OVERSIZED_" in json.dumps(body) or (
                    refuse == "opaque-profile-refusal" and compacts == 1 and seen[-2][0].endswith("/compact")
                )
                result = {"object": "response.input_tokens", "input_tokens": 10**9 if failed else 41}
            elif self.path.endswith("/compact"):
                compacts += 1
                if compacts == 1 and malformed:
                    result = {"output": [*output(1), {"type": "compaction", "encrypted_content": " "}]}
                elif compacts == 1 and refuse == "successor":
                    # The oversized proposal must differ from the retry. Identical
                    # windows have the same token count, including on rejection.
                    window = output(1)
                    window[-1]["encrypted_content"] = "SYNTHETIC_WINDOW_OVERSIZED_" * 100
                    result = {"output": window, "usage": {"input_tokens": 80, "output_tokens": 41}}
                elif compacts == 1 and refuse == "submit":
                    status = 429
                    result = {"error": {"code": "fixture_limit", "message": "fixture refusal"}}
                else:
                    result = {"output": output(2 if compacts >= 3 or (refuse == "opaque-profile-refusal" and compacts == 2) else 1),
                              "usage": {"input_tokens": 80, "output_tokens": 41}}
            elif self.path.endswith("/chat/completions"):
                ordinary += 1
                result = {"id": f"chat_{ordinary}", "model": body["model"], "choices": [{
                    "index": 0, "message": {"role": "assistant", "content": f"portable answer {ordinary}"},
                    "finish_reason": "stop"}], "usage": {"prompt_tokens": 20, "completion_tokens": 4}}
            else:
                if "Produce a bounded continuity checkpoint" in json.dumps(body):
                    semantic += 1
                    text = json.dumps({"schema": "pal.compaction.continuity.v1", "kind": "pal",
                        "summary": {"summary": "Portable continuity fixture."},
                        "continuity": {"constraints": [], "state": ["An ordinary question was answered"],
                                       "decisions": [], "references": []}, "retained_result_refs": []})
                else:
                    ordinary += 1
                    text = {1: "private first answer", 2: "private second answer", 3: "private third answer"}[ordinary]
                    if ordinary == 1 and refuse.startswith("opaque-profile"):
                        update_identity_profile(db)
                    if ordinary == 2 and refuse.startswith("handoff-profile"):
                        update_identity_profile(db)
                        if refuse.endswith("overflow"):
                            with sqlite3.connect(db) as connection:
                                connection.execute("UPDATE pal_personas SET display_name=?", ("profile " * 20000,))
                result = {"id": f"resp_{ordinary}", "object": "response", "model": body["model"], "status": "completed",
                          "output": [{"type": "message", "id": f"msg_{ordinary}", "role": "assistant", "status": "completed",
                                      "content": [{"type": "output_text", "text": text, "annotations": []}]}],
                          "usage": {"input_tokens": 20, "output_tokens": 4}}
                if refuse in ("policy-reasoning", "policy-verified-reasoning") and ordinary == 1 and not semantic:
                    result["output"].insert(0, {"type": "reasoning", "id": "rs_fixture",
                        "encrypted_content": "SYNTHETIC_REASONING", "summary": []})
                if semantic == 1 and refuse == "handoff-refusal" and "Produce a bounded continuity checkpoint" in json.dumps(body):
                    status = 429
                    result = {"error": {"code": "fixture_limit", "message": "fixture refusal"}}
                if semantic == 1 and refuse == "handoff-cas" and "Produce a bounded continuity checkpoint" in json.dumps(body):
                    # External human settings edit while the source compact
                    # is in flight. The original CAS cannot overwrite it.
                    with sqlite3.connect(db) as connection:
                        connection.execute("UPDATE pal_runtime_settings SET setting_value='fixture-offline' WHERE setting_key='active_llm_endpoint_id'")
            data = json.dumps(result).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *_):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        db = tmp_path / "pal.sqlite3"
        with sqlite3.connect(db) as connection:
            connection.executescript("""
                CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);
                INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','fixture-gpt-6.2-sol','initial');
                INSERT INTO pal_runtime_settings VALUES('think_level:fixture-gpt-6.2-sol','low','initial');
                CREATE TABLE llm_endpoints(endpoint_id TEXT PRIMARY KEY,provider TEXT,model_id TEXT,display_name TEXT,wire_shape TEXT,transport TEXT,
                    base_url TEXT,auth_kind TEXT,credential_ref TEXT,context_window INTEGER,max_output_tokens INTEGER,
                    thinking_levels_blob TEXT,default_thinking_level TEXT,supports_tools INTEGER,supports_streaming INTEGER,
                    supports_vision INTEGER,input_modalities_blob TEXT,output_modalities_blob TEXT,priority INTEGER,enabled INTEGER,
                    capabilities_blob TEXT,notes TEXT);
            """)
            connection.execute("INSERT INTO llm_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-gpt-6.2-sol", "fixture", "gpt-6.2-sol", None, "openai_response", "http",
                 f"http://127.0.0.1:{server.server_port}/v1", "api_key_ref", "PAL_SYNTHETIC_HOST_KEY", 4096, 64,
                 '["low","high"]', "low", 0, 1, 0, '["text"]', '["text"]', 0, 1, '{"prompt_cache":{"enabled":false}}', None))
            connection.execute("INSERT INTO llm_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-offline", "fixture", "offline", None, "openai_completion", "http",
                 f"http://127.0.0.1:{server.server_port}/v1", "api_key_ref", "PAL_SYNTHETIC_HOST_KEY", 4096, 64,
                 '["off"]', "off", 0, 1, 0, '["text"]', '["text"]', 1, 1, '{}', None))
        def artifact(name):
            return {"identity": name, "path": str(root / f"pal_model_{name}.so"), "revision": "fixture-v1"}
        manifest = tmp_path / "deployment.json"
        spec = {"schema": "pal.native.dialogue.v1", "system": "native fixed prompt",
            "shapes": [artifact("openai_response"), artifact("openai_completion")],
            "assemblies": [artifact("fixture_opaque_assembly"), artifact("default_assembly")],
            "strategies": [artifact("common_strategies")],
            "selections": [{"endpoint": "fixture-gpt-6.2-sol", "assembly": "fixture_opaque_assembly",
                            "strategy": "common_strategies", "ca": "", "direct": True},
                           {"endpoint": "fixture-offline", "assembly": "default_assembly",
                            "strategy": "common_strategies", "ca": "", "direct": True}]}
        if refuse.startswith("policy-"):
            from pal.llm import compatibility_probe as probe
            source, target = "fixture-gpt-6.2-sol", "fixture-gpt-6-luna"
            with sqlite3.connect(db) as connection:
                connection.execute("UPDATE llm_endpoints SET endpoint_id=?,model_id=?,wire_shape='openai_response',"
                                   "thinking_levels_blob='[\"low\",\"high\"]',default_thinking_level='low' WHERE endpoint_id='fixture-offline'",
                                   (target, "gpt-6-luna"))
                connection.execute("ALTER TABLE llm_endpoints ADD COLUMN created_at TEXT DEFAULT 'original'")
            spec["selections"][1].update(endpoint=target, assembly="fixture_opaque_assembly")
            if refuse == "policy-native":
                # The receiver can consume a window without offering /compact itself.
                spec["selections"][1]["assembly"] = "default_assembly"
            monkeypatch.setitem(probe.BASES, "fixture", f"http://127.0.0.1:{server.server_port}/v1")
            pair = probe.endpoints(tmp_path, source, target)
            supported = dict(status="supported", evidence="probe", stage="target",
                             reason="ticket_verified", recorded_at="2026-12-28")
            changes = {"history": supported}
            if refuse == "policy-reverse":
                pair = pair[::-1]
            elif refuse == "policy-declared":
                changes = {"history": dict(status="supported", evidence="user", recorded_at="2026-12-28")}
            elif refuse == "policy-source-only":
                changes = {"history": dict(supported, stage="source_control")}
            elif refuse == "policy-cache":
                changes = {"cache_observation": {"target_first": 0}}
            elif refuse == "policy-unknown":
                changes = {"history": dict(supported, status="unknown")}
            elif refuse in ("policy-native", "policy-window", "policy-retained-reasoning"):
                changes = {"compaction": supported}
            elif refuse == "policy-verified-reasoning":
                changes.update(reasoning=supported, cache_observation={"target_first": 0})
            elif refuse == "policy-reasoning":
                changes.update(compaction=supported, reasoning=dict(supported, status="unsupported"))
            probe.evidence(tmp_path / "data/llm/compatibility.sqlite3", pair, changes)
            if refuse == "policy-stale":
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE llm_endpoints SET created_at='replaced' WHERE endpoint_id=?", (target,))
        if refuse.startswith(("handoff-profile", "opaque-profile")):
            create_identity_profile(db)
            spec["schema"] = "pal.native.dialogue.v2"
            del spec["system"]
        manifest.write_text(json.dumps(spec))
        (tmp_path / "config.toml").write_text("[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n[llm]\nrequest_timeout_seconds=3\ncompaction_timeout_seconds=3\n")
        def invoke(text, expected_exit=0):
            command = [str(cli), "dialogue", "--runtime-root", str(tmp_path), "--deployment", str(manifest)]
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
            result = subprocess.run(command, input=text, capture_output=True, text=True, timeout=60,
                                    env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python",
                                         "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key", "PAL_LOG_ROOT": str(tmp_path / "private-debug")})
            assert result.returncode == expected_exit, (result.stdout, result.stderr, seen)
            if malformed and "first question" in text:
                diagnostics = [json.loads(line.removeprefix("pal-diag ")) for line in result.stderr.splitlines()
                               if line.startswith("pal-diag ") and "compact_protocol_failed" in line]
                diagnostic, = diagnostics
                assert diagnostic["http_status"] == 200 and diagnostic["reason"] == "output"
                assert diagnostic["body_bytes"] > 0 and "SYNTHETIC_WINDOW" not in result.stderr

            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(result.stderr)
            return [json.loads(line) for line in result.stdout.splitlines()]
        if refuse.startswith("policy-"):
            compact = "/compact\n" if refuse == "policy-window" else ""
            frames = invoke(f"first question\n{compact}/model {target} low\n/confirm\n/quit\n")
            direct = refuse in ("policy-direct", "policy-window", "policy-verified-reasoning", "policy-declared")
            assert frames[-3]["compact_required"] is not direct, frames
            assert frames[-3].get("cold_cache_possible", False) == (refuse == "policy-verified-reasoning"), frames
            assert frames[-3].get("native_compact", False) == (refuse in (
                "policy-native", "policy-reasoning", "policy-retained-reasoning")), frames
            if refuse == "policy-retained-reasoning":
                assert frames[-2]["event"] == "handoff_failed" and frames[-2]["compact_installed"], frames
                assert (compacts, semantic) == (1, 0)
                assert invoke("/quit\n")[0]["endpoint"] == source
                return
            assert frames[-2]["event"] == "selected" and frames[-2]["endpoint"] == target, frames
            native = refuse in ("policy-native", "policy-window", "policy-reasoning")
            assert (compacts, semantic) == (int(native), int(not direct and not native)), (frames, seen)
            resumed = invoke("second question\n/quit\n")
            assert resumed[0]["restored"] and resumed[1]["event"] == "reply", resumed
            wire = seen[-1][1]
            assert wire["model"] == "gpt-6-luna"
            assert ("SYNTHETIC_WINDOW" in json.dumps(wire)) == native
            assert ("private first answer" in json.dumps(wire)) == (direct and refuse != "policy-window")
            assert ("SYNTHETIC_REASONING" in json.dumps(wire)) == (refuse == "policy-verified-reasoning")
            return
        if refuse.startswith("opaque-profile"):
            failure = refuse.endswith("refusal")
            if failure:
                # Both a refused candidate and a committed one retain their
                # real result when the opt-in sink is unsafe.
                target = tmp_path / "untouched-debug-target"
                target.write_bytes(b"untouched")
                debug_root = tmp_path / "private-debug"
                debug_root.mkdir(mode=0o700)
                (debug_root / "pal.log").symlink_to(target)
                commands = ("first question\n/log start\n/compact\n/log end\n"
                            "second question\n/log start\n/compact\n/log end\n/quit\n")
            else:
                commands = "first question\n/compact\n/quit\n"
            first = invoke(commands)
            if failure:
                diagnostics = [event for event in first if event["event"] == "prompt_log_failed"]
                assert len(diagnostics) == 2 and all(event["diagnostic_only"] for event in diagnostics)
                assert target.read_bytes() == b"untouched"
                assert [event["enabled"] for event in first if event["event"] == "log_state"] == [True, False, True, False]
                first = [event for event in first if event["event"] not in ("prompt_log_failed", "log_state")]
            assert first[1]["checkpoint"] == 1
            if failure:
                assert first[2]["event"] == "compact_failed" and first[2]["ready"] and not first[2]["installed"], first
                assert first[3]["checkpoint"] == 2 and first[4]["checkpoint"] == 3
                assert first[4]["event"] == "compacted"
                assert first[-1]["event"] == "closed"
            else:
                assert first[2]["event"] == "compacted" and first[2]["checkpoint"] == 2, first
            checkpoint = 3 if failure else 2
            # The authenticated summary must already own the exact fixed
            # successor. A pending DB edit, even an invalid profile, is
            # not a reason to thaw it at restart.
            with sqlite3.connect(db) as connection:
                connection.execute("UPDATE pal_personas SET display_name='Later Pal'")
                connection.execute("UPDATE user_preferences SET style_preference='later'")
                if failure:
                    connection.execute("UPDATE pal_personas SET core_policy='invalid'")
            second = invoke(("third question" if failure else "second question") + "\n/quit\n")
            assert second[0]["restored"] and second[0]["checkpoint"] == checkpoint
            assert second[1]["checkpoint"] == checkpoint + 1
            assert compacts == (2 if failure else 1)
            compact_wire = [body for path, body in seen if path.endswith("/compact")]
            verify_wire = [body for i, (path, body) in enumerate(seen) if path.endswith("/input_tokens") and i and seen[i-1][0].endswith("/compact")]
            ordinary_wire = [body for path, body in seen if path.endswith("/responses")]
            assert len(verify_wire) == len(compact_wire) == compacts
            assert all("Original Pal" in json.dumps(body) and "Updated Pal" not in json.dumps(body) for body in compact_wire)
            assert all("Updated Pal" in json.dumps(body) and "Communication style: detailed" in json.dumps(body) and "Original Pal" not in json.dumps(body) for body in verify_wire)
            assert all("Original Pal" in json.dumps(body) and "Updated Pal" not in json.dumps(body) for body in ordinary_wire[:-1])
            assert ordinary_wire[-1]["input"][:-1] == verify_wire[-1]["input"], seen
            assert sum(item.get("type") == "compaction" for item in ordinary_wire[-1]["input"]) == 1
            assert "Updated Pal" in json.dumps(ordinary_wire[-1]) and "Later Pal" not in json.dumps(ordinary_wire[-1])
            assert not list((tmp_path / "data/core/history-outbox").glob("*.json"))
            archived = [json.loads(line) for file in (tmp_path / "data/conversation-history").glob("*.jsonl") for line in file.read_text().splitlines()]
            messages = [row for row in archived if row["type"] == "message"]
            assert len(messages) == len({row["message_id"] for row in messages}) == (4 if failure else 2)
            return
        if refuse.startswith("handoff-profile"):
            first = invoke("first question\n/compact\n/quit\n")
            assert first[2]["event"] == "compacted" and first[2]["checkpoint"] == 2, first
            overflow = refuse.endswith("overflow")
            commands = "second question\n/model fixture-offline off\n/confirm\n/quit\n"
            second = invoke(commands)
            assert second[0]["restored"] and second[0]["checkpoint"] == 2
            assert second[1]["event"] == "reply" and second[1]["checkpoint"] == 3
            assert second[2]["compact_required"] and second[2]["compact_confirmable"], second
            if overflow:
                assert second[3]["event"] == "handoff_failed" and second[3]["ready"], second
                assert second[3]["compact_installed"] and second[3]["compact_checkpoint"] == 4
                assert "settings_committed" not in second[3]
                with sqlite3.connect(db) as connection:
                    assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("fixture-gpt-6.2-sol",)
                assert not any(path.endswith("/chat/completions") for path, _ in seen)
            else:
                assert second[3] == {"event": "selected", "endpoint": "fixture-offline", "effort": "off", "compact_checkpoint": 4}, second
                assert second[4] == {"event": "closed"}
                with sqlite3.connect(db) as connection:
                    connection.execute("UPDATE pal_personas SET display_name='Later Pal',core_policy='invalid'")
                third = invoke("third question\nfourth question\n/quit\n")
                assert third[0]["restored"] and third[0]["checkpoint"] == 4
                assert third[1] == {"event": "reply", "text": "portable answer 3", "checkpoint": 5}
                assert third[2] == {"event": "reply", "text": "portable answer 4", "checkpoint": 6}
                target = [json.dumps(body) for path, body in seen if path.endswith("/chat/completions")]
                assert len(target) == 2 and all("Updated Pal" in wire and "Original Pal" not in wire and "Later Pal" not in wire and "Communication style: detailed" in wire and "Portable continuity fixture." in wire for wire in target)
            source = [json.dumps(body) for path, body in seen if path.endswith("/responses")]
            assert len(source) == 3 and "Original Pal" in source[0] and "Communication style: concise" in source[0]
            # Opaque shape replay deliberately suppresses the plaintext
            # preamble. Neither subsequent source request introduces
            # the prospective target persona alongside the opaque seal.
            assert all("Updated Pal" not in wire and "Communication style: detailed" not in wire for wire in source)
            assert all("SYNTHETIC_WINDOW_1_" in wire for wire in source[1:])
            assert "Produce a bounded continuity checkpoint" in source[-1]
            assert "SYNTHETIC_WINDOW_1_" in source[-1]
            assert compacts == 1 and semantic == 1
            assert not list((tmp_path / "data/core/history-outbox").glob("*.json"))
            archived = [json.loads(line) for file in (tmp_path / "data/conversation-history").glob("*.jsonl") for line in file.read_text().splitlines()]
            messages = [row for row in archived if row["type"] == "message"]
            assert len(messages) == len({row["message_id"] for row in messages}) == 4
            return
        if refuse.startswith("handoff"):
            first = invoke("first question\n/compact\n/quit\n")
            assert [event["event"] for event in first] == ["ready", "reply", "compacted", "closed"], first
            assert first[2]["checkpoint"] == 2
            commands = "/model fixture-offline off\n/confirm\n/quit\n"
            second = invoke(commands, expected_exit=1 if refuse == "handoff-cas" else 0)
            assert second[0]["restored"] and second[0]["checkpoint"] == 2
            assert second[1]["compact_required"] and second[1]["compact_confirmable"] and not second[1]["confirmable"], second
            if refuse == "handoff-refusal":
                assert second[2]["event"] == "handoff_failed" and second[2]["ready"], second
                assert not second[2]["compact_installed"] and second[2]["compact_checkpoint"] is None and second[2]["compact_extent"] != 0
                with sqlite3.connect(db) as connection:
                    assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("fixture-gpt-6.2-sol",)
                second = invoke(commands)
            if refuse == "handoff-cas":
                assert second[2]["event"] == "handoff_failed" and not second[2]["ready"], second
                assert second[2]["compact_installed"] and second[2]["compact_checkpoint"] == 3, second
                assert not second[2]["settings_committed"], second
            else:
                assert second[2] == {"event": "selected", "endpoint": "fixture-offline", "effort": "off", "compact_checkpoint": 3}, second
            with sqlite3.connect(db) as connection:
                assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("fixture-offline",)
            third = invoke("second question\n/quit\n")
            assert third[0]["restored"] and third[0]["checkpoint"] == 3
            assert third[1] == {"event": "reply", "text": "portable answer 2", "checkpoint": 4}, third
            fourth = invoke("third question\n/quit\n")
            assert fourth[0]["restored"] and fourth[0]["checkpoint"] == 4
            assert fourth[1] == {"event": "reply", "text": "portable answer 3", "checkpoint": 5}, fourth
            assert compacts == 1 and ordinary == 3 and semantic == (2 if refuse == "handoff-refusal" else 1)
            source = [body for path, body in seen if path.endswith("/responses") and "Produce a bounded continuity checkpoint" in json.dumps(body)]
            assert all(sum(item.get("type") == "compaction" and item.get("id") == "cmp_1" for item in body["input"]) == 1 for body in source)
            target = [body for path, body in seen if path.endswith("/chat/completions")]
            assert len(target) == 2 and all(json.dumps(body).count("Portable continuity fixture.") == 1 and "SYNTHETIC_WINDOW" not in json.dumps(body) for body in target)
            assert all(not body.get("tools") for _, body in seen)
            assert authorizations == ["Bearer private-fixture-key"] * len(seen)
            assert not list((tmp_path / "data/core/history-outbox").glob("*.json"))
            archived = [json.loads(line) for file in (tmp_path / "data/conversation-history").glob("*.jsonl") for line in file.read_text().splitlines()]
            messages = [row for row in archived if row["type"] == "message"]
            assert len(messages) == len({row["message_id"] for row in messages}) == 2
            return
        first = invoke("/compact\nfirst question\n/log start\n/compact\n/compact\n/log end\n/status\n/quit\n")
        assert [event["enabled"] for event in first if event["event"] == "log_state"] == [True, False]
        first = [event for event in first if event["event"] != "log_state"]
        log_path = tmp_path / "private-debug" / "pal.log"
        def debug_records():
            logged = log_path.read_text()
            lines = logged.splitlines()
            requests = [json.loads(lines[i + 1]) for i, line in enumerate(lines) if line == "=== PAL PROMPT DEBUG ==="]
            outcomes = [json.loads(lines[i + 1]) for i, line in enumerate(lines) if line == "=== PAL LLM OUTCOME ==="]
            assert "SYNTHETIC_WINDOW" not in logged and "private-fixture-key" not in logged
            assert len(requests) == len(outcomes)
            assert [r["response_id"] for r in requests] == [r["response_id"] for r in outcomes]
            return requests, outcomes
        requests, outcomes = debug_records()
        assert len(requests) == 2
        assert all("first question" in json.dumps(r) for r in requests)
        assert [r["opaque_outcome"] for r in outcomes] == (["refused", "proposal"] if refuse == "submit" else ["proposal", "proposal"])
        assert all(r["submission_extent"] == 2 for r in outcomes)
        assert log_path.stat().st_mode & 0o777 == 0o600
        assert [event["event"] for event in first] == ["ready", "compact_refused", "reply", "compact_failed", "compacted", "status", "closed"], first
        assert first[2]["checkpoint"] == 1
        failed = first[3]
        assert failed["ready"] and not failed["installed"] and failed["checkpoint"] is None and failed["extent"] != 0
        assert failed["opaque_joins"] == (2 if refuse == "submit" else 3)
        assert "opaque_settlement" in failed and not failed.get("opaque_unsettled")
        assert first[4]["installed"] and first[4]["checkpoint"] == 2
        # Either refusal leaves the source unchanged. Only the new compact
        # submission and the new successor count need physical receipts.
        assert first[4]["opaque_joins"] == 2, (first, [path for path, _ in seen])
        usage = first[5]["usage"]
        assert usage["scope"] == "joined_human_model_submissions"
        total = usage["total"]
        assert total["request_count"] == 3
        assert total["provider_response_count"] == (2 if refuse == "submit" else 3)
        assert total["failed_attempt_count"] == (1 if refuse == "submit" else 0)
        assert total["input_tokens"] == (100 if refuse == "submit" else 180)
        assert total["output_tokens"] == (45 if refuse == "submit" else 86)
        second = invoke("/compact\n/model fixture-offline off\n/think high\nsecond question\n/log start\n/compact\n/log end\n/quit\n")
        assert [event["enabled"] for event in second if event["event"] == "log_state"] == [True, False]
        second = [event for event in second if event["event"] != "log_state"]
        requests, outcomes = debug_records()
        assert len(requests) == 3 and len({r["response_id"] for r in requests}) == 3
        assert "second question" in json.dumps(requests[-1]) and outcomes[-1]["opaque_outcome"] == "proposal"
        final_log = log_path.read_bytes()
        assert [event["event"] for event in second] == ["ready", "compact_refused", "advice", "effort", "reply", "compacted", "closed"], second
        assert second[0]["restored"] and second[0]["checkpoint"] == 2
        assert second[2]["compact_required"] and not second[2]["confirmable"]
        assert second[3]["level"] == "high"
        assert second[4]["checkpoint"] == 3 and second[5]["checkpoint"] == 4 and second[5]["opaque_joins"] == 3
        third = invoke("third question\n/quit\n")
        assert log_path.read_bytes() == final_log
        assert third[0]["restored"] and third[0]["checkpoint"] == 4
        assert third[1] == {"event": "reply", "text": "private third answer", "checkpoint": 5}
        assert compacts == 3 and ordinary == 3
        assert all(not body.get("tools") for _, body in seen)
        assert authorizations == ["Bearer private-fixture-key"] * len(seen)
        operations = [path.removeprefix("/v1/responses") for path, _ in seen]
        assert operations == ["", "/input_tokens", "/compact"] + (["/input_tokens"] if refuse == "successor" else []) + [
            "/compact", "/input_tokens", "", "/input_tokens", "/compact", "/input_tokens", ""]
        compact_wire = [body for path, body in seen if path.endswith("/compact")]
        assert compact_wire[0] == compact_wire[1]
        ordinary_wire = [body for path, body in seen if path.endswith("/responses")]
        assert [body["reasoning"]["effort"] for body in ordinary_wire] == ["low", "high", "high"]
        assert sum(item.get("type") == "compaction" and item.get("id") == "cmp_1" for item in ordinary_wire[1]["input"]) == 1
        assert sum(item.get("type") == "compaction" and item.get("id") == "cmp_2" for item in ordinary_wire[2]["input"]) == 1
        assert "private first answer" not in json.dumps(ordinary_wire[1]) and "second question" in json.dumps(ordinary_wire[1])
        if retained:
            for body in (ordinary_wire[1], compact_wire[2], ordinary_wire[2]):
                assert [item for item in body["input"] if item in retained] == retained
        assert "SYNTHETIC_WINDOW_1_" not in json.dumps(ordinary_wire[2]) and "third question" in json.dumps(ordinary_wire[2])
        assert not list((tmp_path / "data/core/history-outbox").glob("*.json"))
        archived = [json.loads(line) for file in (tmp_path / "data/conversation-history").glob("*.jsonl") for line in file.read_text().splitlines()]
        messages = [row for row in archived if row["type"] == "message"]
        assert len(messages) == len({row["message_id"] for row in messages}) == 4
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_native_bootstrap_uses_legacy_exclusive_runtime_lease(tmp_path):
    """Refusal occurs before deployment, key, provider or checkpoint work."""
    import fcntl
    from pal.packages.process import runtime_lease

    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root or not (Path(root) / "pal-native").is_file():
        pytest.skip("independent native bootstrap not built")
    cli = Path(root) / "pal-native"
    db = tmp_path / "pal.sqlite3"
    db.touch()
    command = [str(cli), "dialogue", "--runtime-root", str(tmp_path),
               "--deployment", str(tmp_path / "missing-deployment.json")]

    def attempt(stage):
        proc = subprocess.run(command, input="", capture_output=True, text=True, timeout=10)
        assert proc.returncode == 1, proc.stderr
        reply = json.loads(proc.stdout.splitlines()[0])
        assert reply["event"] == "error" and reply["stage"] == stage, reply
        assert db.stat().st_size == 0 and not (tmp_path / "data").exists()
        return reply

    with runtime_lease(tmp_path):
        # The native host must observe the exact legacy lease, not its
        # separate native directory fence.
        blocked = attempt("root_lock")
        assert blocked["lease_code"] == 5  # legacy_busy
        assert not blocked["directory_cleanup"] and not blocked["package_cleanup"] and not blocked["root_cleanup"]
    path = tmp_path / "packages" / ".runtime.lock"
    identity = path.stat().st_ino
    attempt("deployment")
    with runtime_lease(tmp_path):
        assert path.stat().st_ino == identity
    # Older native hosts use the root-directory lease. Keep that exclusion.
    fd = os.open(tmp_path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        assert attempt("root_lock")["lease_code"] == 1  # native_busy
    finally:
        os.close(fd)
    # Unexpected non-regular or symlink lock targets must never be used.
    path.unlink()
    victim = tmp_path / "unrelated"
    victim.write_text("unchanged")
    path.symlink_to(victim)
    assert attempt("root_lock")["lease_code"] == 3  # lock_open
    assert path.is_symlink() and victim.read_text() == "unchanged"
    path.unlink()
    os.mkfifo(path)
    assert attempt("root_lock")["lease_code"] in (3, 4)
    path.unlink()
    attempt("deployment")
    assert path.is_file()


@pytest.mark.parametrize("marker_kind", ["file", "directory", "dangling", "fifo"])
def test_native_bootstrap_refuses_pending_endpoint_migration_before_opening_owners(tmp_path, marker_kind):
    from pal.packages.process import runtime_lease

    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root or not (Path(root) / "pal-native").is_file():
        pytest.skip("independent native bootstrap not built")
    cli = Path(root) / "pal-native"
    db = tmp_path / "pal.sqlite3"
    db.write_bytes(b"private unconverted database fixture")
    marker = tmp_path / "endpoint-id-migration.json"
    if marker_kind == "file":
        marker.write_text('{"private":"opaque migration receipt"}')
    elif marker_kind == "directory":
        marker.mkdir()
    elif marker_kind == "dangling":
        marker.symlink_to("missing-target")
    else:
        os.mkfifo(marker)
    before = marker.lstat()
    command = [str(cli), "dialogue", "--runtime-root", str(tmp_path),
               "--deployment", str(tmp_path / "missing-deployment.json")]
    if os.environ.get("PAL_NATIVE_MIGRATION_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--track-fds=yes",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]

    # Refusal happens under the exact legacy lease, before reading either
    # the marker body or the malformed database, deployment or key.
    result = subprocess.run(command, input="", capture_output=True, text=True, timeout=30)
    assert result.returncode == 1, result.stderr
    assert [json.loads(line) for line in result.stdout.splitlines()] == [
        {"event": "error", "stage": "endpoint_migration", "migration_code": 0, "system": 0}
    ]
    after = marker.lstat()
    assert (after.st_ino, after.st_mode, after.st_size, after.st_mtime_ns) == (
        before.st_ino, before.st_mode, before.st_size, before.st_mtime_ns)
    assert db.read_bytes() == b"private unconverted database fixture"
    assert not (tmp_path / "data").exists()
    assert not (tmp_path / "secrets.json").exists()
    assert "opaque migration receipt" not in result.stdout + result.stderr
    if marker_kind == "file":
        assert marker.read_text() == '{"private":"opaque migration receipt"}'
        legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
        if legacy:
            assert subprocess.check_output(["git", "-C", legacy, "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
            prior = subprocess.run(
                [sys.executable, "-m", "pal.main", "llm", "list", "--runtime-root", str(tmp_path), "--json"],
                cwd=legacy, env=dict(os.environ, PYTHONPATH=str(Path(legacy) / "src")),
                capture_output=True, text=True, timeout=15)
            assert prior.returncode == 2 and "Incomplete endpoint migration" in prior.stderr
    # No orphan lock or irreversible change: the external migration owner
    # remains responsible for resolving the marker.
    with runtime_lease(tmp_path):
        pass
