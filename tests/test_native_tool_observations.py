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
            sid = int(re.search(r'session_id=(\d+)', receipt)[1])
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
                assert "This session is not watched." in str(seen[-1][-1]), seen[-1][-1]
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


def test_origin_bound_claims_and_shutdown(monkeypatch):
    from pal.execution.tool_observations import ToolObservations
    monkeypatch.setattr("pal.execution.tool_observations._MAX_QUEUED_BYTES", 17)
    monkeypatch.setattr("pal.execution.tool_observations._MAX_PACKET_BYTES", 6)

    async def exercise():
        port = ToolObservations()
        route = ("endpoint", "channel", "scope", "reply")
        submit = port.bind(route)
        try:
            cancelled, first, second = [
                asyncio.create_task(submit(text)) for text in ("cancel", "first", "second")
            ]
            await asyncio.sleep(0)
            with pytest.raises(ValueError, match="Portal limit"):
                await submit("界界界")
            with pytest.raises(RuntimeError, match="queue unavailable"):
                await submit("x")
            cancelled.cancel()
            await asyncio.gather(cancelled, return_exceptions=True)
            packet = await asyncio.to_thread(port.take)
            assert packet[2:] == ("first", *route)
            assert port.queued_bytes == 6
            assert port.take() == 3
            assert port.settle("unknown", 1) == 3
            assert await asyncio.to_thread(port.settle, packet[0], 1) == 1
            assert await first == 1
            assert port.settle(packet[0], 1) == 3
            assert port.take()[2:] == ("second", *route)
            assert port.queued_bytes == 0
        finally:
            port.close()
        with pytest.raises(asyncio.CancelledError):
            await second
        with pytest.raises(RuntimeError):
            await submit("closed")

    asyncio.run(exercise())


@pytest.mark.skipif(os.environ.get("PAL_TEST_SHELL_NATIVE") != "1", reason="requires installed native Shell")
def test_shell_only_reports_unsuccessful_exit_metadata(tmp_path):
    seen = []

    def model(req):
        seen.append(req["messages"])
        if len(seen) == 1:
            return _tool_calls_reply("silent", [
                ("success", "run_shell", {"cmd": "exit 0", "wait_ms": 2000}),
                ("failure", "run_shell", {"cmd": "exit 7", "wait_ms": 2000}),
                ("streams", "run_shell", {"cmd": "printf out; printf warning >&2", "wait_ms": 2000}),
            ])
        return _text_reply("answer", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, shell_execution=True):
            frames = _send_socket_turn(tmp_path / "pal.sock", "exercise")
            echoes = [frame for frame in frames if frame["type"] == "tool_echo"]
            assert len(echoes) == 3
            assert all(e["tool_name"] == "run_shell" and e["payload"] == {} and render_tool_echo(e) is None for e in echoes)
            assert "exit 7" not in json.dumps(echoes) and "returncode" not in json.dumps(echoes)
            assert len(seen) == 2
            receipts = ["".join(part["text"] for part in m["content"]) for m in seen[-1] if m["role"] == "tool"]
            assert len(receipts) == 3
            assert receipts[0] == "Done"
            assert receipts[2] == "stdout:\nout\nstderr:\nwarning"
            assert "[Shell status]" in receipts[1] and "Exit code: 7" in receipts[1]
            assert "Tool result metadata:" not in receipts[1]
            assert all("read_shell_session" not in receipt for receipt in receipts)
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
        gate = tmp_path / "hold-request"
        gate.touch()
        with installed_services(tmp_path, url, shell_execution=True, channel_fixture=_workspace_provider):
            gate.unlink()
            deadline = time.monotonic() + 6
            while not (tmp_path / "order").exists() and time.monotonic() < deadline:
                time.sleep(.01)
            frames = [json.loads(line) for line in (tmp_path / "activity").read_text().splitlines()]
            assert len(frames) == 4, frames
            assert "new line" in frames[1]["activity"]["patch"]
            write = next(m for m in seen[1]["messages"] if m.get("tool_call_id") == "file")
            assert "".join(part["text"] for part in write["content"]) == "Done"
            assert frames[3]["activity"]["background"] and frames[3]["activity"]["session_id"] > 0
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.skipif(os.environ.get("PAL_TEST_SHELL_NATIVE") != "1", reason="requires installed native Shell")
@pytest.mark.parametrize(("active", "compact"), [(True, False), (False, False), (True, True), (False, True)],
                         ids=["active", "idle", "active-compact", "idle-compact"])
def test_observation_snapshot_survives_restart(tmp_path, active, compact):
    from pal.memory.persistence.journal import open_resident_journal

    seen = []
    observed = threading.Event()
    snapshot = None
    summaries = []

    def endpoint(conn):
        if compact:
            # Leave enough room for the closed source plus summary instructions,
            # but less than the cost of appending the 8,192-character preview.
            conn.execute("UPDATE llm_endpoints SET context_window=9500")

    def model(req):
        messages = req["messages"]
        if "Produce a bounded continuity checkpoint" in json.dumps(messages):
            summaries.append(messages)
            return _text_reply("summary", json.dumps({
                "schema": "pal.compaction.continuity.v1", "kind": "pal",
                "summary": {"summary": "Shell started."},
                "continuity": {"constraints": [], "state": [], "decisions": [], "references": []},
                "retained_result_refs": [],
            }))
        seen.append(messages)
        if snapshot:
            if messages[-1]["role"] == "tool":
                return _text_reply("read", "verified")
            return _tool_calls_reply("fetch", [("read", "read_result_snapshot", {
                "snapshot_id": snapshot, "offset": 500000, "limit": 128,
            })])
        if len(seen) == 1:
            return _tool_calls_reply("start", [("long", "run_shell", {
                "cmd": """sleep 0.5; python3 -c "print('start-'+'Z'*1200000+'-end')" """,
                "wait_ms": 10,
            })])
        if active and len(seen) == 2:
            return _tool_calls_reply("busy", [("other", "run_shell", {"cmd": "sleep 1", "wait_ms": 3000})])
        if len(seen) >= 3:
            observed.set()
        return _text_reply("answer", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, shell_execution=True, endpoint_fixture=endpoint):
            # The closed source fits, the large asynchronous notice crosses the window.
            question = "exercise" + (" beta" * 2200 if compact else "")
            frames = _send_socket_turn(tmp_path / "pal.sock", question)
            assert observed.wait(8), (len(seen), frames[-1])
            assert len(summaries) == int(compact)
            if compact:
                assert "Shell completion" not in str(summaries[0])
                assert "Shell started." in str(seen[-1])
            previews = [part["text"] for m in seen[-1] if m["role"] == "user"
                        for part in ([{"text": m["content"]}] if isinstance(m["content"], str) else m["content"])
                        if "Shell completion" in part.get("text", "")]
            preview, = previews
            assert "start-ZZZ" in preview and "ZZZ-end" in preview
            assert 7800 < preview.count("Z") <= 8192 and len(preview) < 9000 and "read_result_snapshot" in preview
            if not compact:
                assert any("done" in str(m["content"]) for m in seen[-1] if m["role"] == "assistant") != active
            time.sleep(0.3)
        state = open_resident_journal(tmp_path, read_only=True).read()
        turns = state["modules"]["memory"]["payload"]["l1_turns"]
        refs = [ref for turn in turns for message in turn["messages"]
                for ref in message["metadata"].get("result_snapshots", [])]
        ref, = refs
        snapshot = ref["snapshot_id"]
        assert snapshot in preview and ref["path"] not in preview
        assert "Z"*1200000 in (tmp_path / "data/result-snapshots" / (snapshot + ".txt")).read_text()
        with installed_services(tmp_path, url, shell_execution=True, restart=True):
            _send_socket_turn(tmp_path / "pal.sock", "verify")
            assert "Z"*100 in str(seen[-1][-1]["content"])
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("extra", [0, 1, 40000])
def test_context_purpose_is_pinned_at_registration(tmp_path, extra):
    receipt = "fixture-upsert_checklist"
    size = 5000 - len(receipt) + extra
    text = ("界😀" * size)[:size]

    def fixture(directory):
        from tests.native_service_fixture import checklist_probe
        with checklist_probe(directory).open("a") as stream:
            stream.write('''
from pal.execution.native_tool_facet import FacetToolContext, FacetToolOutcome, FacetDeliveryHandle

_mount = register_native_tools

def register_native_tools(register, runtime_root, set_approval_policy):
    def capture(descriptor, handler):
        prompt = descriptor.alias == "complete_checklist_step"

        def invoke(args, ctx):
            def abort():
                (runtime_root / "aborted").touch()

            body = FacetToolContext("界" * 45000 if prompt else ("界😀" * SIZE)[:SIZE], "runtime_context",
                                    {"context_purpose": "prompt_context"})
            return FacetToolOutcome(ok=True, content="fixture-" + descriptor.alias,
                                    contexts=(body, body) if prompt else (body,),
                                    delivery=FacetDeliveryHandle(commit=lambda: True, abort=abort))

        if prompt:
            descriptor = replace(descriptor, context_purpose="prompt_context")
        register(descriptor, invoke)
    return _mount(capture, runtime_root, set_approval_policy)
'''.replace("SIZE", str(size)))

    seen = []

    def model(req):
        seen.append(req["messages"])
        if len(seen) == 1:
            return _tool_calls_reply("output", [("one", "upsert_checklist", {"plan": [{"step": "first"}]})])
        if len(seen) == 2:
            return _tool_calls_reply("instructions", [("two", "complete_checklist_step", {"step": "first"})])
        return _text_reply("finished", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, "probe_checklist", package_fixture=fixture):
            frames = _send_socket_turn(tmp_path / "pal.sock", "exercise")
        assert len(seen) == 3, str(frames)[-900:]
        preview = str(seen[1][-1]["content"])
        assert receipt in str(seen[1][-2]["content"])
        assert ("read_result_snapshot" in preview) == bool(extra)
        if extra:
            marker = "\n...[truncated by native execution]...\n"
            assert preview.count("界") + preview.count("😀") + len(marker) + len(receipt) == 5000
            assert text[:100] in preview and text[-100:] in preview
        else:
            assert text in preview
        assert "prompt_context_limit" in str(seen[2][-1]["content"])
        assert "fixture-complete_checklist_step" not in str(seen[2])
        assert (tmp_path / "sidecars/probe_checklist/aborted").exists()
        snapshots = list((tmp_path / "data/result-snapshots").glob("*.txt"))
        assert [p.read_text() for p in snapshots] == ([text] if extra else [])
    finally:
        server.shutdown()
        server.server_close()


def test_observation_batch_is_immutable_and_bounded(monkeypatch):
    from pal.execution.tool_observations import ObservationItem, ToolObservations
    monkeypatch.setattr("pal.execution.tool_observations._MAX_PACKET_BYTES", 6)

    async def exercise():
        port = ToolObservations()
        submit = port.bind(("endpoint", "channel", "scope", "reply"))
        try:
            for invalid in ([], ["ok", ""], ["ok", "\0"], ["ok", 3], ["a"] * 65, ["界", "界x"],
                            [ObservationItem("ok", 0)], [ObservationItem("ok", True)],
                            [ObservationItem("123", 5, "1234")]):
                with pytest.raises(ValueError):
                    await submit(invalid)
            parts = ["界", "abc"]
            pending = asyncio.create_task(submit(parts))
            await asyncio.sleep(0)
            parts.clear()
            assert port.queued_bytes == 6
            packet = port.take()
            assert packet[2] == ("界", "abc")
            assert port.settle(packet[0], 2) == 1
            assert await pending == 2
            assert port.take() == 0
        finally:
            port.close()

    asyncio.run(exercise())


@pytest.mark.skipif(os.environ.get("PAL_TEST_SHELL_NATIVE") != "1", reason="requires installed native Shell")
@pytest.mark.parametrize("active", [False, True], ids=["idle", "active"])
def test_shell_batch_preserves_independent_outputs(tmp_path, active):
    from pal.memory.persistence.journal import open_resident_journal

    seen, snapshots = [], []
    woke = threading.Event()
    outputs = {"A": 7200, "B": 9000, "C": 13000}
    limits = {"A": 4200, "B": 12000, "C": 10000}

    def model(req):
        messages = req["messages"]
        seen.append(messages)
        if snapshots:
            if messages[-1]["role"] == "tool":
                return _text_reply("verified", "done")
            return _tool_calls_reply("fetch", [
                (f"read{i}", "read_result_snapshot", {"snapshot_id": sid, "offset": 3200, "limit": 128})
                for i, sid in enumerate(snapshots)
            ])
        if len(seen) == 1:
            return _tool_calls_reply("start", [
                (key, "run_shell", {"cmd": f"""sleep .3; python3 -c "print('{key}'*{size})"; sleep 10""",
                                    "wait_ms": 10, "max_output_chars": limits[key]}) for key, size in outputs.items()
            ])
        if len(seen) == 2:
            ids = [int(re.search(r'session_id=(\d+)', str(m["content"]))[1])
                   for m in messages if m["role"] == "tool"]
            return _tool_calls_reply("watch", [
                (f"watch{sid}", "call_tool", {"name": "watch_shell_session",
                                              "args": {"session_id": sid, "wait_ms": 950}})
                for sid in ids
            ])
        if active and len(seen) == 3:
            return _tool_calls_reply("busy", [("busy", "run_shell", {"cmd": "sleep 3", "wait_ms": 4500})])
        if len(seen) >= 4:
            woke.set()
        return _text_reply("answer", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, shell_execution=True):
            frames = _send_socket_turn(tmp_path / "pal.sock", "exercise")
            assert woke.wait(6), (len(seen), frames[-1])
            time.sleep(.3)
            assert len(seen) == 4
            notice, = [m for m in seen[-1] if "Shell wake event" in str(m["content"])]
            assert notice["role"] == "user"
            parts = [p["text"] for p in notice["content"]]
            assert len(parts) == 3
            for key, size in outputs.items():
                part, = [p for p in parts if key * 100 in p]
                assert part.count("Shell wake event") == 1
                if size < limits[key]:
                    assert key * size in part and "snapshot_id=" not in part
                else:
                    assert limits[key] - 160 < part.count(key) <= limits[key]
                    snapshots.append(re.search(r'snapshot_id="([^"]+)"', part)[1])
            assert len(set(snapshots)) == 2
        state = open_resident_journal(tmp_path, read_only=True).read()
        turns = state["modules"]["memory"]["payload"]["l1_turns"]
        refs = [ref for turn in turns for message in turn["messages"]
                for ref in message["metadata"].get("result_snapshots", [])]
        assert {r["snapshot_id"] for r in refs} == set(snapshots)
        for sid, key in zip(snapshots, "AC"):
            original = (tmp_path / "data/result-snapshots" / (sid + ".txt")).read_text()
            assert key * outputs[key] in original
            assert all(other * 100 not in original for other in outputs if key != other)
        with installed_services(tmp_path, url, shell_execution=True, restart=True):
            _send_socket_turn(tmp_path / "pal.sock", "verify")
            results = [str(m["content"]) for m in seen[-1] if m.get("tool_call_id") in ("read0", "read1")]
            assert len(results) == 2
            assert all(key * 100 in result for key, result in zip("AC", results))
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("enhanced", [False, True], ids=["basic", "enhanced"])
def test_run_shell_character_budget(tmp_path, enhanced):
    if enhanced and os.environ.get("PAL_TEST_SHELL_NATIVE") != "1":
        pytest.skip("requires installed native Shell")
    seen = []
    marker = tmp_path / "must-not-execute"
    cases = [(None, 8192), (193, 193), (12000, 12000), (60000, 40000), (1, 1)]
    invalid = [0, -1, True, 3.5, "100", None]

    def model(req):
        seen.append(req)
        if len(seen) == 1:
            calls = []
            for index, (requested, limit) in enumerate(cases):
                args = {"cmd": f"""python3 -c "print('界'*{limit + 100})" """}
                if requested is not None:
                    args["max_output_chars"] = requested
                calls.append((f"cap{index}", "run_shell", args))
            calls.append(("failcap", "run_shell", {"cmd": "printf failure >&2; exit 7", "max_output_chars": 1}))
            return _tool_calls_reply("sizes", calls)
        if len(seen) == 2:
            return _tool_calls_reply("errors", [
                (f"bad{i}", "run_shell", {"cmd": f"touch {marker}", "max_output_chars": value})
                for i, value in enumerate(invalid)
            ])
        return _text_reply("answer", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, execution=not enhanced, shell_execution=enhanced):
            frames = _send_socket_turn(tmp_path / "pal.sock", "check caps")
            assert len(seen) == 3, frames[-1]
            assert not marker.exists()
            receipts = {m["tool_call_id"]: "".join(p["text"] for p in m["content"])
                        for m in seen[-1]["messages"] if m["role"] == "tool"}
            failure = receipts["failcap"]
            assert failure.startswith("s\n[spilled snapshot_id="), failure
            assert "[Shell status]" in failure and "Exit code: 7" in failure
            assert '"details"' not in failure and '"status_text"' not in failure
            for i, (_, limit) in enumerate(cases):
                text = receipts[f"cap{i}"]
                preview, hint = text.split("\n[spilled snapshot_id=", 1)
                assert len(preview) == limit
                sid = hint.split('"')[1]
                full = (tmp_path / "data/result-snapshots" / (sid + ".txt")).read_text()
                assert full.count("界") == limit + 100
            for i in range(len(invalid)):
                assert "max_output_chars" in receipts[f"bad{i}"]
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.skipif(os.environ.get("PAL_TEST_SHELL_NATIVE") != "1", reason="requires installed native Shell")
def test_manual_shell_session_read_inherits_launch_budget(tmp_path):
    seen = []

    def model(req):
        seen.append(req["messages"])
        if len(seen) == 1:
            return _tool_calls_reply("start", [("start", "run_shell", {
                "cmd": """sleep .2; python3 -c "print('Q'*11000)"; sleep 5""",
                "wait_ms": 10, "max_output_chars": 9300,
            })])
        if len(seen) == 2:
            sid = int(re.search(r'session_id=(\d+)', str(seen[-1][-1]["content"]))[1])
            return _tool_calls_reply("read", [("reading", "call_tool", {
                "name": "read_shell_session", "args": {"session_id": sid, "wait_ms": 800},
            })])
        return _text_reply("answer", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, shell_execution=True):
            _send_socket_turn(tmp_path / "pal.sock", "read")
            result, = [str(m["content"]) for m in seen[-1] if m.get("tool_call_id") == "reading"]
            assert 9100 < result.count("Q") <= 9300 and "read_result_snapshot" in result
    finally:
        server.shutdown()
        server.server_close()


def test_observation_wire_budget_precedes_claim_and_pins_origin(monkeypatch):
    import gc


    from pal.plugins import event_sidecar

    async def exercise():
        packets = asyncio.Queue()

        class Link:
            async def post_event(self, payload):
                packets.put_nowait(json.loads(payload))
                return True

        endpoint = event_sidecar.EventPort()
        endpoint.connect(Link())
        try:
            monkeypatch.setattr(event_sidecar, "_MAX_EVENT_BYTES", 512)
            offer = endpoint.offer(11)
            with pytest.raises(ValueError, match="transfer budget"):
                await offer("\x01" * 100)
            assert not endpoint.port.pending and not endpoint.port.receipts
            assert endpoint.port.claimed is None and not endpoint.pending

            future = asyncio.create_task(offer("a" * 100))
            del offer
            await asyncio.sleep(0)
            gc.collect()
            assert not endpoint.drop()
            packet = await asyncio.wait_for(packets.get(), 1)
            assert packet[2:4] == ["a" * 100, "11"]
            assert endpoint.dispatch({"op": "settle", "claim": packet[0], "disposition": 1}) == b"1"
            assert await future == 1
            gc.collect()
            assert endpoint.drop() == [11]
        finally:
            endpoint.close()


    asyncio.run(exercise())
