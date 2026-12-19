"""One persistent connection can carry independent resident control replies."""
import asyncio
from io import StringIO
import json
from pathlib import Path
import socket
from threading import Event

import pytest
from rich.console import Console

from pal.channel.endpoints.socket_protocol import read_socket_message
from pal.tty.ui import TtyRepl

from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync
from tests.isolated_demo.developer.test_native_active_tools import _start_model_server, _text_reply
from tests.native_service_fixture import installed_services


@pytest.mark.parametrize("mode", ["single", "pipeline", "tty"])
def test_same_connection_controls_during_generation(tmp_path: Path, mode: str):
    started, release = Event(), Event()
    requests = []

    def respond(payload):
        requests.append(payload)
        if "SIDE_QUERY" in json.dumps(payload["messages"][-1]):
            return _text_reply("side", "SIDE_REPLY")
        started.set()
        release.wait(timeout=15)
        return _text_reply("main", "MAIN_REPLY")

    server, url = _start_model_server(respond)
    root = tmp_path / "private"
    try:
        with installed_services(root, url), socket.socket(socket.AF_UNIX) as conn:
            if mode == "tty":
                output = StringIO()
                lines = iter(["HOLD_MAIN", "/control", "/status", "/btw SIDE_QUERY", "/interrupt", "/exit"])

                class Prompt:
                    async def prompt_async(self, prompt):
                        line = next(lines)
                        if line == "/status":
                            assert "Pal Control Panel" in output.getvalue()
                        if line == "/control":
                            assert await asyncio.to_thread(started.wait, 4)
                        if line == "/exit":
                            assert "in_turn" in output.getvalue()
                            assert "interrupt requested" in output.getvalue().lower()
                            release.set()
                        return line

                repl = TtyRepl(
                    root / "pal.sock", open_unix_connection=asyncio.open_unix_connection,
                    read_message=read_socket_message,
                    request_id_factory=iter(["main", "panel", "status", "side", "stop"]).__next__,
                    prompt_session=Prompt(), console=Console(file=output, width=240),
                )
                assert asyncio.run(asyncio.wait_for(repl.run(), 6))
                assert "SIDE_REPLY" in output.getvalue()
                assert len(requests) == 2
                return
            pipeline = mode == "pipeline"
            conn.settimeout(4)
            conn.connect(str(root / "pal.sock"))
            with conn.makefile("rb") as stream:
                def packet(key, text):
                    return pack_sidecar_message({
                        "type": "slash_command" if text.startswith("/") else "user_message",
                        "request_id": key, "text": text,
                    })

                def receive(key):
                    frames = []
                    while True:
                        frame = read_sidecar_message_sync(stream)
                        assert frame["request_id"] == key, frame
                        frames.append(frame)
                        if frame["type"] in ("llm_done", "done", "error"):
                            return frames

                try:
                    conn.sendall(packet("main", "HOLD_MAIN"))
                    assert started.wait(4)
                    status = packet("status", "/status")
                    side = packet("side", "/btw SIDE_QUERY")
                    stop = packet("stop", "/interrupt")
                    conn.sendall(status + side if pipeline else status)
                    result = receive("status")
                    assert "in_turn" in str(result)
                    if not pipeline:
                        conn.sendall(side)
                    assert "SIDE_REPLY" in str(receive("side"))
                    conn.sendall(stop)
                    assert "interrupt requested" in str(receive("stop")).lower()
                finally:
                    release.set()
                assert "interrupt" in str(receive("main")).lower()
                assert len(requests) == 2
    finally:
        release.set()
        server.shutdown()
        server.server_close()
