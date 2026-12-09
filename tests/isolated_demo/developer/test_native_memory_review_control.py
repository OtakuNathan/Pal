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

ORACLE_STEP = """
import json, sys
from pathlib import Path
from types import SimpleNamespace
from pal.control.contracts import ControlRoute
from pal.control.presentation import interaction_projection
from pal.memory.review import MemoryReviewService
from pal.memory.storage import MemoryStorage
storage = MemoryStorage(Path(sys.argv[1]))
review = MemoryReviewService(SimpleNamespace(l3_selector=SimpleNamespace(active_provider_id='fixture-memory')), storage)
value = json.load(sys.stdin)
route = ControlRoute(**value['route'])
action = value.get('action')
if action is None:
    state = review.get(value['batch'], route, resume=True)
    delivery = review.delivery(state, route, opening=True)
else:
    state = review.apply(value['batch'], action, route)
    operation = action['decision']
    view = 'view' if operation == 'save' else operation if operation in {'edit','field','view'} else 'overview'
    delivery = review.delivery(state, route, view=view, candidate_id=action.get('candidate_id',''), field=action.get('field',''),
        banner='Final review approval was saved. Provider submission is unavailable; no proposal submission was attempted.' if state['status']=='authorized' else '')
projection = interaction_projection(delivery.interaction)[0] if delivery.interaction is not None else None
print(json.dumps({'state':state,'kind':delivery.delivery_kind,'projection':projection}, ensure_ascii=False))
"""


@pytest.mark.parametrize("decision", ["skip", "accept"])
def test_actual_native_review_cards_and_manual_decisions(tmp_path, provider, decision):
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0,
                            0, '{}', '{}', "created", "original", None))
    seeded = _legacy(root, SEED, "normal")
    batch = seeded["own"]["batch_id"]
    oracle = tmp_path / "oracle"
    (oracle / "memory").mkdir(parents=True)
    with sqlite3.connect(root / "memory/archive.sqlite3") as source, sqlite3.connect(oracle / "memory/archive.sqlite3") as target:
        source.backup(target)

    async def run():
        proc = await asyncio.create_subprocess_exec(
            *_command(_build() / "pal-native", root, entry="dialogue-configured-socket"),
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=_environment(),
        )
        stderr_task = asyncio.create_task(proc.stderr.read())
        writers = []
        serial = 0
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 60))
            assert ready["event"] == "ready", ready
            first = await asyncio.open_unix_connection(root / "pal.sock")
            other = await asyncio.open_unix_connection(root / "pal.sock")
            writers.extend((first[1], other[1]))

            async def send(peer, body):
                nonlocal serial
                serial += 1
                identity = f"review-card-{serial}"
                reader, writer = peer
                writer.write(pack_socket_message({**body, "request_id": identity}))
                await writer.drain()
                frames = []
                while True:
                    frame = await asyncio.wait_for(read_socket_message(reader), 40)
                    assert frame["request_id"] == identity
                    frames.append(frame)
                    if frame["type"] in ("done", "llm_done", "error"):
                        return frames

            def slash(text):
                return {"type": "slash_command", "text": text}

            def select(token, inputs=None):
                return {"type": "interaction_result", "interaction_id": batch, "button_token": token,
                        **({"input_values": inputs} if inputs is not None else {})}

            def card(frames):
                assert frames[-1]["type"] == "done", frames
                return frames[0]["interaction"]

            def token(projection, label):
                rows = [*projection["buttons"], *(row for item in projection["items"] for row in item["buttons"])]
                return next(button["token"] for row in rows for button in row if button["label"] == label)

            async def compare(frames, action=None):
                route = _rows(root)[batch]["route"]
                expected = _legacy(oracle, ORACLE_STEP, {"batch": batch, "route": route, "action": action})
                assert _rows(root)[batch] == expected["state"]
                assert frames[0]["type"] == expected["kind"]
                assert card(frames) == expected["projection"]
                return card(frames)

            async def advance(projection, label, operation, candidate="", field="", inputs=None):
                choice = projection["inputs"][0]["submit"]["token"] if inputs is not None else token(projection, label)
                frames = await send(first, select(choice, inputs))
                args = {"decision": operation, "revision": projection["revision"], "candidate_id": candidate, "field": field}
                if inputs is not None:
                    args["input_values"] = inputs
                return await compare(frames, args)

            initial = await compare(await send(first, slash("/memory_review " + batch)))
            before = _rows(root)
            accept = token(initial, "Accept")
            assert (await send(other, select(accept)))[-1]["type"] == "error"
            assert (await send(first, select("forged-token")))[-1]["type"] == "error"
            assert (await send(first, select(accept, {"value": "not expected"})))[-1]["type"] == "error"
            assert _rows(root) == before

            # Reopening on a different physical peer owns the new
            # presentation, even though the legacy private socket owner is
            # the same endpoint.
            replacement = await compare(await send(other, slash("/memory_review " + batch)))
            before = _rows(root)
            assert (await send(first, select(token(replacement, "Accept"))))[-1]["type"] == "error"
            assert _rows(root) == before
            initial = await compare(await send(first, slash("/memory_review " + batch)))
            accept = token(initial, "Accept")

            # A storage-only revision change cannot be made authoritative
            # by a still-present physical token (private fixture fault).
            for base in (root, oracle):
                with sqlite3.connect(base / "memory/archive.sqlite3") as connection:
                    state = _rows(base)[batch]
                    state["revision"] += 1
                    connection.execute("UPDATE memory_reviews SET state_json=? WHERE batch_id=?",
                                       (json.dumps(state, ensure_ascii=False), batch))
            before = _rows(root)
            stale = await send(first, select(accept))
            assert stale[-1]["type"] == "error" and "review has changed" in json.dumps(stale)
            assert _rows(root) == before
            initial = await compare(await send(first, slash("/memory_review " + batch)))
            accept = token(initial, "Accept")

            edited = await advance(initial, "Edit", "edit", "c1")
            assert (await send(first, select(accept)))[-1]["type"] == "error"
            field = await advance(edited, "Title", "field", "c1", "title")
            assert (await send(first, select(field["inputs"][0]["submit"]["token"], {"unexpected": "bad"})))[-1]["type"] == "error"
            updated = await advance(field, "Save changes", "save", "c1", "title", {"value": "Human edited title"})
            marked = await advance(updated, "Reject" if decision == "skip" else "Accept", decision, "c1")
            final = await advance(marked, "Finish without saving" if decision == "skip" else "Submit accepted items", "submit")
            state = _rows(root)[batch]
            assert state["status"] == ("completed" if decision == "skip" else "authorized")
            if decision == "skip":
                assert "Memory review complete" in final["text"]
                assert not final["buttons"]
            else:
                assert "no proposal submission was attempted" in final["text"]
                assert state["drafts"][0]["content"]["title"] == "Human edited title"
            before = _rows(root)
            assert (await send(first, select(token(marked, "Finish without saving" if decision == "skip" else "Submit accepted items"))))[-1]["type"] == "error"
            assert _rows(root) == before
            assert _rows(root)[seeded["foreign"]["batch_id"]] == seeded["foreign"]
            assert (await send(first, {"type": "user_message", "text": "ordinary question after review cards"}))[-1]["type"] == "llm_done"
            assert (await send(first, slash("/quit")))[-1]["type"] == "done"
            assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))["event"] == "closed"
            assert await asyncio.wait_for(proc.wait(), 30) == 0
        finally:
            for writer in writers:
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
    assert len(seen) == 1 and "private review" not in json.dumps(seen[0]) and "Human edited title" not in json.dumps(seen[0])


@pytest.mark.parametrize("mode", ["normal", "noninteractive"])
def test_actual_external_review_card_delivery(tmp_path, provider, mode):
    from tests.isolated_demo.developer.test_native_python_channel import (
        _edge_environment, _external_row, _language_registry, _manifest, _native_image_args,
    )

    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
    seed = SEED.replace("ControlRoute(endpoint, 'socket', {'session_id':'old-session'})",
                        "ControlRoute(endpoint, 'fixture_provider', {'chat_id':'fixture-chat','user_id':'fixture-user'})")
    seed = seed.replace("'fixture-socket'", "'fixture-external'")
    seeded = _legacy(root, seed, "normal")
    batch = seeded["own"]["batch_id"]
    oracle = tmp_path / "oracle"
    (oracle / "memory").mkdir(parents=True)
    with sqlite3.connect(root / "memory/archive.sqlite3") as source, sqlite3.connect(oracle / "memory/archive.sqlite3") as target:
        source.backup(target)
    registry = _language_registry(tmp_path / "language.json", module="tests.isolated_demo.developer.python_review_channel_fixture")
    args = _native_image_args(_build(), root, registry)
    env = _edge_environment(mode)
    memcheck = os.environ.get("PAL_NATIVE_PYTHON_CHANNEL_MEMCHECK") == "1"
    if memcheck:
        args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *args]
    result = subprocess.run(args, capture_output=True, text=True, env=env, timeout=120 if memcheck else 40)
    if memcheck:
        print(result.stderr)
    assert result.returncode == 0, (result.stdout, result.stderr)
    events = [json.loads(line) for line in result.stdout.splitlines()]
    replies = {event["request"]: event["frames"] for event in events if event["event"] == "external_review_reply"}
    assert events[-1]["event"] == "closed"
    assert len(seen) == 1 and "private review" not in json.dumps(seen[0])
    route = _rows(root)[batch]["route"]
    prior = _legacy(oracle, ORACLE_STEP, {"batch": batch, "route": route})
    if mode == "noninteractive":
        assert set(replies) == {"review-open", "ordinary", "quit"}
        assert "does not yet support review interactions" in json.dumps(replies["review-open"])
        assert _rows(root)[batch] == prior["state"]
    else:
        assert set(replies) == {"review-open", "wrong-actor", "wrong-owner", "reject", "finish", "ordinary", "quit"}
        assert replies["wrong-actor"][0][0] == "failure"
        assert replies["wrong-owner"][0][0] == "failure"
        for request, operation, candidate, frame_mode in (
                ("review-open", None, "", "open"), ("reject", "skip", "c1", "update"), ("finish", "submit", "", "resolve")):
            if operation:
                prior = _legacy(oracle, ORACLE_STEP, {"batch": batch, "route": route,
                    "action": {"decision": operation, "revision": str(prior["state"]["revision"]), "candidate_id": candidate, "field": ""}})
            card = replies[request][0]
            assert card[:2] == ["interaction", frame_mode]
            assert json.loads(card[2]) == prior["projection"]
        assert prior["state"]["status"] == "completed"
        assert _rows(root)[batch] == prior["state"]
    assert _rows(root)[seeded["foreign"]["batch_id"]] == seeded["foreign"]
