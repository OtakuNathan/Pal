"""Asynchronous submission and physical callback lifetime on a real facet loop."""
import asyncio
import json
import sys
import threading
from types import ModuleType

import pytest

from pal.execution import native_tool_facet as facet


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
        add(facet.FacetToolDescriptor("test", "test", "test", {"type": "object"}), handler)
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
        return facet.start_admitted_tool_generation(root, generation, (request, lambda *_: "none"), receive)

    assert submit(1, 999) == 1
    assert submit(1) == 0
    assert started.wait(3)
    assert not replies
    assert submit(2) == 0
    assert complete.wait(3)
    assert [reply[3] for reply in replies] == ["second", "first"]
    token = replies[-1][11]
    assert token
    assert facet.settle_tool_delivery_facet(root, token, 1) == 0
    assert facet.settle_tool_delivery_facet(root, token, 3) == 0
    assert facet.settle_tool_delivery_facet(root, token, 3) == 1
    assert facet.lifecycle_tool_facet(root, 4, "t") == 0
    assert facet.close_tool_facet(root) == 0
    assert calls == ["commit", "ack", "close"]
    assert len(set(loops)) == 1
