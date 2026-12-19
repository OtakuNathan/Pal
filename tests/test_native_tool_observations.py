"""Resident Shell follow-ups through the installed facet and a loopback model."""
import asyncio
import json
import os
import re
import threading
import time

import pytest

from pal.channel.tool_echo import render_tool_echo
from tests.isolated_demo.developer.test_native_active_tools import (
    _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import installed_services


@pytest.mark.skipif(os.environ.get("PAL_TEST_SHELL_NATIVE") != "1", reason="requires installed native Shell")
@pytest.mark.parametrize("mode", ["active", "idle", "pty", "unwatch", "watch"])
def test_shell_watched_completion(tmp_path, mode):
    seen = []
    observed = threading.Event()

    def model(req):
        seen.append(req["messages"])
        if len(seen) == 1:
            if mode == "watch":
                return _tool_calls_reply("start", [("first", "run_shell", {
                    "cmd": "sleep 1.5; printf 'result-%d' 721", "wait_ms": 10,
                })])
            if mode == "pty":
                return _tool_calls_reply("start", [("first", "run_shell", {
                    "cmd": "printf 'early-%d\\n' 123; sleep 0.7; printf 'result-%d' 721",
                    "tty": True, "wait_ms": 200,
                })])
            return _tool_calls_reply("start", [("first", "run_shell", {
                "cmd": "sleep 0.4; printf 'result-%d' 721", "wait_ms": 10,
            })])
        if mode == "active" and len(seen) == 2:
            return _tool_calls_reply("busy", [("second", "run_shell", {
                "cmd": "sleep 1; printf other", "wait_ms": 3000,
            })])
        if mode in ("watch", "unwatch") and len(seen) == 2:
            receipt = str(seen[-1][-1]["content"])
            sid = int(re.search(r'"session_id"\s*:\s*(\d+)', receipt)[1])
            if mode == "watch":
                return _tool_calls_reply("wake", [("second", "call_tool", {
                    "alias": "watch_shell_session", "arguments": {"session_id": sid, "wait_ms": 250},
                })])
            return _tool_calls_reply("mute", [("second", "call_tool", {
                "alias": "unwatch_shell_session", "arguments": {"session_id": sid},
            })])
        if len(seen) >= (5 if mode == "watch" else 3):
            observed.set()
        return _text_reply("answer", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, shell_execution=True):
            result = _send_socket_turn(tmp_path / "pal.sock", "exercise")
            assert len(seen) >= 2, result
            first = next(str(m["content"]) for m in seen[1] if m["role"] == "tool")
            assert "session_id" in first and "running" in first, first
            if mode == "pty":
                assert first.count("early-123") == 1
            else:
                assert "No new output" in first
            assert "read_shell_session" in first
            assert observed.wait(5), [str(m[-1])[:300] for m in seen]
            time.sleep(1 if mode == "unwatch" else 0.25)
            assert len(seen) == (5 if mode == "watch" else 3)
            if mode == "watch":
                assert "Shell wake event" in str(seen[3])
                assert "Shell completion" not in str(seen[3])
            if mode == "unwatch":
                assert '"watching":false' in str(seen[-1][-1]).replace(" ", ""), seen[-1][-1]
                return
            if mode == "active":
                assert all("done" not in str(m["content"]) for m in seen[-1] if m["role"] == "assistant")
            if mode == "pty":
                assert str(seen[-1]).count("early-123") == 1
            assert str(seen[-1]).count("result-721") == 1
            assert "Shell completion" in str(seen[-1])
    finally:
        server.shutdown()
        server.server_close()


def test_origin_bound_claims_and_shutdown():
    from pal.execution.tool_observations import ToolObservations

    async def exercise():
        port = ToolObservations()
        route = ("endpoint", "channel", "scope", "reply")
        submit = port.bind(route)
        try:
            cancelled, first, second = [
                asyncio.create_task(submit(text)) for text in ("cancel", "first", "second")
            ]
            await asyncio.sleep(0)
            cancelled.cancel()
            await asyncio.gather(cancelled, return_exceptions=True)
            packet = await asyncio.to_thread(port.take)
            assert packet[2:] == ("first", *route)
            assert port.take() == 3
            assert port.settle("unknown", 1) == 3
            assert await asyncio.to_thread(port.settle, packet[0], 1) == 1
            assert await first == 1
            assert port.settle(packet[0], 1) == 3
            assert port.take()[2:] == ("second", *route)
        finally:
            port.close()
        with pytest.raises(asyncio.CancelledError):
            await second
        with pytest.raises(RuntimeError):
            await submit("after close")

    asyncio.run(exercise())


@pytest.mark.skipif(os.environ.get("PAL_TEST_SHELL_NATIVE") != "1", reason="requires installed native Shell")
def test_silent_shell_exit_has_status(tmp_path):
    seen = []

    def model(req):
        seen.append(req["messages"])
        if len(seen) == 1:
            return _tool_calls_reply("silent", [
                ("success", "run_shell", {"cmd": "exit 0", "wait_ms": 2000}),
                ("failure", "run_shell", {"cmd": "exit 7", "wait_ms": 2000}),
            ])
        return _text_reply("answer", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, shell_execution=True):
            frames = _send_socket_turn(tmp_path / "pal.sock", "exercise")
            echoes = [frame for frame in frames if frame["type"] == "tool_echo"]
            assert len(echoes) == 2
            assert all(e["tool_name"] == "run_shell" and e["payload"] == {} and render_tool_echo(e) is None for e in echoes)
            assert "exit 7" not in json.dumps(echoes) and "returncode" not in json.dumps(echoes)
            assert len(seen) == 2
            receipts = [str(m["content"]).replace(" ", "") for m in seen[-1] if m["role"] == "tool"]
            assert len(receipts) == 2
            for receipt, code in zip(receipts, (0, 7)):
                assert f'"returncode":{code}' in receipt, receipt
                assert "read_shell_session" not in receipt
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.skipif(os.environ.get("PAL_TEST_SHELL_NATIVE") != "1", reason="requires installed native Shell")
def test_workspace_file_and_background_session(tmp_path):
    from tests.test_native_tool_echo import _workspace_provider

    seen = []
    filename = tmp_path / "example.txt"

    def model(req):
        seen.append(req)
        if len(seen) == 1:
            return _tool_calls_reply("workspace", [
                ("file", "write_file", {"file_path": str(filename), "content": "new line\n"}),
                ("shell", "run_shell", {"cmd": "sleep 0.6", "wait_ms": 10}),
            ])
        return _text_reply("answer", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, shell_execution=True, channel_fixture=_workspace_provider):
            deadline = time.monotonic() + 6
            while not (tmp_path / "order").exists() and time.monotonic() < deadline:
                time.sleep(.01)
            frames = [json.loads(line) for line in (tmp_path / "activity").read_text().splitlines()]
            assert len(frames) == 4, frames
            assert "new line" in frames[1]["activity"]["patch"]
            assert frames[3]["activity"]["background"] and frames[3]["activity"]["session_id"] > 0
    finally:
        server.shutdown()
        server.server_close()
