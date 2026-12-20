"""Exercise assigned role reads through the installed Hub, SDK and Manager."""
import asyncio
from contextlib import closing
import json
from pathlib import Path
import select
import socket
import sqlite3
import tempfile
import threading

import pytest

from pal.bunshin.role_reads import RoleReads
from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync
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


def test_manager_private_reads_correlate_and_do_not_offer_arbitrary_tools():
    class Peers:
        async def call(self, service, data):
            assert service == "web.search.v1"
            args = json.loads(data)
            await asyncio.sleep(0.01 if args["query"] == "0" else 0)
            return data

    async def exercise():
        local, remote = socket.socketpair(type=socket.SOCK_DGRAM)
        access = RoleReads(remote.detach())
        broker = ManagerReads(local, Peers())
        broker.start(["web.search.v1"])
        try:
            assert await access.skill_view() is None
            for batch in range(8):
                requests = [{"query": str(i), "batch": batch} for i in range(8)]
                results = await asyncio.gather(*(asyncio.to_thread(access.request, "search_web", args)
                                                 for args in requests))
                assert results == requests
            for batch in range(4):
                requests = [{"query": str(i), "body": "中" * (20000 if i % 2 else 1), "batch": batch}
                            for i in range(8)]
                results = await asyncio.gather(*(asyncio.to_thread(access.request, "search_web", args)
                                                 for args in requests))
                assert results == requests
            with pytest.raises(RuntimeError, match="unavailable"):
                await asyncio.to_thread(access.request, "manage_plugin", {})
        finally:
            access.close()
            await broker.close()

    asyncio.run(exercise())


def test_role_read_sends_a_single_datagram_before_streaming_any_tail(monkeypatch):
    send_fds = socket.send_fds
    offered = []

    def transfer(channel, buffers, fds):
        # The passed stream must not carry data before the receiver takes it.
        with socket.fromfd(fds[0], socket.AF_UNIX, socket.SOCK_STREAM) as peer:
            assert not select.select([peer], [], [], 0)[0]
        offered.append(b"".join(buffers))
        return send_fds(channel, buffers, fds)

    class Peers:
        async def call(self, service, data):
            assert service == "web.search.v1"
            return data

    async def exercise():
        local, remote = socket.socketpair(type=socket.SOCK_DGRAM)
        access = RoleReads(remote.detach())
        broker = ManagerReads(local, Peers())
        broker.start(["web.search.v1"])
        monkeypatch.setattr(socket, "send_fds", transfer)
        try:
            with pytest.raises(TypeError):
                await asyncio.to_thread(access.request, "search_web", {"query": object()})
            assert not offered
            overhead = len(pack_sidecar_message({"operation": "search_web", "arguments": {"query": "x" * 500}})) - 500
            for length in (5, 1023 - overhead, 1024 - overhead, 1025 - overhead, 60000):
                query = "x" * length
                args = {"query": query}
                assert await asyncio.to_thread(access.request, "search_web", args) == args
                frame = pack_sidecar_message({"operation": "search_web", "arguments": args})
                assert offered[-1] == frame[:1024]
            assert [len(packet) for packet in offered[1:]] == [1023, 1024, 1024, 1024]
        finally:
            access.close()
            await broker.close()

    asyncio.run(exercise())


def test_incomplete_manager_read_never_reaches_the_provider():
    def request(channel, packet, tail=None):
        sender, remote = socket.socketpair()
        with sender, remote:
            sender.settimeout(3)
            assert socket.send_fds(channel, [packet], [remote.fileno()]) == len(packet)
            if tail is not None:
                assert sender.recv(1) == b"+"
                sender.sendall(tail)
            sender.shutdown(socket.SHUT_WR)
            with sender.makefile("rb") as stream:
                return read_sidecar_message_sync(stream)

    class Peers:
        calls = 0

        async def call(self, service, data):
            self.calls += 1
            return data

    async def exercise():
        local, remote = socket.socketpair(type=socket.SOCK_DGRAM)
        peers = Peers()
        broker = ManagerReads(local, peers)
        broker.start(["web.search.v1"])
        try:
            with remote:
                frame = pack_sidecar_message({"operation": "search_web", "arguments": {"query": "abc"}})
                long_frame = pack_sidecar_message({"operation": "search_web", "arguments": {"query": "x" * 2048}})
                for packet, tail in [(frame[:2], None), (frame[:-1], None), (long_frame[:1024], long_frame[1024:-1])]:
                    result = await asyncio.to_thread(request, remote, packet, tail)
                    assert result == {"ok": False, "error": "incomplete_request"}
                for packet in (frame + frame, b"\xff" * 1024):
                    result = await asyncio.to_thread(request, remote, packet)
                    assert result["ok"] is False
                assert peers.calls == 0
        finally:
            await broker.close()

    asyncio.run(exercise())


def test_provider_eof_is_not_reported_as_an_incomplete_request():
    class Peers:
        async def call(self, service, data):
            raise asyncio.IncompleteReadError(b"", 4)

    async def exercise():
        local, remote = socket.socketpair(type=socket.SOCK_DGRAM)
        access = RoleReads(remote.detach())
        broker = ManagerReads(local, Peers())
        broker.start(["web.search.v1"])
        try:
            with pytest.raises(RuntimeError, match="search_web unavailable"):
                await asyncio.to_thread(access.request, "search_web", {"query": "example"})
        finally:
            access.close()
            await broker.close()

    asyncio.run(exercise())


def test_closing_reads_releases_an_accepted_stream_before_the_task_runs():
    async def exercise():
        local, remote = socket.socketpair(type=socket.SOCK_DGRAM)
        broker = ManagerReads(local, None)
        broker.start([])
        sender, peer = socket.socketpair()
        with sender, remote:
            with peer:
                request = pack_sidecar_message({"operation": "role_view", "arguments": {}})
                assert socket.send_fds(remote, [request], [peer.fileno()]) == len(request)
            broker._accept()
            assert len(broker.pending) == 1
            await broker.close()
            assert not broker.pending
            assert select.select([sender], [], [], 1)[0]
            assert sender.recv(1) == b""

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
