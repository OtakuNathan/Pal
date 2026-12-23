"""Asynchronous submission and physical callback lifetime on a real facet loop."""
import asyncio
import json
import sys
import threading
from types import ModuleType

import pytest

from pal.execution import native_tool_facet as facet
from tests import native_facet_calls as fixture_calls


@pytest.fixture
def provider(tmp_path, monkeypatch):
    plugin = ModuleType("fixture_completion")
    monkeypatch.setitem(sys.modules, plugin.__name__, plugin)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [plugin.__name__]}))
    yield plugin, str(tmp_path)
    assert facet.close_tool_facet(str(tmp_path)) == 0


@pytest.mark.parametrize("version", [None, 1, True, "2", 3])
def test_incompatible_handler_never_reaches_registration(provider, version, caplog):
    plugin, root = provider
    if version is not None:
        plugin.PAL_TOOL_FACET_API = version
    plugin.register_native_tools = lambda *_: pytest.fail("registered an incompatible provider")
    assert facet.open_tool_facet(root) == 1
    assert "PAL_TOOL_FACET_API = 2" in caplog.text


def test_pending_handler_yields_and_delivery_runs_on_original_loop(provider):
    plugin, root = provider
    plugin.PAL_TOOL_FACET_API = 2
    started = threading.Event()
    complete = threading.Event()
    release = asyncio.Event()
    calls = []
    replies = []
    loops = []

    async def handler(args, context):
        assert "run_async" not in context
        loops.append(asyncio.get_running_loop())
        if args.get("hold"):
            started.set()
            await release.wait()
        else:
            release.set()
            return facet.FacetToolOutcome(True, "second")

        async def commit():
            loops.append(asyncio.get_running_loop())
            calls.append("commit")
            return True

        async def ack():
            loops.append(asyncio.get_running_loop())
            calls.append("ack")

        return facet.FacetToolOutcome(True, "first", delivery=facet.FacetDeliveryHandle(
            commit=commit, acknowledge=ack, abort=lambda: calls.append("abort")))

    async def close():
        loops.append(asyncio.get_running_loop())
        calls.append("close")

    def register(add, root, policy):
        add(facet.FacetToolDescriptor("test", "test", "test", {"type": "object"}, is_parallel_safe=False), handler)
        return facet.FacetToolSession(close=close)

    plugin.register_native_tools = register
    assert facet.open_tool_facet(root) == 0
    assert facet.lifecycle_tool_facet(root, 1, "t") == 0

    def receive(reply):
        replies.append(reply)
        if len(replies) == 2:
            complete.set()
        return True

    def submit(number, generation=1):
        request = ("t", str(number), "test", "test", json.dumps({"hold": number == 1}), "direct", 0, number - 1, 2)
        return facet.start_tool_invocation_v2(root, generation, (request, lambda *_: "none"), receive)

    assert submit(1, 999) == 1
    assert submit(1) == 0
    assert started.wait(3)
    assert not replies
    assert submit(2) == 0
    assert complete.wait(3)
    assert [reply[3] for reply in replies] == ["second", "first"]
    token = replies[-1][11]
    assert token
    assert fixture_calls.settle_tool_delivery_facet(root, token, 1) == 0
    assert fixture_calls.settle_tool_delivery_facet(root, token, 3) == 0
    assert fixture_calls.settle_tool_delivery_facet(root, token, 3) == 1
    assert facet.lifecycle_tool_facet(root, 4, "t") == 0
    assert facet.close_tool_facet(root) == 0
    assert calls == ["commit", "ack", "close"]
    assert len(set(loops)) == 1


@pytest.mark.parametrize("outcome", ["ok", "refused", "exception"])
def test_submission_is_not_a_commit_receipt(provider, outcome):
    plugin, root = provider
    plugin.PAL_TOOL_FACET_API = 2
    entered = threading.Event()
    release = asyncio.Event()
    done = threading.Event()
    calls = []

    async def commit():
        entered.set()
        await release.wait()
        if outcome == "exception":
            raise RuntimeError("private fixture failure")
        return outcome == "ok"

    async def handler(args, context):
        if args:
            release.set()
            return facet.FacetToolOutcome(True, "released")
        return facet.FacetToolOutcome(True, "staged", delivery=facet.FacetDeliveryHandle(
            commit=commit, acknowledge=lambda: calls.append("ack"), abort=lambda: calls.append("abort")))

    def register(add, root, policy):
        add(facet.FacetToolDescriptor("test", "test", "test", {"type": "object"}, is_parallel_safe=False), handler)

    plugin.register_native_tools = register
    assert facet.open_tool_facet(root) == 0
    token = fixture_calls.invoke_tool_facet(root, ("t", "1", "test", "test", "{}", "direct", 0, 0, 2))[11]

    def receive(code):
        calls.append(code)
        done.set()
        return True

    assert facet.start_tool_delivery(root, token, 1, receive) == 0
    assert entered.wait(3)
    assert not done.is_set()
    assert facet.start_tool_delivery(root, token, 3, receive) == 1
    assert fixture_calls.invoke_tool_facet(root, ("t", "2", "test", "test", '{"release":true}', "direct", 0, 1, 2))[3] == "released"
    assert done.wait(3)
    assert fixture_calls.settle_tool_delivery_facet(root, token, 3 if outcome == "ok" else 2) == 0
    assert calls == ([0, "ack"] if outcome == "ok" else [1, "abort"])


def test_release_keeps_registration_fenced_until_async_cleanup_finishes(provider):
    plugin, root = provider
    plugin.PAL_TOOL_FACET_API = 2
    entered = threading.Event()
    done = threading.Event()
    release = asyncio.Event()
    loops = []
    codes = []

    async def close():
        loops.append(asyncio.get_running_loop())
        entered.set()
        await release.wait()

    def register(add, root, policy):
        add(facet.FacetToolDescriptor("test", "test", "test", {"type": "object"}, is_parallel_safe=False, mode="indirect"),
            lambda *_: facet.FacetToolOutcome(True, "ok"))
        return close

    def completed(code):
        codes.append(code)
        done.set()
        return True

    plugin.register_native_tools = register
    assert facet.open_tool_facet(root) == 0
    assert json.loads(fixture_calls.stage_tool_generation(root, 1, 2, plugin.__name__, False))["ok"]
    assert facet.start_release_tool_generation(root, 1, completed) == 0
    assert entered.wait(3)
    try:
        assert not done.is_set()
        assert not json.loads(fixture_calls.stage_tool_generation(root, 2, 3, plugin.__name__, True))["ok"]
        assert facet.start_release_tool_generation(root, 1, completed) == 1
    finally:
        loops[0].call_soon_threadsafe(release.set)
    assert done.wait(3) and codes == [0]
    assert json.loads(fixture_calls.stage_tool_generation(root, 2, 4, plugin.__name__, True))["ok"]


def test_unpublished_registration_rolls_back_on_its_own_loop(provider, tmp_path, monkeypatch):
    plugin, root = provider
    plugin.PAL_TOOL_FACET_API = 2
    other = str(tmp_path / "other")
    broken = ModuleType("fixture_broken_provider")
    broken.PAL_TOOL_FACET_API = 2
    monkeypatch.setitem(sys.modules, broken.__name__, broken)
    config = tmp_path / "config/native_tool_providers.json"
    config.write_text(json.dumps({"modules": [plugin.__name__, broken.__name__]}))
    seen = []

    def register(*_):
        if facet._LOCK.locked():
            raise AssertionError("registration holds the directory lock")
        seen.append(("register", facet.open_tool_facet(root), facet.close_tool_facet(root)))
        assert facet.open_tool_facet(other) == 0

        async def cleanup():
            await asyncio.sleep(0)
            seen.append(("cleanup", facet.open_tool_facet(root), facet.close_tool_facet(root)))
            assert facet.close_tool_facet(other) == 0

        return facet.FacetToolSession(close=cleanup)

    def refuse(*_):
        raise ValueError("registration rejected")

    plugin.register_native_tools = register
    broken.register_native_tools = refuse

    async def start():
        # A host can already have a running loop when it calls the loader.
        assert facet.open_tool_facet(root) == 1

    asyncio.run(start())
    assert seen == [("register", 1, 1), ("cleanup", 1, 1)]
    assert root not in facet._SESSIONS and other not in facet._SESSIONS
    config.write_text(json.dumps({"modules": [plugin.__name__]}))
    assert facet.open_tool_facet(root) == 0
    assert facet.close_tool_facet(root) == 0
    assert seen[-2:] == [("register", 1, 1), ("cleanup", 1, 1)]
    assert other not in facet._SESSIONS


def test_ordinary_close_keeps_root_claimed_until_loop_exits(provider, monkeypatch):
    plugin, root = provider
    plugin.PAL_TOOL_FACET_API = 2
    entering_close = threading.Event()
    release_close = threading.Event()

    def register(reg, _root, _policy):
        async def noop(_args, _ctx):
            return facet.FacetToolOutcome(True, "ok")

        reg(facet.FacetToolDescriptor("ping", "fixture.ping", "ping", {}, is_parallel_safe=False), noop)

    plugin.register_native_tools = register
    assert facet.open_tool_facet(root) == 0
    reply = fixture_calls.invoke_tool_facet(root, ("turn", "call", "ping", "fixture.ping", "{}", "direct", 0, 0, 1))
    assert reply[0] is True

    session = facet._SESSIONS[facet._canonical_root(root)]
    loop = session.loop
    thread = session.loop_thread
    assert loop is not None and thread is not None
    original_close = loop.close

    def blocked_close():
        entering_close.set()
        release_close.wait(5)
        original_close()

    monkeypatch.setattr(loop, "close", blocked_close)
    monkeypatch.setattr(facet, "_JOIN_TIMEOUT_SECONDS", 0.05)
    try:
        # Close times out while loop.close() is still blocked on the old owner thread.
        assert facet.close_tool_facet(root) == 1
        assert entering_close.wait(3)
        assert thread.is_alive()
        # The root must stay claimed and refuse reopen while the old physical owner is alive.
        assert facet.open_tool_facet(root) == 1
    finally:
        release_close.set()
        thread.join(timeout=5)
    assert not thread.is_alive()
    assert facet.open_tool_facet(root) == 0
    assert facet.close_tool_facet(root) == 0
