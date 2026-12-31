"""Legacy SQLite producer and the native resident's durable conversation consumer."""
from __future__ import annotations

from contextlib import contextmanager
import json
import os
from pathlib import Path
import signal
import sqlite3
import subprocess
import tempfile

import pytest

from pal.foundation.background_inbox import BackgroundInbox
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _read_ready_event, _send_socket_turn, _start_model_server, _text_reply,
)
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _command, _environment, _seed


@contextmanager
def _resident(root):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    binary = (Path(prefix) / "bin" if prefix else _build()) / "pal-native"
    cmd = _command(binary.absolute(), root, entry="dialogue-resident-socket")
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, cwd=root, env=_environment())
    try:
        _read_ready_event(proc)
        yield proc
    finally:
        if proc.poll() is None:
            proc.send_signal(signal.SIGINT)
        out, err = proc.communicate(timeout=30)
        assert proc.returncode in (0, -signal.SIGKILL), (out, err)


@pytest.mark.parametrize("crash", [False, True])
def test_native_handoff_checkpoint_before_ack_and_no_duplicate(crash):
    requests = []
    observed = []

    def reply(req):
        requests.append(req)
        observed.append(inbox.pending())
        return _text_reply(f"answer-{len(requests)}", "Recorded.")

    server, url = _start_model_server(reply)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            _seed(root, url)
            inbox = BackgroundInbox(root)
            inbox.publish("one", {"result_text": "第一行\nsecond", "task": "task-A"}, delivery_status="delivered")
            inbox.publish("two", {"result_text": "one more"}, delivery_status="not_requested")
            pending = inbox.pending()
            if crash:
                with sqlite3.connect(inbox.path) as conn:
                    conn.execute("""CREATE TRIGGER refuse_second BEFORE UPDATE OF consumed ON results
                        WHEN OLD.workflow_id='two' BEGIN SELECT RAISE(ABORT, 'fixture refusal'); END""")
            with _resident(root) as proc:
                _send_socket_turn(root / "pal.sock", "/model")
                assert inbox.pending() == pending and not requests
                frames = _send_socket_turn(root / "pal.sock", "opening question")
                assert frames[-1]["type"] == "llm_done", frames
                assert observed == [pending if crash else []]
                assert inbox.pending() == (pending if crash else [])
                if crash:
                    proc.kill()
                    proc.wait(timeout=10)
                    assert proc.returncode == -signal.SIGKILL
                    # The private socket survives SIGKILL. Only remove it after reaping its owner.
                    (root / "pal.sock").unlink()
                    (root / "data/control/config.sock").unlink()
            if crash:
                with sqlite3.connect(inbox.path) as conn:
                    conn.execute("DROP TRIGGER refuse_second")
            inbox.publish("three", {"result_text": "later"}, delivery_status="pending")
            with _resident(root):
                frames = _send_socket_turn(root / "pal.sock", "after restart")
                assert frames[-1]["type"] == "llm_done", frames
            assert len(requests) == 2 and observed[-1] == [] and inbox.pending() == []
            for req in requests:
                text = _message_texts(req)
                assert text.index("opening question") < text.index("第一行") < text.index("one more")
                for row in pending:
                    assert text.count(json.dumps(row, ensure_ascii=False)) == 1, text[-1500:]
                assert all(msg["role"] == "user" for msg in req["messages"]
                           if "Background task result" in json.dumps(msg))
            assert '"result_text": "later"' not in _message_texts(requests[0])
            assert _message_texts(requests[1]).count('"result_text": "later"') == 1
    finally:
        server.shutdown()
        server.server_close()


def test_malformed_inbox_rows_stay_pending_without_vetoing_other_deliveries():
    requests = []
    server, url = _start_model_server(lambda req: requests.append(req) or _text_reply(f"reply-{len(requests)}", "Recorded."))
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            _seed(root, url)
            inbox = BackgroundInbox(root)
            inbox.publish("good", {"result_text": "result"}, delivery_status="unknown")
            inbox.publish("bad", {"workflow_id": "other"}, delivery_status="pending")
            with sqlite3.connect(inbox.path) as conn:
                conn.executemany("INSERT INTO results(workflow_id,payload,delivery_status) VALUES(?,?,'delivered')", [
                    ("device:elsewhere", '{"scope":"different","text":9}'),
                    ("broken", "not JSON"),
                    ("blob", sqlite3.Binary(b"invalid")),
                ])
            inbox.publish("last", {"result_text": "尾部"}, delivery_status="delivered")
            with _resident(root):
                frames = _send_socket_turn(root / "pal.sock", "hello")
                assert frames[-1]["type"] == "llm_done", frames
            assert len(requests) == 1
            text = _message_texts(requests[0])
            assert text.count('"result_text": "result"') == text.count('"result_text": "尾部"') == 1
            assert "device:elsewhere" not in text and '"workflow_id": "other"' not in text
            with sqlite3.connect(inbox.path) as conn:
                assert dict(conn.execute("SELECT workflow_id,consumed FROM results")) == {
                    "good": 1, "bad": 0, "device:elsewhere": 0, "broken": 0, "blob": 0, "last": 1,
                }
    finally:
        server.shutdown()
        server.server_close()


def test_unreadable_auxiliary_database_does_not_block_user_turn():
    requests = []
    server, url = _start_model_server(lambda req: requests.append(req) or _text_reply("reply", "Recorded."))
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            _seed(root, url)
            inbox = BackgroundInbox(root)
            with _resident(root):
                inbox.path.write_bytes(b"not a database")
                frames = _send_socket_turn(root / "pal.sock", "hello")
                assert frames[-1]["type"] == "llm_done", frames
                assert inbox.path.read_bytes() == b"not a database"
            assert len(requests) == 1
    finally:
        server.shutdown()
        server.server_close()


def test_failed_opening_checkpoint_keeps_inbox_pending():
    requests = []
    server, url = _start_model_server(lambda req: requests.append(req) or _text_reply(f"reply-{len(requests)}", "Recorded."))
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            _seed(root, url)
            inbox = BackgroundInbox(root)
            inbox.publish("one", {"result_text": "still pending"}, delivery_status="pending")
            before = inbox.pending()
            with _resident(root):
                # Refuse head publication after startup, before the opening save.
                (root / "data/core/resident_state.v2.head").mkdir(parents=True)
                frames = _send_socket_turn(root / "pal.sock", "hello")
                assert frames[-1]["type"] == "llm_done", frames
                assert inbox.pending() == before
                (root / "data/core/resident_state.v2.head").rmdir()
                # Faulted permits only Close. Preserve the cause until a fresh restore.
                frames = _send_socket_turn(root / "pal.sock", "before recovery", "req-3")
                assert frames[-1]["type"] == "error" and "storage_code" in frames[-1]["error_text"], frames
                assert inbox.pending() == before and len(requests) == 1
            with _resident(root):
                frames = _send_socket_turn(root / "pal.sock", "retry save", "req-2")
                assert frames[-1]["type"] == "llm_done", frames
            assert not inbox.pending()
            assert len(requests) == 2
            for req in requests:
                assert _message_texts(req).count('"result_text": "still pending"') == 1
    finally:
        server.shutdown()
        server.server_close()


def test_role_workspace_skips_resident_inbox():
    requests = []
    server, url = _start_model_server(lambda req: requests.append(req) or _text_reply("role", "Recorded."))
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            _seed(root, url)
            (root / "role_pack.json").write_text("{}")
            inbox = BackgroundInbox(root)
            inbox.publish("one", {"result_text": "private-resident-result"}, delivery_status="pending")
            before = inbox.pending()
            with _resident(root):
                frames = _send_socket_turn(root / "pal.sock", "role question")
                assert frames[-1]["type"] == "llm_done", frames
            assert inbox.pending() == before and len(requests) == 1
            assert "private-resident-result" not in json.dumps(requests)
    finally:
        server.shutdown()
        server.server_close()
