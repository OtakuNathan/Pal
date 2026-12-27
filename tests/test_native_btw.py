"""Exercise transient questions through the installed resident and its tool port."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Event

import pytest

from tests.isolated_demo.developer.test_native_active_tools import (
    _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import installed_services


@pytest.mark.parametrize("provider", ["execution"] + (["shell"] if os.environ.get("PAL_TEST_SHELL_NATIVE") == "1" else []))
@pytest.mark.parametrize("busy", [False, True])
def test_btw_keeps_main_surface_and_private_history(provider, busy):
    requests = []
    started, release = Event(), Event()

    def respond(payload):
        requests.append(payload)
        prompt = json.dumps(payload["messages"][-1])
        if "SIDE_MARKER" in prompt:
            return _text_reply("side", "SIDE_ANSWER")
        if "HOLD_MAIN" in prompt:
            started.set()
            release.wait(timeout=12)
            return _text_reply("main", "main finished")
        if payload["messages"][-1]["role"] == "tool":
            return _text_reply("final", "read finished")
        return _tool_calls_reply("reader", [("call-read", "read_file", {"file_path": str(target)})])

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory() as directory:
            root = Path(directory) / "private"
            target = Path(directory) / "test.txt"
            target.write_text("file evidence\n")
            sock = root / "pal.sock"
            with installed_services(root, url, execution=provider == "execution", shell_execution=provider == "shell"):
                with ThreadPoolExecutor(max_workers=1) as pool:
                    if busy:
                        main = pool.submit(_send_socket_turn, sock, "HOLD_MAIN", "main")
                    try:
                        if busy:
                            assert started.wait(timeout=5)
                        side = _send_socket_turn(sock, "/btw SIDE_MARKER", "side")
                        assert "SIDE_ANSWER" in str(side), side
                        assert side[-1]["type"] == "llm_done"
                        assert "SIDE_MARKER" in json.dumps(requests[-1])
                        side_request = requests[-1]
                        side_input = json.dumps(side_request["messages"][-1])
                        assert "read-only" in side_input
                        assert "search_tools, man_tool, read_file and read_result_snapshot" in side_input
                        assert "call_tool is unavailable even for reads" in side_input
                        assert "call_tool is unavailable" not in json.dumps(side_request["messages"][:-1])
                        assert side_request["tool_choice"] == "auto"
                    finally:
                        release.set()
                    if busy:
                        assert "main finished" in str(main.result(timeout=10))
                final = _send_socket_turn(sock, "read the fixture", "next")
                assert "read finished" in str(final), final
                assert len(requests) == 3 + int(busy)
                assert side_request["tools"] == requests[-2]["tools"]
                assert side_request["messages"][0] == requests[-2]["messages"][0]
                assert any(t["function"]["name"] == "read_file" for t in requests[-2]["tools"])
                assert "file evidence" in json.dumps(requests[-1]["messages"][-1])
                assert "SIDE_MARKER" not in json.dumps(requests[-1])
                assert "SIDE_ANSWER" not in json.dumps(requests[-1])
    finally:
        release.set()
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("provider", ["execution"] + (["shell"] if os.environ.get("PAL_TEST_SHELL_NATIVE") == "1" else []))
def test_btw_reads_with_pinned_prefix_and_rejects_writes(provider):
    requests = []

    def respond(payload):
        requests.append(payload)
        messages = payload["messages"]
        if "SIDE_MARKER" in json.dumps(messages):
            if messages[-1]["role"] == "tool":
                return _text_reply("side-final", "SIDE_ANSWER")
            return _tool_calls_reply("side-read", [
                ("read-side", "read_file", {"file_path": str(target)}),
                ("write-side", "write_file", {"file_path": str(other), "content": "forbidden"}),
                ("indirect-side", "call_tool", {"name": "write_file", "args": {"file_path": str(other), "content": "bad"}}),
                ("inspect-side", "call_tool", {"name": "inspect_llm", "args": {}}),
                ("exec-side", "run_shell", {"command": "true"}),
            ], content="SIDE_PROGRESS")
        if "TRY_OVERWRITE" in json.dumps(messages) and messages[-1]["role"] != "tool":
            # A complete overwrite requires read custody. A targeted edit
            # verifies its own pre-image and cannot test custody isolation.
            return _tool_calls_reply("main-write", [("write-main", "write_file", {
                "file_path": str(target), "content": "forbidden overwrite",
            })])
        return _text_reply("main", "MAIN_ANSWER")

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory() as directory:
            root = Path(directory) / "private"
            target, other = Path(directory) / "test.txt", Path(directory) / "forbidden.txt"
            target.write_text("private evidence\n")
            sock = root / "pal.sock"
            with installed_services(root, url, execution=provider == "execution", shell_execution=provider == "shell"):
                assert "MAIN_ANSWER" in str(_send_socket_turn(sock, "START", "start"))
                side = _send_socket_turn(sock, "/btw SIDE_MARKER", "side")
                assert "SIDE_ANSWER" in str(side), side
                assert str(side).count("SIDE_PROGRESS") == 1
                assert side[-1]["type"] == "llm_done"
                assert not other.exists()
                assert target.read_text() == "private evidence\n"
                assert "MAIN_ANSWER" in str(_send_socket_turn(sock, "TRY_OVERWRITE", "after"))
                assert target.read_text() == "private evidence\n"
                first, question, continuation, after, refused = requests
                assert all(r["tools"] == first["tools"] and r["tool_choice"] == "auto" for r in requests)
                assert question["messages"][:-1] == after["messages"][:-1]
                assert continuation["messages"][:len(question["messages"])] == question["messages"]
                results = continuation["messages"][-5:]
                assert [m["tool_call_id"] for m in results] == ["read-side", "write-side", "indirect-side", "inspect-side", "exec-side"]
                assert "private evidence" in json.dumps(results[0])
                assert all("read-only" in json.dumps(m) for m in results[1:])
                assert "invalid_route" in json.dumps(results[3])
                assert "read_result_snapshot" in json.dumps(results[3])
                for r in (after, refused):
                    assert all(marker not in json.dumps(r) for marker in ("SIDE_MARKER", "SIDE_ANSWER", "private evidence"))
    finally:
        server.shutdown()
        server.server_close()


def test_btw_pins_history_across_main_commit_and_multiple_tool_rounds():
    requests = []
    main_started, release_main, side_started, release_side = (Event() for _ in range(4))

    def respond(payload):
        requests.append(payload)
        messages = payload["messages"]
        if "HOLD_MAIN" in json.dumps(messages[-1]):
            main_started.set()
            release_main.wait(timeout=12)
            return _text_reply("main", "NEW_MAIN_RESULT")
        if "SIDE_MARKER" in json.dumps(messages):
            reads = sum(m["role"] == "tool" for m in messages)
            if not reads:
                side_started.set()
                release_side.wait(timeout=12)
            if reads < 2:
                return _tool_calls_reply(f"read-{reads}", [
                    (f"side-{reads}", "read_file", {"file_path": str(target)}),
                ], content=f"checking-{reads}")
            return _text_reply("side", "SIDE_DONE")
        return _text_reply("answer", "OK")

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory() as directory:
            root = Path(directory) / "private"
            target = Path(directory) / "test.txt"
            target.write_text("ephemeral evidence")
            sock = root / "pal.sock"
            with installed_services(root, url, execution=True), ThreadPoolExecutor(max_workers=2) as pool:
                try:
                    main = pool.submit(_send_socket_turn, sock, "HOLD_MAIN", "main")
                    assert main_started.wait(timeout=5)
                    side = pool.submit(_send_socket_turn, sock, "/btw SIDE_MARKER", "side")
                    assert side_started.wait(timeout=5)
                    release_main.set()
                    assert "NEW_MAIN_RESULT" in str(main.result(timeout=8))
                    release_side.set()
                    frames = side.result(timeout=8)
                    assert "SIDE_DONE" in str(frames), frames
                    assert all(str(frames).count(f"checking-{i}") == 1 for i in range(2))
                finally:
                    release_main.set()
                    release_side.set()
                assert "OK" in str(_send_socket_turn(sock, "NEXT_MAIN", "next"))
                assert len(requests) == 5
                assert all(r["tools"] == requests[0]["tools"] for r in requests)
                assert "NEW_MAIN_RESULT" in json.dumps(requests[-1])
                assert "ephemeral evidence" not in json.dumps(requests[-1])
                assert "SIDE_MARKER" not in json.dumps(requests[-1])
                for r in requests[1:-1]:
                    assert "NEW_MAIN_RESULT" not in json.dumps(r)
                    assert "HOLD_MAIN" not in json.dumps(r)
                assert json.dumps(requests[-2]).count("ephemeral evidence") >= 2
    finally:
        server.shutdown()
        server.server_close()
