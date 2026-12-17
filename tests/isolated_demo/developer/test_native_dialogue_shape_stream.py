"""Four actual native shape images through the ordinary human TTY boundary.

Private loopback provider, synthetic key, ordinary text only. No model
tool use, live endpoints, Python business runtime or installed Pal process.
"""
from __future__ import annotations

import asyncio
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from itertools import count
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import threading

import pytest

from pal.channel.endpoints.socket_protocol import read_socket_message
from pal.tty.session import SocketSession
from tests.isolated_demo.developer.test_native_dialogue import create_channel_endpoint_schema
from tests.isolated_demo.developer.test_native_item_model_service import events
from tests.isolated_demo.developer.test_native_model_service import stream_frames


ROUTES = {
    "openai_completion": "/v1/chat/completions",
    "openai_response": "/v1/responses",
    "anthropic_messages": "/v1/messages",
    "gemini_interactions": "/v1/interactions",
}


def stream(shape: str, number: int, *, malformed_turn: int = 2) -> tuple[bytes, bytes]:
    """Reuse the existing pure-text lower-layer stream fixtures."""
    if shape in ("openai_completion", "anthropic_messages"):
        anthropic = shape == "anthropic_messages"
        frames = stream_frames(anthropic)
        split = 3 if anthropic else 2
    else:
        gemini = shape == "gemini_interactions"
        frames = [f"data: {json.dumps(frame, ensure_ascii=False)}\n\n".encode()
                  for frame in events(gemini)]
        split = 3 if gemini else 4
    # Unique provider generation/item identities and answer content for
    # each admitted turn. The malformed turn's preview must not become
    # a committed assistant message on the next request.
    identities = ("streamed", "generation", "item-a", "item-b")
    def numbered(frame: bytes) -> bytes:
        for identity in identities:
            frame = frame.replace(json.dumps(identity).encode(),
                                  json.dumps(f"{identity}-{number}").encode())
        return frame.replace(b"native ", f"answer-{number} ".encode()).replace(
            "继续".encode(), f"继续-{number}".encode())
    frames = [numbered(frame) for frame in frames]
    heartbeat = b": fixture transport heartbeat\n\n"
    if shape == "openai_response":
        heartbeat += b'data: {"type":"keepalive","sequence_number":3}\n\n'
    elif shape == "anthropic_messages":
        heartbeat += b'event: ping\ndata: {"type":"ping"}\n\n'
    elif shape == "gemini_interactions":
        heartbeat += f'data: {json.dumps({"event_type":"interaction.status_update", "interaction_id":f"generation-{number}", "status":"in_progress"})}\n\n'.encode()
    remainder = b"data: not valid json\n\n" if number == malformed_turn else b"".join(frames[split:])
    return b"".join(frames[:split]), heartbeat + remainder


def prepare(root: Path, shape: str, url: str, build: Path, *, stateful=False) -> Path:
    root.chmod(0o700)
    with sqlite3.connect(root / "pal.sqlite3") as db:
        db.executescript("""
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
        capability = {"prompt_cache": {"enabled": False}}
        if shape == "gemini_interactions":
            capability["continuation_mode"] = "auto" if stateful else "full"
        db.execute("INSERT INTO llm_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                   ("fixture-offline", "fixture", "offline", None, shape, "http", url,
                    "api_key_ref", "PAL_SYNTHETIC_HOST_KEY", 65536, 128, '["off","low","high"]',
                    "off", 0, 1, 0, '["text"]', '["text"]', 0, 1, json.dumps(capability), None))
    create_channel_endpoint_schema(root / "pal.sqlite3")
    def artifact(name):
        path = build / f"pal_model_{name}.so"
        assert path.is_file(), path
        return {"identity": name, "path": str(path), "revision": "shape-stream-fixture"}
    assembly = "gemini_assembly" if stateful else "default_assembly"
    manifest = root / "deployment.json"
    manifest.write_text(json.dumps({
        "schema": "pal.native.dialogue.v1", "system": "native fixed prompt",
        "shapes": [artifact(shape)], "assemblies": [artifact(assembly)],
        "strategies": [artifact("common_strategies")],
        "selections": [{"endpoint": "fixture-offline", "assembly": assembly,
                        "strategy": "common_strategies", "ca": "", "direct": True}],
    }))
    (root / "config.toml").write_text(
        "[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=128\n"
        "[llm]\nrequest_timeout_seconds=20\n")
    return manifest


@pytest.mark.parametrize("composition", ["dialogue-socket", "dialogue-resident-socket"])
@pytest.mark.parametrize("shape,side_questions,stateful",
    [(shape, side, False) for shape in ROUTES for side in (False, True)] +
    [pytest.param("gemini_interactions", True, True, id="gemini-stateful-side")])
def test_four_shape_native_human_stream_and_recovery(tmp_path, shape, side_questions, stateful, composition):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("native model build not supplied")
    build = Path(build).resolve()
    cli = Path(os.environ.get("PAL_NATIVE_DIALOGUE_CLI", str(build / "pal-native")))
    assert cli.is_file()
    seen = []
    sent = [threading.Event() for _ in range(4)]
    release = [threading.Event() for _ in range(4)]

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            number = len(seen)
            assert number <= 4
            assert self.path == ROUTES[shape]
            assert body["model"] == "offline" and body.get("stream")
            assert not body.get("tools")
            assert f"question-{number}" in json.dumps(body, ensure_ascii=False)
            prefix, remainder = stream(shape, number)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream; charset=utf-8")
            self.send_header("Content-Length", str(len(prefix) + len(remainder)))
            self.end_headers()
            self.wfile.write(prefix)
            self.wfile.flush()
            sent[number - 1].set()
            assert release[number - 1].wait(25), "native TTY did not receive the actual preview"
            self.wfile.write(remainder)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        manifest = prepare(tmp_path, shape, f"http://127.0.0.1:{server.server_port}/v1", build, stateful=stateful)
        home = tmp_path / "home"
        home.mkdir()
        env = {"PATH": os.environ["PATH"], "HOME": str(home),
               "PYTHONPATH": "/pal-fixture-no-python", "PYTHONHOME": "/pal-fixture-no-python",
               "PAL_SYNTHETIC_HOST_KEY": "private-shape-fixture", "LANG": "C.UTF-8"}
        command = [str(cli), composition, "--runtime-root", str(tmp_path),
                   "--deployment", str(manifest)]
        memcheck = os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1"
        if memcheck:
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--show-leak-kinds=all", "--errors-for-leak-kinds=definite,indirect,possible", *command]

        async def run(numbers, restored):
            proc = await asyncio.create_subprocess_exec(
                *command, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=env)
            errors = asyncio.create_task(proc.stderr.read())
            session = None
            try:
                ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                assert ready["event"] == "ready" and ready["restored"] == restored, ready
                common = composition == "dialogue-resident-socket"
                if common:
                    assert ready["common_resident"]
                if restored:
                    expected = (6 if stateful else 3 if side_questions else 8) if common else (2 if stateful else 1 if side_questions else 3)
                    assert ready["checkpoint"] == expected, ready
                reader, writer = await asyncio.open_unix_connection(tmp_path / "pal.sock")
                ids = count()
                session = SocketSession(reader, writer, read_socket_message, lambda: f"fixture-{next(ids)}")
                for number in numbers:
                    request = await session.send(("/btw " if side_questions and number in (2,3) else "") + f"question-{number}")
                    iterator = session.stream_response(request)
                    preview = await asyncio.wait_for(iterator.__anext__(), 30)
                    assert preview == {"type": "text_delta", "request_id": request,
                                       "text": f"answer-{number} "}, preview
                    # The peer may consume the prefix before the server
                    # regains the GIL after flush(). Join that publication
                    # while the remainder is still held behind release.
                    assert await asyncio.to_thread(sent[number - 1].wait, 5)
                    assert not release[number - 1].is_set()
                    maps = Path(f"/proc/{proc.pid}/maps")
                    if maps.is_file():
                        images = maps.read_text()
                        assert "libpython" not in images
                        assert f"pal_model_{shape}.so" in images
                        assert "libpal_native_model_host.so" in images and "libpal_native_ir.so" in images
                    release[number - 1].set()
                    async def collect():
                        return [frame async for frame in iterator]
                    tail = await asyncio.wait_for(collect(), 30)
                    assert all(frame["request_id"] == request for frame in tail)
                    if number == 2:
                        assert tail[-1]["type"] == "error", tail
                        fault = json.loads(tail[-1]["error_text"])[0]
                        assert fault["event"] == ("side_failed" if side_questions else "turn_failed") and fault["extent"] == 2
                        assert fault["failure"]
                        if side_questions:
                            assert "checkpoint" not in fault
                        else:
                            assert fault["checkpoint"] == (5 if common else 2) and fault["failure"]
                            assert "The request was submitted." in tail[-1]["error_display"], tail[-1]
                        assert not any(frame["type"] == "llm_done" for frame in tail)
                    else:
                        assert tail[-1] == {"type": "llm_done", "request_id": request, "finish_reason": "stop"}
                        assert "".join(frame.get("text", "") for frame in [preview, *tail]
                                       if frame["type"] == "text_delta") == f"answer-{number} 继续-{number}"
                request = await session.send("/quit")
                async def terminal():
                    return [frame async for frame in session.stream_response(request)]
                assert (await asyncio.wait_for(terminal(), 30))[-1]["type"] == "done"
                closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
                assert closed["event"] == "closed"
                if common:
                    assert closed["configuration_closed"] and closed["preview_accepted"] == closed["preview_delivered"]
                    assert not closed["delivery_failed"] and not closed["configuration_failed"]
                assert await asyncio.wait_for(proc.wait(), 30) == 0
            finally:
                # Release held local provider fragments even on an assertion
                # failure, and terminate only this private fixture process.
                if session is not None:
                    await session.aclose()
                if proc.returncode is None:
                    proc.kill()
                    await proc.wait()
                if memcheck or proc.returncode != 0:
                    print((await errors).decode(errors="replace"))
                else:
                    await errors

        if stateful:
            asyncio.run(run((1,2,3,4),False))
            asyncio.run(run((),True))
        else:
            asyncio.run(run((1, 2, 3), False))
            asyncio.run(run((4,), True))
        assert len(seen) == 4
        # Committed prior text survives and remains replayable across restart.
        # The failed partial preview is never made into assistant history.
        for index,current in enumerate(seen[2:],2):
            wire = json.dumps(current,ensure_ascii=False)
            assert "answer-2 " not in wire, wire
            if stateful and index == 3 and "previous_interaction_id" in current:
                assert current["previous_interaction_id"] == "generation-1"
            else:
                assert "answer-1 " in wire, wire
        if stateful:
            assert all("previous_interaction_id" not in request for request in seen[1:3])
        assert ("answer-3 " in json.dumps(seen[3], ensure_ascii=False)) is not side_questions
        if side_questions:
            assert "question-2" not in json.dumps(seen[3], ensure_ascii=False)
            assert "question-3" not in json.dumps(seen[3], ensure_ascii=False)
        checkpoint = subprocess.check_output([str(cli), "check-checkpoint", "--runtime-root", str(tmp_path)],
                                             text=True, env=env)
        expected = (6 if side_questions else 11) if composition == "dialogue-resident-socket" else (2 if side_questions else 4)
        assert checkpoint == f"checkpoint: authenticated\nsequence: {expected}\n"
    finally:
        for event in release:
            event.set()
        server.shutdown()
        server.server_close()
        worker.join(timeout=5)


def test_human_usage_overflow_keeps_snapshot_unavailable(tmp_path):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("native model build not supplied")
    build = Path(build).resolve()
    cli = build / "pal-native"
    assert cli.is_file()
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            number = len(seen)
            tokens = [2**63 - 1, 1, 0][number - 1]
            payload = json.dumps({"id": f"usage-{number}", "model": body["model"],
                "choices": [{"index": 0, "message": {"role": "assistant", "content": f"answer {number}"},
                             "finish_reason": "stop"}],
                "usage": {"prompt_tokens": tokens, "completion_tokens": 0}}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        manifest = prepare(tmp_path, "openai_completion", f"http://127.0.0.1:{server.server_port}/v1", build)
        with sqlite3.connect(tmp_path / "pal.sqlite3") as db:
            db.execute("UPDATE llm_endpoints SET supports_streaming=0")
        command = [str(cli), "dialogue", "--runtime-root", str(tmp_path), "--deployment", str(manifest)]
        result = subprocess.run(command, input="first question\n/status\nsecond question\n/status\nthird question\n/status\n/quit\n",
                                capture_output=True, text=True, timeout=60,
                                env={**os.environ, "PAL_SYNTHETIC_HOST_KEY": "private-shape-fixture",
                                     "PYTHONPATH": "/pal-fixture-no-python", "PYTHONHOME": "/pal-fixture-no-python"})
        assert result.returncode == 0, (result.stdout, result.stderr)
        events = [json.loads(line) for line in result.stdout.splitlines()]
        assert [event["event"] for event in events] == ["ready", "reply", "status", "turn_failed", "status", "reply", "status", "closed"]
        assert events[2]["usage"]["total"]["input_tokens"] == 2**63 - 1
        assert events[3]["accounting_code"] == 3
        assert events[4]["usage"] is None and events[6]["usage"] is None
        assert events[4]["usage_status"] == events[6]["usage_status"] == "unavailable"
        assert len(seen) == 3 and all(not body.get("tools") for body in seen)
    finally:
        server.shutdown()
        worker.join()
        server.server_close()


def test_anthropic_restart_sends_byte_identical_warm_and_cold_request(tmp_path):
    """The authenticated checkpoint must reproduce the exact warm request bytes.

    The provider emits response blocks with non-canonical JSON key order. A
    warm process and a process restored from the checkpoint then send the same
    next turn; the raw HTTP bodies must be byte-for-byte identical, proving
    both the provider response order and the rebuilt prefix were preserved.
    """
    import shutil

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("native model build not supplied")
    build = Path(build).resolve()
    cli = Path(os.environ.get("PAL_NATIVE_DIALOGUE_CLI", str(build / "pal-native")))
    if not cli.is_file():
        pytest.skip("independent dialogue executable not built")
    raw_bodies = []

    def response(number: int) -> bytes:
        return ("{\"role\":\"assistant\",\"content\":["
                "{\"thinking\":\"think-%d\",\"type\":\"thinking\",\"signature\":\"sig-%d\"},"
                "{\"text\":\"answer-%d \",\"type\":\"text\"}],"
                "\"stop_reason\":\"end_turn\",\"usage\":{\"input_tokens\":10,\"output_tokens\":3}}"
                % (number, number, number)).encode()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            raw_bodies.append(self.rfile.read(int(self.headers["Content-Length"])))
            data = response(len(raw_bodies))
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        root = tmp_path / "runtime"
        root.mkdir()
        root.chmod(0o700)
        prepare(root, "anthropic_messages", f"http://127.0.0.1:{server.server_port}/v1", build)
        with sqlite3.connect(root / "pal.sqlite3") as db:
            db.execute("UPDATE llm_endpoints SET supports_streaming=0")
        home = tmp_path / "home"
        home.mkdir()
        env = {"PATH": os.environ["PATH"], "HOME": str(home), "PYTHONPATH": "/pal-fixture-no-python",
               "PYTHONHOME": "/pal-fixture-no-python", "PAL_SYNTHETIC_HOST_KEY": "private-shape-fixture",
               "LANG": "C.UTF-8"}

        async def open_process(where):
            proc = await asyncio.create_subprocess_exec(
                str(cli), "dialogue-resident-socket", "--runtime-root", str(where),
                "--deployment", str(where / "deployment.json"),
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=env)
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            reader, writer = await asyncio.open_unix_connection(where / "pal.sock")
            ids = count()
            session = SocketSession(reader, writer, read_socket_message, lambda: f"fixture-{next(ids)}")
            return proc, session, ready

        async def send(session, line):
            request = await session.send(line)
            frames = [frame async for frame in session.stream_response(request)]
            assert frames[-1]["type"] == "llm_done", frames

        async def finish(proc, session):
            request = await session.send("/quit")
            await asyncio.wait_for(session.stream_response(request).__anext__(), 30)
            await session.aclose()
            assert await asyncio.wait_for(proc.wait(), 30) == 0

        async def exercise():
            proc, session, ready = await open_process(root)
            assert not ready["restored"] and ready["checkpoint"] == 0
            await send(session, "question-1")
            await send(session, "question-2")
            snapshot = tmp_path / "snapshot"

            def ignore(path, names):
                return [name for name in names
                        if (Path(path) / name).is_socket() or (Path(path) / name).is_fifo()]

            # The checkpoint is durable between turns; copy the idle runtime
            # root to obtain the exact restored state for a second process.
            shutil.copytree(root, snapshot, ignore=ignore)
            await send(session, "question-3")
            warm = raw_bodies[-1]
            await finish(proc, session)
            restored, restored_session, restored_ready = await open_process(snapshot)
            assert restored_ready["restored"] and restored_ready["checkpoint"] > 0
            await send(restored_session, "question-3")
            cold = raw_bodies[-1]
            await finish(restored, restored_session)
            return warm, cold

        warm, cold = asyncio.run(exercise())
        assert len(raw_bodies) == 4
        assert warm == cold, (warm[-200:], cold[-200:])
        text = warm.decode()
        assert "{\"thinking\":\"think-1\",\"type\":\"thinking\",\"signature\":\"sig-1\"}" in text
        assert "{\"text\":\"answer-1 \",\"type\":\"text\"}" in text
    finally:
        server.shutdown()
        worker.join(timeout=5)
        server.server_close()
