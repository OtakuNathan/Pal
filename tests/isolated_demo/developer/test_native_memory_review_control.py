from __future__ import annotations

import asyncio
import fcntl
import signal
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _command, _environment, _seed, provider, compact_gate  # noqa: F401


def _legacy(root: Path, script: str, value):
    pinned = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not pinned:
        pytest.skip("pinned independent legacy source required")
    checkout = Path(pinned).resolve()
    assert subprocess.check_output(["git", "-C", str(checkout), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(checkout), "status", "--porcelain", "--", "src"], text=True).strip()
    env = {"PATH": os.environ["PATH"], "HOME": str(root.parent), "PYTHONPATH": str(checkout / "src"),
           "PYTHONNOUSERSITE": "1", "LANG": "C.UTF-8"}
    result = subprocess.run([sys.executable, "-c", script, str(root)], input=json.dumps(value), text=True,
                            capture_output=True, cwd=checkout, env=env, timeout=20)
    assert result.returncode == 0, result.stderr
    return json.loads(result.stdout)


SEED = """
import json, sys
from pathlib import Path
from types import SimpleNamespace
from pal.control.contracts import ControlRoute
from pal.memory.review import MemoryReviewService
from pal.memory.storage import MemoryStorage
storage = MemoryStorage(Path(sys.argv[1]))
storage.initialize()
review = MemoryReviewService(SimpleNamespace(l3_selector=SimpleNamespace(active_provider_id='fixture-memory')), storage)
mode = json.load(sys.stdin)
def stage(identity, endpoint, title):
    route = ControlRoute(endpoint, 'socket', {'session_id':'old-session'})
    state = review.stage_payload({'candidate_batch_id':identity,'source_kind':'compact','source_label':'private fixture source',
        'memory_candidates':[{'kind':'fact','title':title,'summary':'private review summary','source_excerpt':'private review excerpt','topics':['review']}]}, route)
    return state, route
own, route = stage('owned-proposal','fixture-socket','private owned candidate')
foreign, _ = stage('foreign-proposal','other-endpoint','private foreign candidate')
if mode == 'authorized':
    own = review.apply(own['batch_id'], {'decision':'accept','candidate_id':'c1','revision':own['revision']}, route)
    own = review.apply(own['batch_id'], {'decision':'submit','revision':own['revision']}, route)
print(json.dumps({'own':own,'foreign':foreign}, ensure_ascii=False))
"""

ORACLE = """
import json, sys
from pathlib import Path
from types import SimpleNamespace
from pal.control.contracts import ControlRoute
from pal.memory.review import MemoryReviewService
from pal.memory.storage import MemoryStorage
storage = MemoryStorage(Path(sys.argv[1]))
review = MemoryReviewService(SimpleNamespace(l3_selector=SimpleNamespace(active_provider_id='fixture-memory')), storage)
value = json.load(sys.stdin)
for route in value['routes']:
    state = review.get(value['batch'], ControlRoute(**route), resume=True)
print(json.dumps(state, ensure_ascii=False))
"""


def _rows(root: Path):
    with sqlite3.connect(root / "memory/archive.sqlite3") as connection:
        return {batch: json.loads(state) for batch, state in connection.execute("SELECT batch_id,state_json FROM memory_reviews")}


@pytest.mark.parametrize("mode", ["normal", "missing", "storage-failure", "authorized"])
def test_actual_native_memory_review_control(tmp_path, provider, mode):
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0,
                            0, '{}', '{}', "created", "original", None))
    seeded = None
    if mode != "missing":
        seeded = _legacy(root, SEED, mode)
        before = _rows(root)
        if mode == "normal":
            oracle = tmp_path / "oracle"
            (oracle / "memory").mkdir(parents=True)
            with sqlite3.connect(root / "memory/archive.sqlite3") as source, sqlite3.connect(oracle / "memory/archive.sqlite3") as target:
                source.backup(target)
        elif mode == "storage-failure":
            with sqlite3.connect(root / "memory/archive.sqlite3") as connection:
                connection.execute("CREATE TRIGGER refuse_review_resume BEFORE UPDATE ON memory_reviews BEGIN SELECT RAISE(ABORT,'private refusal'); END")
    routes = []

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
                identity = f"human-review-{serial}"
                writer.write(pack_socket_message({"type": "slash_command" if text.startswith("/") else "user_message",
                                                 "request_id": identity, "text": text}))
                await writer.drain()
                frames = []
                while True:
                    frame = await asyncio.wait_for(read_socket_message(reader), 40)
                    assert frame["request_id"] == identity
                    frames.append(frame)
                    if frame["type"] in ("done", "llm_done", "error"):
                        return frames

            listing = await send("/control")
            assert "memory_review" in listing[0]["text"]
            if mode == "missing":
                result = await send("/memory_review")
                assert "No pending memory proposals." in json.dumps(result)
            else:
                batch = seeded["own"]["batch_id"]
                result = await send("/memory_review")
                if mode == "normal":
                    assert result[-1]["type"] == "done"
                    assert "private owned candidate" in json.dumps(result)
                    assert "private foreign candidate" not in json.dumps(result)
                    routes.append(_rows(root)[batch]["route"])
                    foreign = await send("/memory_review " + seeded["foreign"]["batch_id"])
                    assert foreign[-1]["type"] == "error"
                    assert "private foreign candidate" not in json.dumps(foreign)
                    exact = await send("/memory_review " + batch)
                    assert exact[-1]["type"] == "done"
                    routes.append(_rows(root)[batch]["route"])
                    assert (await send("/memory_review extra args"))[-1]["type"] == "error"
                elif mode == "storage-failure":
                    assert result[-1]["type"] == "error" and "transaction refused" in json.dumps(result)
                else:
                    assert result[-1]["type"] == "error" and "provider receipt unavailable" in json.dumps(result)
            assert (await send("ordinary question after human review"))[-1]["type"] == "llm_done"
            assert (await send("/quit"))[-1]["type"] == "done"
            closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert closed["event"] == "closed"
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
    assert len(seen) == 1 and "private review" not in json.dumps(seen[0])
    if mode == "missing":
        catalog = root / "memory/archive.sqlite3"
        if catalog.exists():
            with sqlite3.connect(catalog) as connection:
                assert not connection.execute("SELECT 1 FROM sqlite_schema WHERE name='memory_reviews'").fetchone()
    elif mode == "normal":
        actual = _rows(root)
        assert actual[seeded["foreign"]["batch_id"]] == before[seeded["foreign"]["batch_id"]]
        expected = _legacy(oracle, ORACLE, {"batch": seeded["own"]["batch_id"], "routes": routes})
        assert actual[seeded["own"]["batch_id"]] == expected
        assert expected["revision"] == seeded["own"]["revision"] + 2
    else:
        assert _rows(root) == before

@pytest.mark.skipif(not sys.platform.startswith("linux"), reason="observe private child archive descriptor through procfs")
def test_native_review_shutdown_retains_root_until_work_receipt(tmp_path, provider):
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0,
                            0, '{}', '{}', "created", "original", None))
    _legacy(root, SEED, "normal")
    catalog = root / "memory/archive.sqlite3"

    async def run():
        proc = await asyncio.create_subprocess_exec(
            *_command(_build() / "pal-native", root, entry="dialogue-configured-socket"),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment(),
        )
        stderr_task = asyncio.create_task(proc.stderr.read())
        writer = None
        lock = sqlite3.connect(catalog)
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
            assert ready["event"] == "ready", ready
            lock.execute("BEGIN IMMEDIATE")
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            writer.write(pack_socket_message({"type": "slash_command", "request_id": "review-stop", "text": "/memory_review"}))
            await writer.drain()
            for _ in range(200):
                if any(os.path.realpath(fd) == str(catalog) for fd in Path(f"/proc/{proc.pid}/fd").iterdir()):
                    break
                await asyncio.sleep(.025)
            else:
                pytest.fail("native review work never opened the private archive")
            proc.send_signal(signal.SIGTERM)
            await asyncio.sleep(.2)
            with open(root / "packages/.runtime.lock", "a") as root_lock:
                with pytest.raises(BlockingIOError):
                    fcntl.flock(root_lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            lock.rollback()
            closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 40))
            # Shutdown interrupted delivery, not the storage receipt. The
            # resident must report that the human operation did not drain.
            assert closed["event"] == "error" and closed["stage"] == "common_resident_close", closed
            assert await asyncio.wait_for(proc.wait(), 30) not in (0, 99)
            with open(root / "packages/.runtime.lock", "a") as root_lock:
                fcntl.flock(root_lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        finally:
            lock.close()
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
    assert not seen
