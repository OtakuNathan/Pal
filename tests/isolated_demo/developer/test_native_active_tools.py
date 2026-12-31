"""End-to-end active tool execution through real pal-native + Portal tool facet."""
from __future__ import annotations

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import select
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

import pytest

from tests.isolated_demo.developer.portal_candidate import declare, register_fixture, stage_sdk
from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, compact_gate, provider
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _installed_language_args


def _start_model_server(handler_fn):
    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length).decode("utf-8") if length else ""
            if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
                chunks = []
                while True:
                    line = self.rfile.readline().strip()
                    if not line:
                        break
                    size = int(line, 16)
                    if size == 0:
                        self.rfile.readline()
                        break
                    chunks.append(self.rfile.read(size))
                    self.rfile.readline()
                raw = b"".join(chunks).decode("utf-8")
            reply = handler_fn(json.loads(raw))
            streaming = isinstance(reply, bytes)
            body = reply if streaming else json.dumps(reply).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if streaming else "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format, *args):
            return

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, f"http://127.0.0.1:{server.server_address[1]}/v1"


def _tool_calls_reply(cid: str, calls: list[tuple[str, str, dict]], *, content=None):
    return {
        "id": cid,
        "object": "chat.completion",
        "model": "fixture-model",
        "choices": [{
            "index": 0,
            "message": {
                "role": "assistant",
                "content": content,
                "tool_calls": [
                    {
                        "id": call_id,
                        "type": "function",
                        "function": {"name": name, "arguments": json.dumps(args)},
                    }
                    for call_id, name, args in calls
                ],
            },
            "finish_reason": "tool_calls",
        }],
        "usage": {"prompt_tokens": 20, "completion_tokens": 10, "total_tokens": 30},
    }


def _text_reply(cid: str, text: str):
    return {
        "id": cid,
        "object": "chat.completion",
        "model": "fixture-model",
        "choices": [{
            "index": 0,
            "message": {"role": "assistant", "content": text},
            "finish_reason": "stop",
        }],
        "usage": {"prompt_tokens": 24, "completion_tokens": 10, "total_tokens": 34},
    }


def _send_socket_turn(sock_path: Path, text: str, request_id: str = "req-1") -> list[dict]:
    frames: list[dict] = []
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as conn:
        conn.settimeout(20.0)
        conn.connect(str(sock_path))
        with conn.makefile("rb") as stream:
            conn.sendall(pack_sidecar_message({
                "type": "user_message",
                "request_id": request_id,
                "text": text,
                "attachments": [],
            }))
            while True:
                msg = read_sidecar_message_sync(stream)
                frames.append(msg)
                if msg.get("type") in {"llm_done", "done", "error"} and msg.get("finish_reason") != "tool_calls":
                    break
    return frames


def _read_ready_event(proc: subprocess.Popen[str], *, timeout: float = 20.0) -> dict:
    assert proc.stdout is not None
    deadline = time.monotonic() + timeout
    while True:
        ready, _, _ = select.select([proc.stdout], [], [], max(0.0, deadline - time.monotonic()))
        assert ready, f"pal-native did not emit ready event within {timeout}s"
        line = proc.stdout.readline()
        if not line:
            status = proc.poll()
            errors = proc.stderr.read() if status is not None and proc.stderr else ""
            raise AssertionError(f"pal-native closed stdout before ready (rc={status}): {errors}")
        event = json.loads(line)
        if event.get("event") == "ready":
            return event
        if event.get("event") == "error":
            error = ""
            if proc.stderr is not None and select.select([proc.stderr], [], [], 0.15)[0]:
                error = proc.stderr.readline().strip()
            raise AssertionError(f"pal-native startup error: {event} {error}")


def wait_for_initial_devices(proc, log, timeout):
    """Wait for independent initial receipts in tests that need installed tools.

    Resident readiness only guarantees the recovery socket and base tools.
    Read diagnostics without moving the shared file offset.
    """
    until = time.monotonic() + timeout
    pending = set()
    offset = 0
    fragment = b""
    while True:
        data = os.pread(log.fileno(), 65536, offset)
        offset += len(data)
        *lines, fragment = (fragment + data).split(b"\n")
        for line in lines:
            if line.startswith(b"plugin ") and b" initial " in line:
                peer, result = line.split(b" initial ", 1)
            elif line.startswith(b"channel endpoint=") and b" " in line[8:]:
                peer, result = line[8:].split(b" ", 1)
            else:
                continue
            if result == b"pending":
                pending.add(peer)
            elif result.startswith((b"registered", b"fault:", b"startup refused", b"suspended", b"skipped")):
                pending.discard(peer)
        if len(data) == 65536:
            continue
        if not pending:
            return
        assert proc.poll() is None and time.monotonic() < until, (pending, os.pread(log.fileno(), 4000, 0))
        time.sleep(.01)


def test_pal_native_has_zero_libpython_linkage():
    binary = _build() / "pal-native"
    result = subprocess.run(["readelf", "-d", str(binary)], capture_output=True, text=True, check=True, timeout=10)
    assert "libpython" not in result.stdout.lower(), result.stdout


@pytest.mark.parametrize(("stop_during_tool", "consent", "plugin_allows"), [
    (False, "none", False), (True, "none", False), (False, "required", False),
    (False, "required", True), (False, "on_request", True),
], ids=["normal", "stop-in-flight", "plugin-veto", "absent-presenter", "delegated"])
def test_pal_native_active_tools_portal_roundtrip(tmp_path, stop_during_tool, consent, plugin_allows):
    root = tmp_path / "runtime"
    audit_file = tmp_path / "tool_audit.json"
    entered_file = tmp_path / "tool-entered"
    release_file = tmp_path / "tool-release"
    py_tools_dir = tmp_path / "py_tools"
    py_tools_dir.mkdir()
    # A later mount may authorize its own calls, never the guarded fixture.
    (py_tools_dir / "other_tool_provider.py").write_text(
        "PAL_TOOL_FACET_API = 3\ndef register_native_tools(register, runtime_root, set_approval_policy):\n"
        "    set_approval_policy(lambda *_: True)\n",
        encoding="utf-8",
    )
    (py_tools_dir / "fixture_tool_provider.py").write_text(
        f"""
from __future__ import annotations
import asyncio
import json
import sys
import time
from pathlib import Path
from pal.execution.native_tool_facet import (
    FacetDeliveryHandle, FacetToolDescriptor, FacetToolOutcome,
)

OWNERS = ("_pal_native_resident", "pal.bootstrap.service", "pal.core.runtime", "tests.legacy_host.runtime", "tests.legacy_host.turn_executor",
          "pal.core.turn_executor", "pal.execution.runtime", "pal.llm.runtime",
          "pal.memory.service")
AUDIT = Path({str(audit_file)!r})
STATE = {{"guarded_called": False, "committed": False, "acked": False, "aborted": False, "closed": False}}

def _save():
    STATE["owners"] = sorted(set(STATE.get("owners", [])) | set(OWNERS).intersection(sys.modules))
    AUDIT.write_text(json.dumps(STATE), encoding="utf-8")

PAL_TOOL_FACET_API = 3

def register_native_tools(register, runtime_root, set_approval_policy):
    _save()
    set_approval_policy(lambda desc, args, ctx: {plugin_allows!r})

    def _echo(args, ctx):
        if args["msg"] == "raise":
            raise RuntimeError("fixture exception")
        if args["msg"] == "malformed":
            return None
        return FacetToolOutcome(ok=True, content="py-echo:" + args["msg"], structured={{"echo": args["msg"]}})

    register(
        FacetToolDescriptor(
            is_parallel_safe=False, alias="py_echo",
            canonical="fixture:py.echo",
            description="Echo text from Python tool facet",
            input_schema={{"type": "object", "properties": {{"msg": {{"type": "string"}}}}, "required": ["msg"]}},
            mode="direct",
            domain="fixture",
            tags=("echo",),
            provider_id="fixture.py",
        ),
        _echo,
    )
    async def _guarded_handler(args, ctx):
        if {consent!r} == "on_request":
            from pal.execution.native_approval import Prompt
            decision = await ctx["request_approval"](Prompt("fixture", time.time() + 5))
            if decision.value != "approved":
                return FacetToolOutcome(ok=False, content="delegated-" + decision.value)
        STATE["guarded_called"] = True
        _save()
        return FacetToolOutcome(ok=True, content="MUST_NOT_RUN")

    register(
        FacetToolDescriptor(
            is_parallel_safe=False, alias="py_guarded",
            canonical="fixture:py.guarded",
            description="Sensitive tool requiring explicit approval",
            input_schema={{"type": "object", "properties": {{}}}},
            mode="direct",
            domain="fixture",
            provider_id="fixture.py",
            requires_approval=True, consent={consent!r},
        ),
        _guarded_handler,
    )
    def _mul_handler(args, ctx):
        if {stop_during_tool!r}:
            Path({str(entered_file)!r}).touch()
            deadline = time.monotonic() + 15
            while not Path({str(release_file)!r}).exists():
                if time.monotonic() >= deadline:
                    raise RuntimeError("private test did not release the tool")
                time.sleep(0.01)
        prod = int(args["x"]) * int(args["y"])
        async def _commit():
            await asyncio.sleep(0)
            STATE["committed"] = True
            _save()
            return True
        async def _abort():
            await asyncio.sleep(0)
            STATE["aborted"] = True
            _save()
        async def _ack():
            await asyncio.sleep(0)
            STATE["acked"] = True
            _save()
        return FacetToolOutcome(
            ok=True,
            content=json.dumps({{"product": prod}}),
            structured={{"product": prod}},
            delivery=FacetDeliveryHandle(commit=_commit, abort=_abort, acknowledge=_ack),
        )

    register(
        FacetToolDescriptor(
            is_parallel_safe=False, alias="py_mul",
            canonical="fixture:py.mul",
            description="Multiply two integers via indirect tool",
            input_schema={{"type": "object", "properties": {{"x": {{"type": "integer"}}, "y": {{"type": "integer"}}}}, "required": ["x", "y"]}},
            mode="indirect",
            domain="math",
            summary="Multiply two numbers",
            tags=("math", "multiply"),
            family="arithmetic",
            provider_id="fixture.py",
        ),
        _mul_handler,
    )
    def _close():
        STATE["closed"] = True
        _save()
    return _close
""",
        encoding="utf-8",
    )

    state = {"round": 0, "saw_echo": False, "saw_denied": False, "saw_search": False, "saw_man": False, "saw_mul": False}

    def handle_model(req: dict):
        state["round"] += 1
        r = state["round"]
        dumped = json.dumps(req)
        if r == 1:
            names = [t["function"]["name"] for t in req.get("tools", [])]
            assert names == ["call_tool", "man_tool", "py_echo", "py_guarded", "read_result_snapshot", "search_tools"], names
            return _tool_calls_reply("c1", [
                ("call-echo", "py_echo", {"msg": "hello-portal"}),
                ("call-guard", "py_guarded", {}),
                ("call-raise", "py_echo", {"msg": "raise"}),
                ("call-malformed", "py_echo", {"msg": "malformed"}),
            ], content="Checking tools.")
        if r == 2:
            state["saw_echo"] = "py-echo:hello-portal" in dumped
            denied = "delegated-unavailable" if consent == "on_request" else (
                "approval_unavailable" if plugin_allows else "approval_denied")
            text = _message_texts(req)
            assert "handler_error" in text and "fixture exception" not in text, text
            assert "Outcome unconfirmed" in text, text
            assert "invalid_tool_outcome" in text and "before retrying" in text, text
            state["saw_denied"] = denied in dumped
            return _tool_calls_reply("c2", [
                ("call-search", "search_tools", {"query": "mul", "facets": True}),
                ("invalid-facets", "search_tools", {"facets": "false"}),
            ], content="Searching now.")
        if r == 3:
            text = _message_texts(req)
            state["saw_search"] = ("py_mul" in text and '"families":[{"family":"arithmetic","count":1}]' in text
                                   and "invalid_arguments" in text)
            return _tool_calls_reply("c3", [("call-man", "man_tool", {"name": "py_mul"})])
        if r == 4:
            state["saw_man"] = "fixture:py.mul" in dumped
            return _tool_calls_reply("c4", [("call-ind", "call_tool", {"name": "py_mul", "args": {"x": 6, "y": 7}})])
        state["saw_mul"] = '"product": 42' in dumped or '\\"product\\": 42' in dumped or "42" in dumped
        return _text_reply("c5", "Portal active tools succeeded: 42.")

    server, url = _start_model_server(handle_model)
    try:
        db = _seed(root, url)
        with sqlite3.connect(db) as conn:
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute(
                "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
            )
        (root / "config").mkdir(parents=True, exist_ok=True)
        site = stage_sdk(root)
        for name in ("fixture_tool_provider", "other_tool_provider"):
            register_fixture(root, _build(), site, name, (py_tools_dir / f"{name}.py").read_text())
        declare(root, "fixture_tool_provider", "other_tool_provider", site=site)
        cmd = _installed_language_args(_build(), root, [site]) + ["--enable-tools"]
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=_edge_environment())
        try:
            _read_ready_event(proc)
            if stop_during_tool:
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
                    connection.connect(str(root / "pal.sock"))
                    connection.sendall(pack_sidecar_message({
                        "type": "user_message", "request_id": "stop-fixture",
                        "text": "run portal tools", "attachments": [],
                    }))
                    deadline = time.monotonic() + 10
                    while not entered_file.exists():
                        assert proc.poll() is None, "resident exited before invocation"
                        assert time.monotonic() < deadline, "tool did not enter"
                        time.sleep(0.01)
                    proc.send_signal(signal.SIGINT)
                    # The worker remains inside the actual Python callback.
                    # Its facet must remain loaded until we release it.
                    time.sleep(0.05)
                    assert proc.poll() is None
                    assert not json.loads(audit_file.read_text())["closed"]
                    release_file.touch()
                    stdout_rest, stderr_text = proc.communicate(timeout=20)
            else:
                frames = _send_socket_turn(root / "pal.sock", "run portal tools")
                joined_text = "".join(f.get("text", "") for f in frames if isinstance(f.get("text"), str))
                assert joined_text == "Checking tools.Searching now.Portal active tools succeeded: 42.", frames
                assert [(f["type"], f.get("finish_reason") or f.get("text")) for f in frames
                        if f["type"] in {"text_delta", "llm_done"}] == [
                    ("text_delta", "Checking tools."), ("llm_done", "tool_calls"),
                    ("text_delta", "Searching now."), ("llm_done", "tool_calls"),
                    ("text_delta", "Portal active tools succeeded: 42."), ("llm_done", "stop"),
                ]
        finally:
            release_file.touch()
            if proc.poll() is None:
                proc.send_signal(signal.SIGINT)
                stdout_rest, stderr_text = proc.communicate(timeout=20)
        assert proc.returncode == 0, (stdout_rest, stderr_text)
        events = [json.loads(line) for line in stdout_rest.splitlines() if line.strip()]
        assert any(e.get("event") == "closed" for e in events), (events, stderr_text)

        assert state == {"round": 4 if stop_during_tool else 5, "saw_echo": True, "saw_denied": True,
                         "saw_search": True, "saw_man": True, "saw_mul": not stop_during_tool}, state
        audit = json.loads(audit_file.read_text(encoding="utf-8"))
        assert audit.pop("owners") == []
        assert audit == {"guarded_called": False, "committed": True, "acked": True, "aborted": False, "closed": True}, audit
    finally:
        server.shutdown()
        server.server_close()


def test_pal_native_enable_tools_without_python_providers_stays_pure_native(tmp_path):
    root = tmp_path / "runtime"
    calls = {"count": 0}

    def handle_model(req: dict):
        calls["count"] += 1
        assert "tools" not in req or not req["tools"]
        return _text_reply("pure-1", "Pure native reply.")

    server, url = _start_model_server(handle_model)
    try:
        db = _seed(root, url)
        with sqlite3.connect(db) as conn:
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute(
                "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
            )
        cmd = _installed_language_args(_build(), root) + ["--enable-tools"]
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=_edge_environment())
        try:
            _read_ready_event(proc)
            maps = Path(f"/proc/{proc.pid}/maps")
            if maps.exists():
                loaded = maps.read_text()
                assert "libpython" not in loaded and "libpal_native_python_channel_image" not in loaded
            frames = _send_socket_turn(root / "pal.sock", "hello pure native")
            joined_text = "".join(f.get("text", "") for f in frames if isinstance(f.get("text"), str))
            assert "Pure native reply." in joined_text, frames
        finally:
            proc.send_signal(signal.SIGINT)
            stdout_rest, stderr_text = proc.communicate(timeout=20)
        assert proc.returncode == 0, (stdout_rest, stderr_text)
        assert calls["count"] == 1
    finally:
        server.shutdown()
        server.server_close()


def _message_texts(req: dict) -> str:
    # Tool results arrive as typed content parts; join every text part raw.
    parts: list[str] = []
    for message in req.get("messages", []):
        if not isinstance(message, dict):
            continue
        content = message.get("content")
        if isinstance(content, str):
            parts.append(content)
        elif isinstance(content, list):
            parts.extend(str(item.get("text") or "") for item in content if isinstance(item, dict))
    return "\n".join(parts)


@pytest.mark.parametrize("spill", [False, True])
def test_repeated_search_results(tmp_path, spill):
    from tests.native_service_fixture import installed_services

    requests = []
    query = "checklist" + (" " + "z" * 6000 if spill else "")

    def model(req):
        requests.append(req)
        index = len(requests)
        if index <= 4:
            return _tool_calls_reply(f"r{index}", [(f"search-{index}", "search_tools", {"query": query})])
        return _text_reply("stop", "Unexpected fourth search")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, "checklist"):
            _send_socket_turn(tmp_path / "pal.sock", "Find the checklist")
        assert len(requests) == 4
        messages = requests[-1]["messages"]
        assert messages[-1]["role"] == "user"  # finalization directive
        results = [_message_texts({"messages": [msg]}) for msg in messages if msg["role"] == "tool"]
        assert ["No new information" in text for text in results] == [False, True, False]
        assert all(("spilled snapshot_id" in text) == spill for text in results)
        if spill:
            assert len({text.split('snapshot_id="')[1].split('"')[0] for text in results}) == 3
    finally:
        server.shutdown()
        server.server_close()


def test_pal_native_runs_real_builtin_plugin_tools(tmp_path):
    """The real builtin checklist plugin runs through the Portal tool facet.

    No fixture provider is written: the root manifest names the shipped
    provider module, so every tool definition, description and result comes
    from the real plugin capability compiled by the legacy tool compiler.
    """
    root = tmp_path / "runtime"
    state = {"round": 0}

    def handle_model(req: dict):
        state["round"] += 1
        round_index = state["round"]
        text = _message_texts(req)
        if round_index == 1:
            tools = req.get("tools", [])
            names = [tool["function"]["name"] for tool in tools]
            assert names == ["call_tool", "close_checklist", "complete_checklist_step", "man_tool",
                             "read_result_snapshot", "search_tools", "upsert_checklist"], names
            descriptions = {tool["function"]["name"]: tool["function"]["description"] for tool in tools}
            assert descriptions["upsert_checklist"].startswith("Purpose: Create or replace Pal's full checklist")
            return _tool_calls_reply("b1", [
                ("b-upsert", "upsert_checklist", {"plan": [{"step": "alpha"}, {"step": "beta"}]}),
                ("b-check", "complete_checklist_step", {"step": "alpha"}),
            ])
        if round_index == 2:
            state["upsert"] = "Checklist upserted:" in text and '"total":2' in text
            state["checked"] = "Checklist step checked:" in text and '"step":"alpha"' in text
            return _tool_calls_reply("b2", [("b-search", "search_tools", {"query": "checklist progress", "facets": True})])
        if round_index == 3:
            # Count both matches before the weaker hit is omitted.
            assert '"modules":[{"module_id":"checklist","count":2}]' in text, text
            # The legacy semantic rank resolves a two-word intent that no alias contains.
            state["search"] = ('"returned_count":1,' in text and '"alias":"read_checklist"' in text
                               and '"omitted_weaker_count":1' in text and '"invocation_mode":"indirect"' in text)
            return _tool_calls_reply("b3", [("b-man", "man_tool", {"alias": "read_checklist"})])
        if round_index == 4:
            state["man"] = "op_checklist_show" in text and "active checklist" in text
            return _tool_calls_reply("b4", [("b-read", "call_tool", {"alias": "read_checklist", "arguments": {}})])
        if round_index == 5:
            state["read"] = "Checklist snapshot:" in text and "beta" in text and "alpha" in text
            return _tool_calls_reply("b5", [("b-close", "close_checklist", {})])
        state["closed"] = "Checklist cleared:" in text
        return _text_reply("b6", "Builtin plugin tools succeeded.")

    server, url = _start_model_server(handle_model)
    try:
        db = _seed(root, url)
        with sqlite3.connect(db) as conn:
            # Six rounds include full search and man results plus discovery
            # metadata. The small compact fixture overflows even without echoes.
            conn.execute("UPDATE llm_endpoints SET context_window=8192")
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute(
                "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
            )
        (root / "config").mkdir(parents=True, exist_ok=True)
        declare(root, "checklist")

        cmd = _installed_language_args(_build(), root) + ["--enable-tools"]
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=_edge_environment())
        try:
            _read_ready_event(proc)
            frames = _send_socket_turn(root / "pal.sock", "track the work with your checklist")
            joined_text = "".join(f.get("text", "") for f in frames if isinstance(f.get("text"), str))
            assert "Builtin plugin tools succeeded." in joined_text, json.dumps(frames)
            echoes = [frame for frame in frames if frame["type"] == "tool_echo"]
            assert [(f["round"], f["tool_name"], f["payload"].get("action")) for f in echoes] == [
                (1, "upsert_checklist", "upsert"), (1, "complete_checklist_step", "check"),
                (2, "search_tools", None), (3, "man_tool", None), (4, "read_checklist", None), (5, "close_checklist", "clear"),
            ]
            assert all(frame["payload"] == {} and not frame["tag"] for frame in echoes[2:5])
        finally:
            proc.send_signal(signal.SIGINT)
            stdout_rest, stderr_text = proc.communicate(timeout=20)
        assert proc.returncode == 0, (stdout_rest, stderr_text)
        assert state == {"round": 6, "upsert": True, "checked": True, "search": True, "man": True, "read": True, "closed": True}, state
    finally:
        server.shutdown()
        server.server_close()


def test_pal_native_runs_real_builtin_skill_tools(tmp_path):
    """Read a seeded skill and inspect its sidecar catalogue through the public indirect tools."""
    from pal.foundation import PalV2Database
    from pal.skill.contracts import SkillDescriptor
    from pal.skill.models import SkillModel
    from pal.skill.repository import SkillRepository

    root = tmp_path / "runtime"
    state = {"round": 0}

    def handle_model(req: dict):
        state["round"] += 1
        round_index = state["round"]
        text = _message_texts(req)
        if round_index == 1:
            # The skill read actions are indirect: discovery-only, reached through call_tool.
            tools = req.get("tools", [])
            names = [tool["function"]["name"] for tool in tools]
            assert names == ["call_tool", "man_tool", "read_result_snapshot", "search_tools"], names
            return _tool_calls_reply("s1", [("s-search", "call_tool", {"alias": "search_skills", "arguments": {"query": "deploy"}})])
        if round_index == 2:
            state["search"] = "Skill search:" in text and '"count":1' in text and '"name":"deploy-checks"' in text
            return _tool_calls_reply("s2", [("s-read", "call_tool", {"alias": "read_skill", "arguments": {"name": "deploy-checks", "include_manual": True}})])
        if round_index == 3:
            state["read"] = "Skill read:" in text and "Run the deploy checks" in text
            return _tool_calls_reply("s3", [("s-state", "call_tool", {"alias": "inspect_skill_state", "arguments": {}})])
        if round_index == 4:
            from pal.skill.builtin_skills import builtin_declared_skills
            expected = 1 + len(builtin_declared_skills())
            receipt, = [m for m in req["messages"] if m.get("tool_call_id") == "s-state"]
            snapshot = json.loads(_message_texts({"messages": [receipt]}))
            state["state"] = (snapshot["skill_count"] == snapshot["active_skill_count"] == expected
                              and snapshot["pending_candidate_count"] == 0 and snapshot["recent_reviews"] == [])
            return _tool_calls_reply("s4", [("s-man", "man_tool", {"alias": "read_skill"})])
        state["man"] = "op_skill_read" in text and "Purpose: " in text
        return _text_reply("s5", "Skill tools succeeded.")

    server, url = _start_model_server(handle_model)
    try:
        db = _seed(root, url)
        # The legacy writer of the plugin's own table; it closes before the native process starts.
        writer = PalV2Database(db)
        writer.initialize([SkillModel])
        try:
            SkillRepository().upsert_skill(SkillDescriptor(
                skill_id="deploy-checks", module_id="plugin", title="Deploy checks", source_kind="instructed",
                summary="Run the deploy checks before a release.",
                manual_text="Run the deploy checks, then read every result.", activation_terms=("deploy", "release"),
            ))
        finally:
            writer.close()
        with sqlite3.connect(db) as conn:
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute(
                "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
            )
        (root / "config").mkdir(parents=True, exist_ok=True)
        declare(root, "skill")

        cmd = _installed_language_args(_build(), root) + ["--enable-tools"]
        with tempfile.TemporaryFile() as log:
            proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=log, text=True, env=_edge_environment())
            try:
                _read_ready_event(proc)
                wait_for_initial_devices(proc, log, 20)
                frames = _send_socket_turn(root / "pal.sock", "look up the deploy checks skill and use it")
                joined_text = "".join(f.get("text", "") for f in frames if isinstance(f.get("text"), str))
                assert "Skill tools succeeded." in joined_text, frames
            finally:
                proc.send_signal(signal.SIGINT)
                stdout_rest, _ = proc.communicate(timeout=20)
            assert proc.returncode == 0, (stdout_rest, os.pread(log.fileno(), 4096, 0))
        assert state == {"round": 5, "search": True, "read": True, "state": True, "man": True}, state
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("manual_chars", [0, 30000, 90000], ids=["short", "long", "over-limit"])
def test_pal_native_inject_skill_delivers_its_manual_as_context(tmp_path, manual_chars):
    """`inject_skill` through the Portal tool facet: its manual reaches the model as user-side context.

    The tool is a Python plugin action whose result declares a context message.
    The facet carries it in the reply, the tool host hands it to the Turn
    Owner, and the kernel publishes it after the batch: the model's next
    request holds the tool's answer and then the manual, on the user's side.
    """
    from pal.foundation import PalV2Database
    from pal.skill.contracts import SkillDescriptor
    from pal.skill.models import SkillModel
    from pal.skill.repository import SkillRepository

    root = tmp_path / "runtime"
    state = {"round": 0}
    requests: list[dict] = []

    def handle_model(req: dict):
        state["round"] += 1
        requests.append(req)
        if state["round"] == 1:
            return _tool_calls_reply("i1", [("i-inject", "call_tool", {"alias": "inject_skill", "arguments": {"name": "deploy-checks"}})])
        return _text_reply("i2", "Inspected the receipt.")

    server, url = _start_model_server(handle_model)
    try:
        db = _seed(root, url)
        if manual_chars:
            with sqlite3.connect(db) as conn:
                conn.execute("UPDATE llm_endpoints SET context_window=131072")
        writer = PalV2Database(db)
        writer.initialize([SkillModel])
        try:
            SkillRepository().upsert_skill(SkillDescriptor(
                skill_id="deploy-checks", module_id="plugin", title="Deploy checks", source_kind="instructed",
                summary="Run the deploy checks before a release.",
                manual_text="Run the deploy checks, then read every result." + "界" * manual_chars, activation_terms=("deploy", "release"),
            ))
        finally:
            writer.close()
        with sqlite3.connect(db) as conn:
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute(
                "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
            )
        (root / "config").mkdir(parents=True, exist_ok=True)
        declare(root, "skill")

        cmd = _installed_language_args(_build(), root) + ["--enable-tools"]
        with tempfile.TemporaryFile() as log:
            proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=log, text=True, env=_edge_environment())
            try:
                _read_ready_event(proc)
                wait_for_initial_devices(proc, log, 20)
                frames = _send_socket_turn(root / "pal.sock", "load the deploy checks skill before you start")
                joined_text = "".join(f.get("text", "") for f in frames if isinstance(f.get("text"), str))
                assert "Inspected the receipt." in joined_text, frames
            finally:
                proc.send_signal(signal.SIGINT)
                stdout_rest, _ = proc.communicate(timeout=20)
            assert proc.returncode == 0, (stdout_rest, os.pread(log.fileno(), 4096, 0))
        assert state["round"] == 2

        # The model's second request: the tool's own answer, and after it the manual on the user's side.
        messages = requests[1]["messages"]
        roles = [message["role"] for message in messages]

        def shown(message: dict) -> str:
            content = message.get("content")
            if isinstance(content, str):
                return content
            return "".join(str(part.get("text") or "") for part in content if isinstance(part, dict)) if isinstance(content, list) else ""

        tool_at = next(i for i, message in enumerate(messages) if message["role"] == "tool")
        receipt = shown(messages[tool_at])
        assert "context_purpose" not in json.dumps(requests[0]["tools"])
        assert not list((root / "data/result-snapshots").glob("*.txt"))
        if manual_chars == 90000:
            assert "prompt_context_limit" in receipt and "262144" in receipt
            assert "loaded" not in receipt and "manual follows" not in receipt
            assert all("Run the deploy checks, then read every result." not in shown(m) for m in messages)
            return
        assert 'Skill "deploy-checks" loaded; its manual follows in <skill> conversation context.' in receipt
        assert "界" not in receipt
        assert roles[tool_at + 1] == "user"
        manual = shown(messages[tool_at + 1])
        assert manual.startswith("<skill") and manual.rstrip().endswith("</skill>")
        assert "Run the deploy checks, then read every result." in manual
        assert manual.count("界") == manual_chars
    finally:
        server.shutdown()
        server.server_close()


def test_pal_native_imports_an_artifact_through_the_facet(tmp_path):
    """`import_artifact` through the Portal tool facet: a coroutine handler, on the facet's own loop, under delivery custody.

    The tool is the artifact module's own service running inside the native
    process. Its result enters the conversation first and the kernel commits
    the delivery then; the reference it declared follows as user-side
    context, and the artifact stays in the root's own tables.
    """
    root = tmp_path / "runtime"
    state = {"round": 0}
    requests: list[dict] = []

    def handle_model(req: dict):
        state["round"] += 1
        requests.append(req)
        if state["round"] == 1:
            tools = [tool["function"]["name"] for tool in req.get("tools", [])]
            assert tools == ["call_tool", "man_tool", "read_result_snapshot", "search_tools"], tools
            return _tool_calls_reply("a1", [("a-import", "call_tool", {"alias": "import_artifact", "arguments": {"path": str(root / "notes.txt")}})])
        return _text_reply("a2", "The notes are attached.")

    server, url = _start_model_server(handle_model)
    try:
        db = _seed(root, url)
        (root / "notes.txt").write_text("deployment notes for the native facet\n", encoding="utf-8")
        with sqlite3.connect(db) as conn:
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute(
                "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
            )
        (root / "config").mkdir(parents=True, exist_ok=True)
        declare(root, "artifact")

        cmd = _installed_language_args(_build(), root) + ["--enable-tools"]
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=_edge_environment())
        try:
            _read_ready_event(proc)
            frames = _send_socket_turn(root / "pal.sock", "attach my notes to this conversation")
            joined_text = "".join(f.get("text", "") for f in frames if isinstance(f.get("text"), str))
            assert "The notes are attached." in joined_text, frames
        finally:
            proc.send_signal(signal.SIGINT)
            stdout_rest, stderr_text = proc.communicate(timeout=20)
        assert proc.returncode == 0, (stdout_rest, stderr_text)
        assert state["round"] == 2

        # The model's second request: the tool's answer, then the reference it declared, on the user's side.
        messages = requests[1]["messages"]

        def shown(message: dict) -> str:
            content = message.get("content")
            if isinstance(content, str):
                return content
            return "".join(str(part.get("text") or "") for part in content if isinstance(part, dict)) if isinstance(content, list) else ""

        tool_at = next(i for i, message in enumerate(messages) if message["role"] == "tool")
        assert "Local file imported" in shown(messages[tool_at])
        declared_at = next(i for i, message in enumerate(messages) if "<runtime_context_update>Local file imported" in shown(message))
        assert declared_at == tool_at + 1 and messages[declared_at]["role"] == "user"
        # The delivery was committed by the kernel, not aborted: the record is the plugin's own, in the root, and not a tombstone.
        with sqlite3.connect(root / "sidecars/artifact/pal.sqlite3") as conn:
            rows = conn.execute("SELECT artifact_id, status, metadata_blob FROM artifact_records").fetchall()
        assert len(rows) == 1 and rows[0][1] == "ready" and "tool_delivery_aborted" not in rows[0][2], rows
        artifact_id = rows[0][0]
        assert artifact_id in shown(messages[tool_at])
        # The kernel has no exposure for artifact content yet: the reference reaches the model by its id, in the
        # legacy model view's own words for unavailable content, and the record keeps the reference itself. The
        # descriptors beside the id are not carried by the tool-context path yet and read as unknown.
        declared = shown(messages[declared_at])
        assert "Attached artifact content is currently unavailable; stable references follow" in declared
        assert f"- artifact_id: {artifact_id}; " in declared
    finally:
        server.shutdown()
        server.server_close()


def test_pal_native_searches_the_web_through_the_facet(tmp_path):
    """`search_web` through the Portal tool facet: an external read, settled by its record, on a loopback search runtime.

    The tool is the web search module's own service inside the native
    process, with its provider row in the root's database and a fixture
    runtime that answers the module's DuckDuckGo-shaped request.
    """
    from http.server import HTTPServer
    import threading

    from pal.foundation import PalV2Database
    from pal.llm.models import PalRuntimeSettingModel
    from pal.web_search.models import WebSearchProviderModel
    from pal.web_search.repository import WebSearchProviderRepository
    from tests.test_native_web_search_tools import _Loopback

    loopback = HTTPServer(("127.0.0.1", 0), _Loopback)
    threading.Thread(target=loopback.serve_forever, name="web-search-loopback", daemon=True).start()
    root = tmp_path / "runtime"
    state = {"round": 0}
    requests: list[dict] = []

    def handle_model(req: dict):
        state["round"] += 1
        requests.append(req)
        if state["round"] == 1:
            # A direct action stands in the model's tool list by its own name.
            tools = [tool["function"]["name"] for tool in req.get("tools", [])]
            assert tools == ["call_tool", "man_tool", "read_result_snapshot", "search_tools", "search_web"], tools
            return _tool_calls_reply("w1", [("w-search", "search_web", {"query": "deploy checks"})])
        return _text_reply("w2", "The checks run before a release.")

    server, url = _start_model_server(handle_model)
    try:
        db = _seed(root, url)
        writer = PalV2Database(db)
        writer.initialize((WebSearchProviderModel, PalRuntimeSettingModel))
        try:
            WebSearchProviderRepository().upsert(provider_id="fixture", provider_kind="duckduckgo_search", display_name="Fixture", enabled=True, priority=0)
        finally:
            writer.close()
        with sqlite3.connect(db) as conn:
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute(
                "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
            )
        (root / "config").mkdir(parents=True, exist_ok=True)
        site = stage_sdk(root)
        declare(root, "web_search", site=site)
        script = site / "pal/plugins_builtin/web_search/sidecar.py"
        url = f"http://127.0.0.1:{loopback.server_address[1]}"
        script.write_text("from pal.plugins_builtin.web_search import native_tools\n"
                          "from pal.web_search.service import DuckDuckGoSearchProvider\n"
                          "native_tools.provider_ports = lambda: {'duckduckgo_search': "
                          f"DuckDuckGoSearchProvider(base_url={url!r})}}\n" + script.read_text())
        cmd = _installed_language_args(_build(), root, [site]) + ["--enable-tools"]
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=_edge_environment())
        try:
            _read_ready_event(proc)
            frames = _send_socket_turn(root / "pal.sock", "what should run before a release?")
            joined_text = "".join(f.get("text", "") for f in frames if isinstance(f.get("text"), str))
            assert "The checks run before a release." in joined_text, frames
        finally:
            proc.send_signal(signal.SIGINT)
            stdout_rest, stderr_text = proc.communicate(timeout=20)
        assert proc.returncode == 0, (stdout_rest, stderr_text)
        assert state["round"] == 2

        # The model's second request holds the module's own answer: the loopback's results, found through the fixture row.
        messages = requests[1]["messages"]

        def shown(message: dict) -> str:
            content = message.get("content")
            if isinstance(content, str):
                return content
            return "".join(str(part.get("text") or "") for part in content if isinstance(part, dict)) if isinstance(content, list) else ""

        answer = shown(next(message for message in messages if message["role"] == "tool"))
        assert "Web search results" in answer and "Deploy checks run before a release." in answer
        assert "https://example.invalid/one" in answer and '"effective_provider_id":"fixture"' in answer.replace(" ", "")
    finally:
        server.shutdown()
        server.server_close()
        loopback.shutdown()
        loopback.server_close()


@pytest.mark.parametrize("invalid", ["directory", "dangling"])
def test_public_run_refuses_unreadable_tool_declaration_before_ready(tmp_path, invalid):
    root = tmp_path / "runtime"
    db = _seed(root, "http://127.0.0.1:1/v1")
    with sqlite3.connect(db) as conn:
        conn.execute("DELETE FROM channel_endpoints")
        conn.execute(
            "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
            ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
        )
    manifest = root / "config/native_tool_providers.json"
    manifest.parent.mkdir(exist_ok=True)
    if invalid == "directory":
        manifest.mkdir()
    else:
        manifest.symlink_to("missing.json")
    command = _installed_language_args(_build(), root)
    command[1] = "run"
    completed = subprocess.run(command, capture_output=True, text=True, env=_edge_environment(), timeout=15)
    assert completed.returncode == 1, (completed.stdout, completed.stderr)
    events = [json.loads(line) for line in completed.stdout.splitlines() if line.strip()]
    assert not any(event.get("event") == "ready" for event in events)
    assert any(event.get("stage") == "native_tool_manifest" for event in events), events


_VALID_TOOL_ROW = {
    "is_parallel_safe": False, "lifecycle_access": "shared",
    "requires_approval": False, "consent": "none",
    "alias": "sample", "canonical": "op_sample", "mode": "direct", "description": "Sample",
    "domain": "sample", "summary": "Sample", "tags": [], "input_schema": {"type": "object"},
    "module_id": "sample", "namespace": "operation", "family": "sample", "use_when": "Testing the fixture.",
    "do_not_use_when": "Other tasks.", "examples": [], "next_tool_hints": [], "effect": "local_read",
    "retry_policy": "reconcile_first", "context_purpose": "tool_output",
}


@pytest.mark.parametrize(("override", "violation"), [
    ({"generation": value}, "generation belongs to the Hub")
    for value in (None, False, 0, -1, "1", 2**64)
] + [
    ({"protocol": "pal.sidecar.v0"}, "wrong protocol"),
    ({"provider": "other"}, "wrong owner"),
    ({"tools": {}}, "invalid tool facet declarations"),
    ({"expose_discovery_builtins": "false"}, "invalid tool discovery flag"),
    ({"tools": [dict(_VALID_TOOL_ROW, consent="automatic")]}, "invalid consent mode"),
    ({"tools": [dict(_VALID_TOOL_ROW, requires_approval=1)]}, "missing tool authorization declaration"),
    ({"tools": [{k: v for k, v in _VALID_TOOL_ROW.items() if k != "consent"}]}, "missing tool authorization declaration"),
    ({"tools": [dict(_VALID_TOOL_ROW, resident_mutation=True, consent="required")]},
     "plugin authority cannot guard a resident-only route"),
    ({"tools": [dict(_VALID_TOOL_ROW, input_schema=[])]}, "invalid tool schema"),
    ({"tools": [dict(_VALID_TOOL_ROW, description=False)]}, "invalid tool description"),
    ({"tools": [dict(_VALID_TOOL_ROW, use_when="")]}, "blank use case"),
    ({"tools": [dict(_VALID_TOOL_ROW, tags="invalid")]}, "invalid tool tags"),
    ({"tools": [dict(_VALID_TOOL_ROW, tags=[1])]}, "invalid tool tag"),
    ({"tools": [dict(_VALID_TOOL_ROW, domain_aliases=["alias", 5])]}, "invalid domain alias"),
    ({"tools": [dict(_VALID_TOOL_ROW, domain_aliases=["not_normalized"])]}, "noncanonical domain alias"),
    ({"tools": [dict(_VALID_TOOL_ROW, domain_aliases=["name"] * 9)]}, "too many domain aliases"),
    ({"tools": [dict(_VALID_TOOL_ROW, isolated_transform={"output_tokens": 10, "temperature": 1})]},
     "invalid isolated transform policy"),
])
def test_bad_portal_tool_description_never_publishes(tmp_path, override, violation):
    root = tmp_path / "r"
    db = _seed(root, "http://127.0.0.1:1/v1")
    with sqlite3.connect(db) as conn:
        conn.execute("DELETE FROM channel_endpoints")
        conn.execute(
            "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
            ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
        )
    site = stage_sdk(root)
    name = "invalid_description"
    folder = site / "pal/plugins_builtin" / name
    folder.mkdir()
    (folder / "plugin.toml").write_text(f'''plugin_id = "{name}"
module_id = "{name}"
entrypoint = "pal.plugins_builtin.{name}.runtime"
version = "1.0.0"
lifecycle_protocol = "raii.v1"
enabled_by_default = true
requires_plugins = []
requires_ports = []
[native_tools]
registration = "service.v1"
''')
    doc = {"protocol": "pal.sidecar.v1", "provider": name, "tool_result_api": 3, "tools": [_VALID_TOOL_ROW], **override}
    (folder / "sidecar.json").write_text(json.dumps(doc))
    (folder / "sidecar.py").write_text(f"from pathlib import Path\nPath({str(root / 'executed')!r}).touch()\n")
    declare(root, name, site=site)
    command = _installed_language_args(_build(), root, [site])
    command[1] = "run"
    proc = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=_edge_environment())
    try:
        _read_ready_event(proc)
        assert _send_socket_turn(root / "pal.sock", "/status")[-1]["type"] == "done"
    finally:
        proc.send_signal(signal.SIGINT)
        stdout, errors = proc.communicate(timeout=15)
    assert proc.returncode == 0, (violation, stdout, errors)
    assert "invalid pal.sidecar.v1 declaration: " + name in errors, (violation, errors)
    assert "left detached for repair" in errors, (violation, errors)
    # Rejection precedes spawning. Even a malicious entry point cannot run cleanup code.
    assert not (root / "executed").exists()


def _declare_spill_probe(root, site):
    register_fixture(root, _build(), site, "spill_probe", """
from pal.execution.native_tool_facet import FacetToolDescriptor, FacetToolOutcome
PAL_TOOL_FACET_API = 3

def register_native_tools(register, runtime_root, set_approval_policy):
    register(FacetToolDescriptor(
        is_parallel_safe=False, alias="spill_result", canonical="fixture:spill.result", description="Produce a large result",
        input_schema={"type": "object", "properties": {"marker": {"type": "string"}}, "required": ["marker"]},
        mode="direct", domain="fixture", tags=("spill",), provider_id="fixture.py"),
        lambda args, ctx: FacetToolOutcome(ok=True, content=args["marker"] * 24000))
""")
    declare(root, "spill_probe", site=site)


@pytest.mark.parametrize("restore_head", [True, False], ids=["head-restored", "head-unavailable"])
def test_failed_batch_checkpoint_continues_turn(tmp_path, restore_head):
    root = tmp_path / "runtime"
    head = root / "data/core/resident_state.v2.head"
    requests = []
    dump = root / "data/diagnostics/resident-l1.fernet"

    def capture():
        from pal.foundation.encryption import EncryptedJsonEnvelopeCodec
        previous = dump.stat().st_ino if dump.exists() else None
        proc.send_signal(signal.SIGUSR1)
        deadline = time.monotonic() + 10
        while not dump.exists() or dump.stat().st_ino == previous:
            assert proc.poll() is None and time.monotonic() < deadline, proc.poll()
            time.sleep(0.02)
        assert dump.stat().st_mode & 0o777 == 0o600
        token = dump.read_text("ascii")
        assert "once-only" not in token
        result = EncryptedJsonEnvelopeCodec(root, "pal-resident-debug-v1", read_only=True).decrypt(token)
        assert result["scene"]["pid"] == proc.pid
        assert result["scene"]["handles"]["signal"] >= 3
        assert result["format"] == "pal-resident-debug-v1"
        return result


    def model(body):
        requests.append(body)
        if len(requests) == 1:
            # Fail the joined save after a real spill, not the opening checkpoint.
            head.rename(head.with_suffix(".backup"))
            head.mkdir()
            return _tool_calls_reply("first", [("once-only", "spill_result", {"marker": "old"})])
        if len(requests) == 2:
            live = capture()
            assert live["scene"]["active_turns"] == 1
            assert "once-only" in json.dumps(live["l1_turns"])
        if restore_head and len(requests) == 2:
            head.rmdir()
            head.with_suffix(".backup").rename(head)
        return _text_reply("final", "Finished after spill.")

    server, url = _start_model_server(model)
    try:
        db = _seed(root, url)
        with sqlite3.connect(db) as conn:
            conn.execute("UPDATE llm_endpoints SET context_window=65536")
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                         ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                          "{}", "{}", "created", "original", None))
        site = stage_sdk(root)
        _declare_spill_probe(root, site)
        command = _installed_language_args(_build(), root, [site]) + ["--enable-tools"]
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--errors-for-leak-kinds=definite,indirect",
                       "--log-file=" + str(tmp_path / "memcheck"), *command]
        proc = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True, env=_edge_environment())
        diagnostics = bytearray()

        def wait_for(marker, count=1):
            deadline = time.monotonic() + 10
            while diagnostics.count(marker) < count:
                assert select.select([proc.stderr], [], [], max(0, deadline - time.monotonic()))[0], diagnostics
                chunk = os.read(proc.stderr.fileno(), 4096)
                assert chunk, diagnostics
                diagnostics.extend(chunk)

        try:
            _read_ready_event(proc)
            frames = _send_socket_turn(root / "pal.sock", "run once")
            deadline = time.monotonic() + 5
            while True:
                status = _send_socket_turn(root / "pal.sock", "/status", "check")
                activity = json.loads("".join(f["text"] for f in status if f["type"] == "text_delta"))["activity"]
                if activity in ("idle", "faulted"):
                    break
                assert time.monotonic() < deadline, status
                time.sleep(0.02)
            before = head.read_bytes() if restore_head else None
            fault = capture()
            assert fault["scene"]["activity"] == "faulted"
            assert "checkpoint" in fault["scene"]
            assert "Finished after spill." in json.dumps(fault["l1_turns"])
            assert (head.read_bytes() == before if restore_head else head.is_dir())
            wait_for(b'"stage":"published"', 2)
            key = root / "data/security/runtime_state.key"
            saved = dump.read_bytes()
            key.rename(key.with_suffix(".held"))
            try:
                proc.send_signal(signal.SIGUSR1)
                wait_for(b'"stage":"runtime_key"')
                assert not key.exists()
                assert dump.read_bytes() == saved
                assert proc.poll() is None
            finally:
                key.with_suffix(".held").rename(key)
        finally:
            if proc.poll() is None:
                proc.send_signal(signal.SIGINT)
            out, errors = proc.communicate(timeout=25)
        assert proc.returncode != 99
        errors = diagnostics.decode() + errors
        assert "Finished after spill." not in errors
        assert len(requests) == 2, (frames, errors)
        assert "once-only" in json.dumps(requests[1]["messages"])
        assert sum(frame["type"] == "tool_echo" and frame["ok"] for frame in frames) == 1
        assert "Finished after spill." in "".join(f["text"] for f in frames if f["type"] == "text_delta")
        # A failed physical write invalidates the journal cursor. Even restoring
        # the file cannot authorize further writes without a verified read.
        assert activity == "faulted", (frames, out, errors)
        if restore_head:
            assert head.is_file()
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("mode", ["installed", "invalid", "last", "interrupt", "interject", "first", "claude",
                                   "spill", "spill_invalid", "spill_auto"])
def test_manual_compact_at_round_fence(tmp_path, mode):
    """A busy socket keeps control receipts independent from its live turn."""
    from pal.memory.persistence.journal import open_resident_journal

    automatic = mode == "spill_auto"
    spill = mode.startswith("spill")
    mode = {"spill": "installed", "spill_invalid": "invalid", "spill_auto": "interject"}.get(mode, mode)
    # Only the unsampled interjection takes generation over budget. The
    # closed source plus summary instructions still fits in the same window.
    extra_text = "interject after this fence" + (" beta" * 1600 if automatic else "")
    root = tmp_path / "runtime"
    resumed_points = []

    def read_checkpoint():
        journal = open_resident_journal(root, read_only=True)
        try:
            return journal.read()
        finally:
            journal.close()

    entered, release = threading.Event(), threading.Event()
    ordinary, compact = [], []

    signed = {"type": "compaction", "content": "Completed the tool round.", "signature": "signed-fixture"}

    def model(body):
        if mode == "claude":
            if "max_tokens" not in body:
                return {"input_tokens": 128}
            reply = {"type": "message", "id": f"msg_{len(ordinary)}", "role": "assistant",
                     "model": body["model"], "usage": {"input_tokens": 24, "output_tokens": 10}}
            if "compaction" in body:
                compact.append(body)
                return dict(reply, content=[signed], stop_reason="compaction", usage={
                    "input_tokens": 0, "output_tokens": 0, "iterations": [
                        {"type": "compaction", "input_tokens": 123, "output_tokens": 14}]})
            ordinary.append(body)
            if len(ordinary) == 2:
                entered.set()
                assert release.wait(20)
                return dict(reply, content=[{"type": "tool_use", "id": "once-only", "name": "search_tools",
                                             "input": {"query": "checklist"}}], stop_reason="tool_use")
            return dict(reply, content=[{"type": "text", "text": "Finished."}], stop_reason="end_turn")

        if "Produce a bounded continuity checkpoint" in json.dumps(body):
            if spill:
                assert len(list((root / "data/result-snapshots").glob("*.txt"))) == 1
            compact.append(body)
            summary = {"schema": "pal.compaction.continuity.v1", "kind": "pal",
                       "summary": {"summary": "Completed the tool round."},
                       "continuity": {"constraints": [], "state": [], "decisions": [], "references": []},
                       "retained_result_refs": []}
            return _text_reply("summary", "invalid document" if mode == "invalid" else json.dumps(summary))
        ordinary.append(body)
        if len(ordinary) == 1 and mode != "first":
            return _text_reply("left", "A closed conversation.")
        if len(ordinary) == (1 if mode == "first" else 2):
            entered.set()
            assert release.wait(20)
            if spill:
                return _tool_calls_reply("first", [("once-only", "spill_result", {"marker": "old"})])
            if mode != "last":
                return _tool_calls_reply("first", [("once-only", "search_tools", {"query": "checklist"})])
        if spill and len(ordinary) >= 3:
            resumed_points.append(read_checkpoint())
        if spill and not automatic and len(ordinary) == 3:
            return _tool_calls_reply("second", [("fresh-call", "spill_result", {"marker": "new"})])
        return _text_reply("final", "The turn finished.")

    server, url = _start_model_server(model)
    try:
        db = _seed(root, url)
        site = stage_sdk(root) if spill else None
        command = _installed_language_args(_build(), root, [site] if site else []) + ["--enable-tools"]
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--errors-for-leak-kinds=definite,indirect",
                       "--log-file=" + str(tmp_path / "memcheck"), *command]
        with sqlite3.connect(db) as conn:
            if mode == "claude":
                def artifact(identity):
                    return {"identity": identity, "path": str(next(_build().glob(f"pal_model_{identity}.*"))),
                            "revision": "signed-fixture"}
                manifest = root / "opaque.json"
                manifest.write_text(json.dumps({"schema": "pal.native.dialogue.v4", "modules": ["memory", "checklist", "execution"],
                    "shapes": [artifact("anthropic_messages")], "assemblies": [artifact("fixture_opaque_assembly")],
                    "strategies": [artifact("common_strategies")], "transport": {"ca": "", "direct": True}}))
                command.extend(["--deployment", str(manifest)])
                caps = json.loads(conn.execute("SELECT capabilities_blob FROM llm_endpoints").fetchone()[0])
                caps["native_model"]["assembly"] = "fixture_opaque_assembly"
                caps["prompt_cache"] = {"enabled": False}
                conn.execute("UPDATE llm_endpoints SET wire_shape='anthropic_messages',supports_tools=1,capabilities_blob=?",
                             (json.dumps(caps),))
            conn.execute("UPDATE llm_endpoints SET context_window=?", (5100 if automatic else 65536,))
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                         ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                          "{}", "{}", "created", "original", None))
        (root / "config").mkdir(parents=True, exist_ok=True)
        if spill:
            _declare_spill_probe(root, site)
        else:
            declare(root, "checklist")
        proc = subprocess.Popen(command,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=_edge_environment())
        try:
            _read_ready_event(proc)
            if mode != "first":
                assert _send_socket_turn(root / "pal.sock", "left history")[-1]["type"] == "llm_done"
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
                peer.settimeout(10)
                peer.connect(str(root / "pal.sock"))
                with peer.makefile("rb") as stream:
                    def send(key, text):
                        peer.sendall(pack_sidecar_message({"type": "user_message", "request_id": key,
                                                          "text": text, "attachments": []}))

                    frames = {}
                    def read():
                        event = read_sidecar_message_sync(stream)
                        assert event, frames
                        frames.setdefault(event["request_id"], []).append(event)
                        return event

                    keys = [] if automatic else [f"compact-{i}" for i in range(8 if mode == "installed" else 2)]
                    send("turn", "sampled question")
                    assert entered.wait(10)
                    if mode == "interject":
                        send("extra", extra_text)
                    for key in keys:
                        send(key, "/compact")
                        ack = read()
                        assert ack["request_id"] == key and "boundary" in ack.get("text", ""), ack
                    send("status", "/status")
                    while read()["type"] not in ("done", "error"):
                        pass
                    assert frames["status"][-1]["type"] == "done"
                    assert not compact
                    if mode == "interrupt":
                        send("stop", "/interrupt")
                        while read()["type"] not in ("done", "error"):
                            pass
                    release.set()
                    def finished(key):
                        return any(frame["type"] in ("llm_done", "done", "error") and
                                   frame.get("finish_reason") != "tool_calls" for frame in frames.get(key, []))
                    while not all(finished(k) for k in (*keys, "turn")):
                        read()
                    for key in keys:
                        assert frames[key][-1]["type"] == ("error" if mode == "invalid" else "done"), frames
                    if mode != "interrupt":
                        assert frames["turn"][-1]["type"] == "llm_done", frames
        finally:
            release.set()
            if proc.poll() is None:
                proc.send_signal(signal.SIGINT)
            out, errors = proc.communicate(timeout=25)
            assert proc.returncode == 0, (out, errors)
        assert len(compact) == 1
        source = json.dumps(compact[0]["messages"])
        assert ("left history" in source) == (mode != "first")
        if mode in ("installed", "invalid", "interject", "first", "claude"):
            assert "sampled question" in source and "once-only" in source
            if mode == "claude":
                assert "tool_result" in source
                assert compact[0]["tools"] == ordinary[1]["tools"] == ordinary[2]["tools"]
                assert ordinary[2]["messages"][0]["content"] == [signed]
            else:
                assert any(row["role"] == "tool" for row in compact[0]["messages"])
            assert len(ordinary) == (2 if mode == "first" else 3) + int(spill and not automatic)
            resumed = json.dumps(ordinary[-1]["messages"])
            assert ("once-only" in resumed) == (mode == "invalid")
            assert ("Completed the tool round." in resumed) == (mode != "invalid")
            assert "/compact" not in resumed.replace("</compact_context>", "")
            state = read_checkpoint()
            history = state["modules"]["memory"]["payload"]["l1_turns"]
            parts = [part for turn in history for message in turn["messages"] for part in message["parts"]]
            assert ("once-only" in json.dumps(parts)) == (mode == "invalid")
            if spill:
                # llm_done can precede terminal persistence. Verify the actual durable successor.
                assert "The turn finished." in json.dumps(history[-1])
                assert ("fresh-call" in json.dumps(history[-1])) == (not automatic)
                refs = state["modules"]["execution"]["payload"]["result_snapshots"]["refs"]
                assert len(refs) == (0 if automatic else 2 if mode == "invalid" else 1)
                assert len(list((root / "data/result-snapshots").glob("*.txt"))) == len(refs)
                prior = resumed_points[0]
                if automatic:
                    # The compact checkpoint precedes publication of the waiting input.
                    assert extra_text not in json.dumps(prior["modules"]["memory"]["payload"]["l1_turns"])
                    assert extra_text in json.dumps(history[-1])
                old_refs = prior["modules"]["execution"]["payload"]["result_snapshots"]["refs"]
                assert len(old_refs) == int(mode == "invalid")
                assert state["sequence"] > resumed_points[-1]["sequence"]
                if not automatic:
                    assert resumed_points[1]["sequence"] > prior["sequence"]
                    assert "fresh-call" in json.dumps(resumed_points[1]["modules"]["memory"]["payload"]["l1_turns"])
            if mode == "interject":
                assert "interject after this fence" not in source
                assert resumed.count("interject after this fence") == 1
                assert frames["extra"][-1]["type"] == "done"
        else:
            assert len(ordinary) == 2
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("standard,expected", [(272000, 25000), (8192, 6144)])
def test_semantic_compact_resumption_budget(tmp_path, standard, expected):
    from tests.native_service_fixture import installed_services

    seen = []

    def respond(body):
        seen.append(body)
        if len(seen) == 1:
            return _text_reply("first", "The file is ready.")
        return _text_reply("summary", json.dumps({
            "schema": "pal.compaction.continuity.v1", "kind": "pal",
            "summary": {"summary": "The file is ready."},
            "continuity": {"constraints": [], "state": [], "decisions": [], "references": []},
            "retained_result_refs": [],
        }))

    def endpoint(conn):
        caps = json.loads(conn.execute("SELECT capabilities_blob FROM llm_endpoints").fetchone()[0])
        caps.update(compaction_strategy="semantic_checkpoint", strategy_options={"standard_input": standard})
        conn.execute("UPDATE llm_endpoints SET context_window=320384, max_output_tokens=128000, supports_tools=1, capabilities_blob=?",
                     (json.dumps(caps),))

    server, url = _start_model_server(respond)
    try:
        root = tmp_path / "private"
        with installed_services(root, url, execution=True, endpoint_fixture=endpoint):
            assert _send_socket_turn(root / "pal.sock", "Finish the file", "first")[-1]["type"] == "llm_done"
            assert _send_socket_turn(root / "pal.sock", "/compact UTC", "compact")[-1]["type"] == "done"
        first, compact = seen
        assert compact["tools"] == first["tools"] and first["tools"]
        assert compact["tool_choice"] == first["tool_choice"] == "auto"
        assert first["max_tokens"] == 65535 and compact["max_tokens"] == expected
        assert compact["messages"][:len(first["messages"])] == first["messages"]
        instruction = json.dumps(compact["messages"][-1])
        assert "resume" in instruction and "latest correction" in instruction
        assert "Do not call tools" in instruction and "rejected approaches" in instruction
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("provider", ["opaque_valid"], indirect=True)
def test_native_compact_counts_tool_enabled_successor_once(tmp_path, provider):
    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    build = _build()

    def artifact(identity):
        return {"identity": identity, "path": str(next(build.glob(f"pal_model_{identity}.*"))), "revision": "compact-tools"}

    manifest = root / "opaque.json"
    manifest.write_text(json.dumps({
        "schema": "pal.native.dialogue.v4", "modules": ["memory", "checklist", "execution"],
        "shapes": [artifact("openai_response")], "assemblies": [artifact("fixture_opaque_assembly")],
        "strategies": [artifact("common_strategies")], "transport": {"ca": "", "direct": True},
    }))
    with sqlite3.connect(db) as conn:
        caps = json.loads(conn.execute("SELECT capabilities_blob FROM llm_endpoints").fetchone()[0])
        caps["native_model"]["assembly"] = "fixture_opaque_assembly"
        conn.execute("UPDATE llm_endpoints SET endpoint_id='fixture-gpt-6.2-sol', model_id='gpt-6.2-sol', wire_shape='openai_response', "
                     "context_window=8192, supports_tools=1, capabilities_blob=?, default_thinking_level='low', thinking_levels_blob=?",
                     (json.dumps(caps), json.dumps(["low", "high"])))
        conn.execute("UPDATE pal_runtime_settings SET setting_value='fixture-gpt-6.2-sol' WHERE setting_key='active_llm_endpoint_id'")
        conn.execute("DELETE FROM channel_endpoints")
        conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                     ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None))
    (root / "config").mkdir(exist_ok=True)
    declare(root, "checklist")
    cmd = _installed_language_args(build, root) + ["--enable-tools", "--deployment", str(manifest)]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=_edge_environment())
    try:
        _read_ready_event(proc)
        for n, text in enumerate(("private left marker " + "alpha " * 3000, "private right marker " + "beta " * 2500)):
            frames = _send_socket_turn(root / "pal.sock", text, f"sample-{n}")
            assert frames[-1]["type"] == "llm_done", frames
    finally:
        if proc.poll() is None:
            proc.send_signal(signal.SIGINT)
        out, errors = proc.communicate(timeout=25)
        assert proc.returncode == 0, (out, errors)
    compact, = [b for b in seen if b["_fixture_path"].endswith("/compact")]
    assert "tool_choice" not in compact and compact["tools"] == seen[-1]["tools"]
    assert compact["tools"] and all(tool["strict"] is False for tool in compact["tools"])
    counts = [b for b in seen[seen.index(compact) + 1:] if b["_fixture_path"].endswith("/input_tokens")]
    assert len(counts) == 1
    assert counts[0]["tool_choice"] == seen[-1]["tool_choice"] == "auto"
    assert counts[0]["tools"] == seen[-1]["tools"] and counts[0]["input"] == seen[-1]["input"]
