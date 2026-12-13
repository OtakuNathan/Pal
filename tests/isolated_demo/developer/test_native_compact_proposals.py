"""Actual Native Compact -> human review publication, independent of the Python core."""
from __future__ import annotations

import asyncio
import json
import os
from pathlib import Path
import sqlite3
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest

from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message
from tests.isolated_demo.developer.test_native_bundle_deployment import (
    COMPACT_CONTEXT_WINDOW, DECLARATION, _build, _command, _environment, _insert_endpoint, _seed,
)
from tests.isolated_demo.developer.test_native_memory_review_control import (
    _legacy, _rows, _provider_rows,
)


RAW_CANDIDATES = [
    {"kind": "fact", "title": "private candidate title", "summary": "private candidate body",
     "source_excerpt": "private candidate source", "topics": ["architecture", "architecture"],
     "untrusted_extra": "private removed field"},
    {"kind": "invalid", "title": "invalid-only candidate", "summary": "not admitted"},
]
INITIALIZE = """
import json,sys
from pathlib import Path
from pal.memory.storage import MemoryStorage
storage=MemoryStorage(Path(sys.argv[1]))
print(json.dumps(storage.create_initial()))
"""
ORACLE_STAGE = """
import json,sys
from pathlib import Path
from types import SimpleNamespace
from pal.control.contracts import ControlRoute
from pal.control.presentation import interaction_projection
from pal.memory.storage import MemoryStorage
from pal.memory.review import MemoryReviewService
from pal.memory.proposals import normalize_memory_candidates
value=json.load(sys.stdin)
storage=MemoryStorage(Path(sys.argv[1]))
review=MemoryReviewService(SimpleNamespace(l3_selector=SimpleNamespace(active_provider_id='sqlite_vec_l3')),storage)
candidates,diagnostics=normalize_memory_candidates(value['candidates'])
route=ControlRoute(**value['route'])
batch=value['source_ref']
state=review.stage_payload({'source_kind':'pal_compact','source_ref':batch,'source_label':'Pal compact',
    'candidate_batch_id':batch,'memory_candidates':candidates,'normalization_diagnostics':diagnostics},route)
delivery=review.delivery(state,route,opening=True)
print(json.dumps({'state':state,'card':interaction_projection(delivery.interaction)[0]},ensure_ascii=False))
"""


@pytest.fixture
def proposal_provider(tmp_path, request):
    root = tmp_path / "r"
    mode = request.param
    seen = []
    observed = []
    compacted = False

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            nonlocal compacted
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            compact = "Produce a bounded continuity checkpoint" in json.dumps(body)
            if compact:
                compacted = True
                text = json.dumps({"schema": "pal.compaction.continuity.v1", "kind": "pal",
                                   "summary": {"summary": "Private continuity summary."},
                                   "continuity": {"constraints": [], "state": [], "decisions": [], "references": []},
                                   "retained_result_refs": [],
                                   "memory_candidates": RAW_CANDIDATES if mode != "diagnostic-only" else RAW_CANDIDATES[1:]})
                if mode == "invalid-compact":
                    text = "invalid checkpoint fixture"
            else:
                if compacted:
                    with sqlite3.connect(root / "memory/archive.sqlite3") as connection:
                        table = connection.execute("SELECT 1 FROM sqlite_schema WHERE name='memory_reviews'").fetchone()
                        count = connection.execute("SELECT count(*) FROM memory_reviews").fetchone()[0] if table else 0
                        observed.append(count)
                        if mode in ("auto-retry", "auto-retry-failed-generation"):
                            connection.execute("DROP TRIGGER IF EXISTS refuse_proposal")
                if compacted and mode == "auto-retry-failed-generation":
                    data = json.dumps({"error": {"message": "private generation refusal", "type": "invalid_request_error"}}).encode()
                    self.send_response(400)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return
                text = f"answer {len(seen)}"
            prompt_tokens = len(json.dumps(body)) // 4 if "private left marker" in json.dumps(body) or "private right marker" in json.dumps(body) else 20
            result = {"id": f"proposal-{len(seen)}", "model": body["model"],
                      "choices": [{"index": 0, "message": {"role": "assistant", "content": text}, "finish_reason": "stop"}],
                      "usage": {"prompt_tokens": prompt_tokens, "completion_tokens": 4, "total_tokens": prompt_tokens + 4}}
            data = json.dumps(result).encode()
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
        yield f"http://127.0.0.1:{server.server_port}/v1", seen, observed
    finally:
        server.shutdown()
        server.server_close()
        worker.join(3)


def _prepare(root, url, *, automatic, fail_stage, handoff=False):
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0,
                            0, '{}', '{}', "created", "original", None))
        if automatic:
            connection.execute("UPDATE llm_endpoints SET context_window=?", (COMPACT_CONTEXT_WINDOW,))
        if handoff:
            declaration = {"native_model": {**DECLARATION["native_model"], "replay_contract": "fixture:other"}}
            _insert_endpoint(connection, url.replace("/v1", "/mirror/v1"), "mirror", declaration)

    if automatic:
        (root / "config.toml").write_text("[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n[llm]\nrequest_timeout_seconds=3\ncompaction_timeout_seconds=3\n")
    assert _legacy(root, INITIALIZE, None) == "initial"
    if fail_stage:
        with sqlite3.connect(root / "memory/archive.sqlite3") as connection:
            connection.execute("CREATE TABLE memory_reviews(batch_id TEXT PRIMARY KEY,source_hash TEXT NOT NULL,state_json TEXT NOT NULL,updated_at TEXT NOT NULL)")
            connection.execute("CREATE TRIGGER refuse_proposal BEFORE INSERT ON memory_reviews BEGIN SELECT RAISE(ABORT,'private refusal'); END")


def _states(root):
    with sqlite3.connect(root / "memory/archive.sqlite3") as connection:
        if not connection.execute("SELECT 1 FROM sqlite_schema WHERE name='memory_reviews'").fetchone():
            return {}
    return _rows(root)


@pytest.mark.parametrize("proposal_provider", ["normal", "manual-failure", "diagnostic-only", "invalid-compact",
                                               "auto-normal", "auto-retry", "auto-retry-failed-generation", "handoff"], indirect=True)
def test_real_compact_publishes_only_committed_owner_proposals(tmp_path, proposal_provider, request):
    mode = request.node.callspec.params["proposal_provider"]
    url, seen, observed = proposal_provider
    root = tmp_path / "r"
    automatic = mode.startswith("auto")
    _prepare(root, url, automatic=automatic, fail_stage=mode in ("manual-failure", "auto-retry", "auto-retry-failed-generation"), handoff=mode=="handoff")
    oracle = tmp_path / "oracle"
    oracle.mkdir()
    _legacy(oracle, INITIALIZE, None)
    cards = []

    async def run():
        proc = await asyncio.create_subprocess_exec(
            *_command(_build() / "pal-native", root, entry="dialogue-configured-socket"),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment(),
        )
        stderr_task = asyncio.create_task(proc.stderr.read())
        writer = None
        serial = 0
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
            assert ready["event"] == "ready", ready
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")

            async def send(text):
                nonlocal serial
                serial += 1
                identity = f"compact-proposal-{serial}"
                writer.write(pack_socket_message({"type": "slash_command" if text.startswith("/") else "user_message",
                                                 "request_id": identity, "text": text}))
                await writer.drain()
                frames = []
                while True:
                    frame = await asyncio.wait_for(read_socket_message(reader), 45)
                    assert frame["request_id"] == identity
                    frames.append(frame)
                    if frame["type"] in ("done", "llm_done", "error"):
                        return frames

            left = "private left marker " + "alpha " * 650 if automatic else "first ordinary question"
            first = await send(left)
            assert first[-1]["type"] == "llm_done"
            assert not _states(root)
            if automatic:
                result = await send("private right marker " + "beta " * 1000)
                assert result[-1]["type"] == ("error" if mode == "auto-retry-failed-generation" else "llm_done"), result
            elif mode == "handoff":
                advice = await send("/model mirror-offline low")
                assert advice[-1]["type"] == "done" and "/confirm" in advice[0]["text"]
                result = await send("/confirm")
                assert result[-1]["type"] == "done", result
                selected = json.loads(result[0]["text"])
                assert selected["endpoint"] == "mirror-offline" and selected["compact_checkpoint"] > 0
            else:
                result = await send("/compact")
                if mode == "invalid-compact":
                    assert result[-1]["type"] == "error", result
                else:
                    assert result[-1]["type"] == "done" and "compacted" in json.dumps(result), result
            cards.extend(frame["interaction"] for frame in result if frame["type"] == "interactive_open")
            if mode in ("normal", "auto-normal", "auto-retry", "auto-retry-failed-generation", "handoff"):
                assert len(cards) == 1
                state = _states(root)[cards[0]["interaction_id"]]
                assert state["status"] == "reviewing"
                assert len(state["drafts"]) == 1 and state["drafts"][0]["decision"] == "pending"
                assert len(state["diagnostics"]) == 2
                expected = _legacy(oracle, ORACLE_STAGE, {"route": state["route"], "source_ref": state["source"]["source_ref"],
                                                          "candidates": RAW_CANDIDATES})
                assert state == expected["state"]
                assert cards[0] == expected["card"]
                assert not _provider_rows(root)["receipts"] and not _provider_rows(root)["facts"]
                if not automatic:
                    ordinary = await send("ordinary question after compact")
                    assert ordinary[-1]["type"] == "llm_done", ordinary
                    reopened = await send("/memory_review " + state["batch_id"])
                    assert reopened[0]["type"] == "interactive_open"
            else:
                assert not cards and not _states(root)
                if mode == "manual-failure":
                    assert "Memory proposal publication unconfirmed" in json.dumps(result)
                if mode == "diagnostic-only":
                    assert "proposal_diagnostics" in json.dumps(result)
            assert (await send("/quit"))[-1]["type"] == "done"
            closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert closed["event"] == "closed", closed
            if mode in ("auto-retry", "auto-retry-failed-generation"):
                assert closed["proposal_stage_failed"] == 1 and closed["proposal_stage_retried"] == 1
            assert await asyncio.wait_for(proc.wait(), 30) == 0
        finally:
            if writer:
                writer.close()
                await writer.wait_closed()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            stderr = (await stderr_task).decode(errors="replace")
            if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(stderr)
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                assert "ERROR SUMMARY: 0 errors" in stderr

    asyncio.run(run())
    if mode == "normal":
        async def restart():
            proc = await asyncio.create_subprocess_exec(
                *_command(_build() / "pal-native", root, entry="dialogue-configured-socket"),
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment(),
            )
            stderr_task = asyncio.create_task(proc.stderr.read())
            writer = None
            try:
                ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
                assert ready["event"] == "ready" and ready["restored"], ready
                reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
                async def send(text, identity):
                    writer.write(pack_socket_message({"type": "slash_command" if text.startswith("/") else "user_message",
                                                     "request_id": identity, "text": text}))
                    await writer.drain()
                    frames = []
                    while True:
                        frame = await asyncio.wait_for(read_socket_message(reader), 45)
                        assert frame["request_id"] == identity
                        frames.append(frame)
                        if frame["type"] in ("done", "llm_done", "error"):
                            return frames
                reopened = await send("/memory_review", "reopened-proposal")
                assert reopened[0]["type"] == "interactive_open"
                assert reopened[0]["interaction"]["interaction_id"] == cards[0]["interaction_id"]
                assert "private candidate title" in json.dumps(reopened)
                assert (await send("ordinary after cold compact restore", "cold-question"))[-1]["type"] == "llm_done"
                assert (await send("/quit", "cold-quit"))[-1]["type"] == "done"
                assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
                assert await asyncio.wait_for(proc.wait(), 30) == 0
            finally:
                if writer:
                    writer.close()
                    await writer.wait_closed()
                if proc.returncode is None:
                    proc.kill()
                    await proc.wait()
                stderr = (await stderr_task).decode(errors="replace")
                if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    print(stderr)
                if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                    assert "ERROR SUMMARY: 0 errors" in stderr
        asyncio.run(restart())
    assert sum("Produce a bounded continuity checkpoint" in json.dumps(body) for body in seen) == 1
    for body in seen:
        if "Produce a bounded continuity checkpoint" not in json.dumps(body):
            assert "private candidate title" not in json.dumps(body)
            assert "private candidate source" not in json.dumps(body)
    if mode == "auto-normal":
        assert observed[0] == 1  # durable stage before the resumed ordinary model request
    if mode in ("auto-retry", "auto-retry-failed-generation"):
        assert observed[0] == 0 and len(_states(root)) == 1
