"""Exercise assigned role reads through the installed Hub, SDK and Manager."""
import asyncio
from contextlib import asynccontextmanager, closing
import json
from pathlib import Path
import socket
import sqlite3
import sys
import tempfile
import threading

import pytest

from pal.bunshin.role_reads import MAX_PENDING_READS, RoleReads
from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message
from pal.plugins.layout import roster
from pal.plugins_builtin.bunshin.role_reads import ManagerReads
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import installed_services
from tests.test_native_proactive_tools import _role_schema


def seed_skills(sidecars):
    with closing(sqlite3.connect(sidecars / "skill/pal.sqlite3")) as state, state:
        state.executemany("""INSERT INTO behavior_skills(skill_id,module_id,title,summary,manual_text,source_kind,
              activation_terms_blob,capability_refs_blob,metadata_blob,enabled,created_at,updated_at)
              VALUES(?, 'owner', 'Policy', 'Review guidelines', ?, 'instructed',
                     '[]','[]',?,?,'2030-01-01','2030-01-01')""", [
            ("demo.guide", "guide-from-skill-617", '{"status":"active"}', 1),
            ("demo.disabled", "disabled-never-visible", '{"status":"disabled"}', 0),
            ("demo.retired", "retired-never-visible", '{"status":"deprecated"}', 1),
        ])


@asynccontextmanager
async def _link(peers, services=("web.search.v1",)):
    parent, child = socket.socketpair()
    broker = ManagerReads(parent, peers)
    access = await RoleReads.open(child.detach())
    try:
        await broker.start(services)
        yield access, broker
    finally:
        await access.close()
        await broker.close()


def test_manager_private_reads_correlate_and_do_not_offer_arbitrary_tools(monkeypatch):
    class Peers:
        async def call(self, service, data):
            assert service == "web.search.v1"
            args = json.loads(data)
            await asyncio.sleep(0.01 if args["query"] == "0" else 0)
            return data

    def unexpected(*args, **kwargs):
        pytest.fail("a read must reuse the inherited stream")

    async def exercise():
        async with _link(Peers()) as (access, broker):
            with monkeypatch.context() as patch:
                patch.setattr(socket, "socketpair", unexpected)
                patch.setattr(socket, "send_fds", unexpected)
                patch.setattr(socket, "recv_fds", unexpected)
                assert await access.skill_view() is None
                for batch in range(12):
                    requests = [{"query": str(i), "batch": batch} for i in range(8)]
                    if batch >= 8:
                        for i, args in enumerate(requests):
                            args["body"] = "中" * (20000 if i % 2 else 1)
                    results = await asyncio.gather(*(access.request("search_web", args) for args in requests))
                    assert results == requests
                with pytest.raises(RuntimeError, match="unavailable"):
                    await access.request("manage_plugin", {})
                # Reconfiguration must not install a second reader.
                await broker.start(["web.search.v1"])
                assert await access.request("search_web", {"query": "last"}) == {"query": "last"}

    asyncio.run(exercise())


def test_manager_process_uses_one_inherited_stream_for_parallel_long_reads():
    program = """
import asyncio, sys
from pal.bunshin.role_reads import RoleReads

async def main():
    access = await RoleReads.open(int(sys.argv[1]))
    try:
        for batch in range(4):
            args = [{"i": i, "batch": batch, "body": "x" * 60000} for i in range(8)]
            result = await asyncio.gather(*(access.request("search_web", item) for item in args))
            assert result == args
    finally:
        await access.close()

asyncio.run(main())
"""

    class Peers:
        def __init__(self):
            self.seen = []

        async def call(self, service, data):
            assert service == "web.search.v1"
            args = json.loads(data)
            self.seen.append((args["batch"], args["i"]))
            if args["i"] == 0:
                await asyncio.sleep(0.01)
            return data

    async def exercise():
        parent, child = socket.socketpair()
        peers = Peers()
        broker = ManagerReads(parent, peers)
        try:
            await broker.start(["web.search.v1"])
            with child:
                fd = child.fileno()
                process = await asyncio.create_subprocess_exec(
                    sys.executable, "-c", program, str(fd), pass_fds=(fd,),
                )
            try:
                assert await asyncio.wait_for(process.wait(), 30) == 0
            finally:
                if process.returncode is None:
                    process.kill()
                    await process.wait()
            assert sorted(peers.seen) == [(batch, i) for batch in range(4) for i in range(8)]
        finally:
            await broker.close()

    asyncio.run(exercise())


def test_read_frames_survive_size_boundaries_without_replaying_a_rejected_request():
    class Peers:
        def __init__(self):
            self.offered = []

        async def call(self, service, data):
            assert service == "web.search.v1"
            self.offered.append(json.loads(data))
            return data

    async def exercise():
        peers = Peers()
        async with _link(peers) as (access, _):
            with pytest.raises(TypeError):
                await access.request("search_web", {"query": object()})
            overhead = len(pack_sidecar_message({"id": 1, "operation": "search_web",
                                                 "arguments": {"query": "x" * 500}})) - 500
            args = [{"query": "x" * length} for length in (5, 1023 - overhead, 1024 - overhead, 1025 - overhead, 60000)]
            for value in args:
                assert await access.request("search_web", value) == value
            with pytest.raises(RuntimeError, match="unavailable"):
                await access.request("search_web", {"query": "x" * 65536})
            assert peers.offered == args

    asyncio.run(exercise())


def test_malformed_manager_read_never_reaches_the_provider():
    class Peers:
        calls = 0

        async def call(self, service, data):
            self.calls += 1
            return data

    async def exercise():
        request = pack_sidecar_message({"id": 1, "operation": "search_web", "arguments": {"query": "x" * 60000}})
        skipped = pack_sidecar_message({"id": 2, "operation": "search_web", "arguments": {}})
        peers = Peers()
        for frame in (request[:2], request[:1024], request[:-1], skipped, bytes([255]) * 4):
            parent, child = socket.socketpair()
            broker = ManagerReads(parent, peers)
            await broker.start(["web.search.v1"])
            try:
                with child:
                    child.setblocking(False)
                    loop = asyncio.get_running_loop()
                    await loop.sock_sendall(child, frame)
                    child.shutdown(socket.SHUT_WR)
                    assert await asyncio.wait_for(loop.sock_recv(child, 1), 3) == b""
            finally:
                await broker.close()
        assert peers.calls == 0

    asyncio.run(exercise())


def test_provider_eof_is_local_to_its_request():
    class Peers:
        async def call(self, service, data):
            if not json.loads(data):
                raise asyncio.IncompleteReadError(b"", 4)
            return data

    async def exercise():
        async with _link(Peers()) as (access, _):
            with pytest.raises(RuntimeError, match="search_web unavailable"):
                await access.request("search_web", {})
            assert await access.request("search_web", {"query": "next"}) == {"query": "next"}

    asyncio.run(exercise())


def test_cancellation_keeps_receipts_correlated_and_capacity_bounded():
    async def exercise():
        started = asyncio.Event()
        release = asyncio.Event()
        waiting = set()

        class Peers:
            async def call(self, service, data):
                index = json.loads(data)["i"]
                waiting.add(index)
                if len(waiting) == MAX_PENDING_READS:
                    started.set()
                await release.wait()
                return data

        async with _link(Peers()) as (access, _):
            requests = [asyncio.create_task(access.request("search_web", {"i": i})) for i in range(MAX_PENDING_READS)]
            await asyncio.wait_for(started.wait(), 3)
            requests[0].cancel()
            with pytest.raises(asyncio.CancelledError):
                await requests[0]
            with pytest.raises(RuntimeError, match="busy"):
                await access.request("search_web", {"i": 17})
            release.set()
            assert await asyncio.gather(*requests[1:]) == [{"i": i} for i in range(1, MAX_PENDING_READS)]
            assert await access.request("search_web", {"i": 18}) == {"i": 18}
            assert 17 not in waiting

    asyncio.run(exercise())


def test_an_unmatched_receipt_fails_every_waiter_without_reconnecting():
    async def exercise():
        parent, child = socket.socketpair()
        access = await RoleReads.open(child.detach())
        reader, writer = await asyncio.open_connection(sock=parent)
        try:
            calls = [asyncio.create_task(access.request("search_web", {"i": i})) for i in range(2)]
            assert [(await read_sidecar_message(reader))["id"] for _ in calls] == [1, 2]
            writer.write(pack_sidecar_message({"id": 3, "ok": True, "result": {}}))
            await writer.drain()
            results = await asyncio.wait_for(asyncio.gather(*calls, return_exceptions=True), 3)
            assert all(isinstance(result, ConnectionError) for result in results)
            with pytest.raises(ConnectionError, match="unexpected"):
                await access.request("search_web", {})
        finally:
            await access.close()
            writer.close()
            await writer.wait_closed()

    asyncio.run(exercise())


def test_closing_the_broker_cancels_providers_and_settles_all_callers():
    async def exercise():
        started = asyncio.Event()
        cancelled = asyncio.Event()

        class Peers:
            async def call(self, service, data):
                started.set()
                try:
                    await asyncio.Event().wait()
                finally:
                    cancelled.set()

        async with _link(Peers()) as (access, broker):
            request = asyncio.create_task(access.request("search_web", {}))
            await asyncio.wait_for(started.wait(), 3)
            await broker.close()
            assert cancelled.is_set() and not broker.pending
            with pytest.raises(ConnectionError, match="closed"):
                await asyncio.wait_for(request, 3)

    asyncio.run(exercise())


def test_manager_exit_at_capacity_cancels_all_provider_work():
    async def exercise():
        started = asyncio.Event()
        finished = asyncio.Event()
        active = set()

        class Peers:
            async def call(self, service, data):
                active.add(data)
                if len(active) == MAX_PENDING_READS:
                    started.set()
                try:
                    await asyncio.Event().wait()
                finally:
                    active.remove(data)
                    if not active:
                        finished.set()

        async with _link(Peers()) as (access, broker):
            calls = [asyncio.create_task(access.request("search_web", {"i": i})) for i in range(MAX_PENDING_READS)]
            await asyncio.wait_for(started.wait(), 3)
            await access.close()
            results = await asyncio.gather(*calls, return_exceptions=True)
            assert all(isinstance(result, ConnectionError) for result in results)
            await asyncio.wait_for(finished.wait(), 3)
            assert not active

    asyncio.run(exercise())


@pytest.mark.parametrize("memory", [False, True])
def test_installed_role_reads_approved_skills_without_borrowing_shared_storage(memory):
    seen = []
    roles = []
    finished = threading.Event()

    def respond(request):
        if any(tool["function"]["name"] == "submit_candidate" for tool in request["tools"]):
            roles.append(request)
            if len(roles) == 1:
                return _tool_calls_reply("role-read", [("guide", "call_tool", {
                    "alias": "read_skill", "arguments": {"name": "demo.guide", "include_manual": True},
                })])
            finished.set()
            return _tool_calls_reply("role-submit", [("finish", "submit_candidate", {"result_text": "Guide checked."})])
        seen.append(request)
        if len(seen) == 1:
            return _tool_calls_reply("first", [("create", "start_bunshin_workflow", {
                "title": "check-guide", "profile": "general.generic", "workspace": {"kind": "managed_git"},
                "goal": "Read the approved guide", "execution_mode": "direct", "result_recipient": "resident",
                "skill_refs": ["demo.guide"],
                "task_spec": {"objective": "Read the approved guide"},
            })])
        return _text_reply("last", "Submitted.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as location:
            root = Path(location)
            plan = roster({"bunshin": {}, "skill": {}}, memory=memory)
            plan["role_models"] = {"endpoints": ["fixture-offline"], "environment": ["PAL_SYNTHETIC_HOST_KEY"]}
            diagnostics = []
            with installed_services(root, url, "bunshin", "skill", channel_fixture=_role_schema, state_fixture=seed_skills,
                                    host_plan=plan, memory=memory, diagnostics=diagnostics):
                frames = _send_socket_turn(root / "pal.sock", "Read the guide in a workflow.")
                assert "Submitted." in str(frames), frames
                worked = finished.wait(12)
                folder = root / "sidecars/bunshin"
                with closing(sqlite3.connect(folder / "pal.sqlite3")) as manager:
                    assert not manager.execute("SELECT skill_id FROM behavior_skills").fetchall()
                with closing(sqlite3.connect(folder / "data/bunshin/bunshin.sqlite3")) as manager:
                    errors = manager.execute("SELECT error_text FROM bunshin_role_attempts LIMIT 3").fetchall()
                    errors += manager.execute("SELECT effect_type,status,last_error FROM bunshin_outbox ORDER BY rowid DESC LIMIT 6").fetchall()
                    errors += manager.execute("SELECT aggregate_type,state FROM bunshin_aggregate_snapshots LIMIT 5").fetchall()
            if not worked:
                pytest.fail(f"Role never finished. Tools {[m['content'] for req in seen for m in req['messages'] if m['role']=='tool']!s}"
                            f" attempts {errors} logs {diagnostics[0][-1400:]}")
            assert not (folder / "memory/archive.sqlite3").exists()
            if memory:
                database = root / "memory/archive.sqlite3"
                assert database.is_file()
                with closing(sqlite3.connect(database)) as catalog:
                    pins = catalog.execute("""SELECT p.workflow_id FROM workflow_pins AS p
                        JOIN workflow_memory_owners AS o USING(workflow_id)
                        JOIN generations AS g USING(generation_id)""").fetchall()
                assert len(pins) == 1
                with closing(sqlite3.connect(folder / "data/bunshin/bunshin.sqlite3")) as manager:
                    assert manager.execute("SELECT aggregate_id FROM bunshin_aggregate_snapshots "
                                           "WHERE aggregate_type='workflow'").fetchall() == pins
            matches = [m["role"] for m in roles[0]["messages"] if "guide-from-skill-617" in str(m)]
            assert matches == ["user"], matches
            receipts = [m for m in roles[1]["messages"] if m["role"] == "tool"]
            assert "guide-from-skill-617" in str(receipts), str(receipts)[-1100:]
            assert "disabled-never-visible" not in str(roles) and "retired-never-visible" not in str(roles)
    finally:
        server.shutdown()
        server.server_close()
