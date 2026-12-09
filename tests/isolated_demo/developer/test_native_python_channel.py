from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import subprocess

import pytest

from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401


@pytest.mark.parametrize("mode", ["normal", "bad-input", "bad-receipt", "lost-receipt", "render-failure"])
def test_optional_python_physical_edge(tmp_path, provider, mode):
    build = _build()
    executable = build / "native_python_channel_driver"
    if not executable.exists():
        pytest.skip("optional physical language bridge build not supplied")
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("fixture-external", "fixture_provider", "private-provider-binding", 1, None, None, 0, 1, 0, 0,
                            0, '{}', '{}', "created", "original", None))
        before = connection.execute("SELECT * FROM channel_endpoints").fetchall()
    checkout = Path(__file__).resolve().parents[3]
    env = {**os.environ, "PYTHONPATH": f"{checkout / 'src'}:{checkout}", "PAL_NATIVE_CHANNEL_FIXTURE_MODE": mode,
           "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key", "NO_PROXY": "127.0.0.1,localhost"}
    env.pop("PYTHONHOME", None)
    for iteration in range(2 if mode == "normal" else 1):
        args = [str(executable), str(root), "tests.isolated_demo.developer.python_channel_fixture"]
        memcheck = os.environ.get("PAL_NATIVE_PYTHON_CHANNEL_MEMCHECK") == "1"
        if memcheck:
            args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                    "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *args]
        result = subprocess.run(args, capture_output=True, text=True, env=env, timeout=120 if memcheck else 30)
        if memcheck:
            print(result.stderr)
        messages = [json.loads(line) for line in result.stdout.splitlines()]
        if mode == "render-failure":
            assert result.returncode == 0, (messages, result.stderr)
            assert len(seen) == 1
            assert "Physical presentation failed: OSError" in result.stderr
            assert messages[-1]["event"] == "closed" and messages[-1]["delivery_failed"] == 1
            assert messages[-1]["outbox_accepted"] == 3 and messages[-1]["delivered"] == 2
            return
        if mode != "normal":
            assert result.returncode == 1, (messages, result.stderr)
            assert not any(item["event"] == "closed" for item in messages), json.dumps(messages)
            if mode == "bad-input":
                assert not seen
            else:
                assert len(seen) == 1
                assert any(item.get("remaining_hubs") == 1 for item in messages), messages
                if mode == "lost-receipt":
                    assert "receipt deadline expired" in result.stderr
            return
        assert result.returncode == 0, (messages, result.stderr)
        ready, *replies, closed = messages
        assert ready["event"] == "ready" and ready["restored"] == bool(iteration)
        assert ready["channel_endpoints"] == ["fixture-external"]
        assert [item["request"] for item in replies] == [f"python-private-{i}" for i in range(3)], json.dumps(messages)
        assert "activity" in json.loads(replies[1]["text"])
        assert replies[2]["text"] == "Closing native dialogue."
        assert closed["event"] == "closed" and closed["outbox_accepted"] == closed["delivered"] == 3
        wire = json.dumps(seen[-1])
        assert "/status as ordinary user text" in wire and "external fixture question" in wire
        assert "private-fixture-peer" not in wire and "python-private-" not in wire
        with sqlite3.connect(db) as connection:
            assert connection.execute("SELECT * FROM channel_endpoints").fetchall() == before
        from pal.channel.user_route import load_user_route
        route = load_user_route(root / "channel" / "last_user_route.json")
        assert route.endpoint_id == "fixture-external"
        assert route.correlation_id == "python-private-2"
        assert route.reply_target == {"opaque_peer": "private-fixture-peer", "request": "python-private-2"}
    assert len(seen) == 2
