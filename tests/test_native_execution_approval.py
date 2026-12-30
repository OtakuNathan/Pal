from tests import native_facet_calls as fixture_calls
import asyncio
import time
import os
from pathlib import Path

import pytest

from pal.execution import native_approval as consent


@pytest.fixture
def approval_image(monkeypatch):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if prefix:
        monkeypatch.setattr(consent, "installed_executable", lambda: Path(prefix) / "bin/pal-native")
    clear_factory = consent.installed_permit.cache_clear
    clear_factory()
    try:
        yield prefix
    finally:
        clear_factory()


def test_installed_permit_binds_operation_and_retires_once(approval_image):
    if not approval_image:
        pytest.skip("requires PAL_NATIVE_RELEASE_TEST_PREFIX with the candidate approval image")
    factory = consent.installed_permit()
    now = time.time()
    ids = set()
    for decision in range(5):
        permit = factory("op")
        assert permit.issue("确认", now + 600) == 0
        assert permit.issue("duplicate", now + 1) == 1
        identity = permit.identity()
        assert len(bytes.fromhex(identity)) == 16 and identity not in ids
        ids.add(identity)
        assert 300 < permit.remaining() <= 600
        assert permit.expires_at() == now + 600
        assert permit.settle(identity, "op", "确认", decision) == decision
        assert permit.settle(identity, "op", "确认", 1) == 0
    permit = factory("open")
    assert permit.issue_open("wait") == 0
    assert permit.remaining() == float("inf")
    assert permit.settle(permit.identity(), "open", "wait", 1) == 1
    assert permit.settle(permit.identity(), "open", "wait", 1) == 0
    for operation, prompt, change_id in [("other", "abc", False), ("op", "def", False),
                                          ("opa", "bc", False), ("op", "abc", True)]:
        permit = factory("op")
        assert permit.issue("abc", now + 10) == 0
        identity = permit.identity()
        assert permit.settle("wrong" if change_id else identity, operation, prompt, 1) == 4
        assert permit.settle(identity, "op", "abc", 1) == 0
    for prompt, deadline in [(" ", now + 10), ("abc", float("inf")), ("abc", float("nan"))]:
        permit = factory("op")
        assert permit.issue(prompt, deadline) == 2 and permit.retired()
        assert permit.issue("retry", now + 10) == 1
        assert permit.remaining() < 0 and not permit.identity()
        assert permit.settle("", "op", prompt, 1) == 0
    permit = factory("op")
    assert permit.issue("abc", 0.0) == 3 and permit.retired()
    permit = factory("op")
    assert permit.issue("abc", time.time() + .05) == 0
    identity = permit.identity()
    time.sleep(.06)
    assert permit.settle(identity, "op", "abc", 1) == 3


@pytest.mark.parametrize("case", ["replaced", "withdrawn", "cancelled", "timeout", "invalid"])
def test_stale_presentation_cannot_grant(tmp_path, monkeypatch, case, approval_image):
    class Permit:
        def __init__(self, operation):
            self.deadline = None
            self.closed = False
        def issue(self, prompt, deadline):
            if self.deadline or self.closed:
                return 1
            self.deadline = deadline
            return 0
        def close(self):
            self.closed = True
            return 1
        def retired(self):
            return self.closed
        def remaining(self):
            return self.deadline - time.time()
        def expires_at(self):
            return self.deadline
        def identity(self):
            return "id"
        def settle(self, identity, operation, prompt, value):
            if self.closed:
                return 0
            self.closed = True
            return value
    if not approval_image:
        monkeypatch.setattr(consent, "installed_permit", lambda: Permit)

    async def exercise():
        valid = True
        async def present(card):
            nonlocal valid, detach
            if case == "replaced":
                detach()
                detach = consent.attach_presenter(tmp_path, "ep", "kind", present)
            elif case == "withdrawn":
                valid = False
            elif case == "cancelled":
                invocation.close()
            elif case == "timeout":
                await asyncio.sleep(1)
            else:
                return True
            return consent.Decision.APPROVED

        detach = consent.attach_presenter(tmp_path, "ep", "kind", present)
        try:
            route = ("ep", "kind", "reply", "scope")
            root = str(tmp_path.resolve())
            invocation = consent.Invocation(root, route, consent.pin(root, route), lambda: valid, ("call",))
            prompt = consent.Prompt("fixture", time.time() + (.02 if case == "timeout" else 10))
            expected = {"invalid": consent.Decision.UNAVAILABLE, "timeout": consent.Decision.EXPIRED}
            assert await invocation.request(prompt) is expected.get(case, consent.Decision.CANCELLED)
            assert await invocation.request(prompt) is consent.Decision.CANCELLED
        finally:
            detach()
    asyncio.run(exercise())


@pytest.mark.parametrize("allowed", [True, False])
def test_missing_presenter_and_prior_policy_both_fail_closed(tmp_path, monkeypatch, allowed):
    import json
    import sys
    from types import ModuleType
    from pal.execution import native_tool_facet as facet

    attempts = []
    module = ModuleType("consent_test")
    def register_native_tools(register, root, set_approval_policy):
        register(facet.FacetToolDescriptor("guarded", "guarded", "test", {"type": "object"},
                                           is_parallel_safe=False, requires_approval=True, consent="required"),
                 lambda *_: attempts.append("handler"))
        set_approval_policy(lambda *_: allowed)

    module.PAL_TOOL_FACET_API = 3
    module.register_native_tools = register_native_tools
    monkeypatch.setitem(sys.modules, module.__name__, module)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [module.__name__]}))
    root = str(tmp_path)
    assert facet.open_tool_facet(root) == 0
    try:
        assert facet.lifecycle_tool_facet(root, 1, "turn", "local", "socket", "{}", "actor",
                                          (("null", "null", "{}", ""),)) == 0
        reply = fixture_calls.invoke_tool_facet(root, ("turn", "id", "guarded", "guarded", "{}", "direct", 0, 0, 1))
        assert reply == (("approval_unavailable", "python.plugin", "") if allowed
                         else ("policy_denied", "python.plugin", "guarded"))
        assert not attempts
    finally:
        facet.close_tool_facet(root)


def test_invocation_retirement_before_and_during_presentation(approval_image):
    if not approval_image:
        pytest.skip("requires the installed approval image")
    factory = consent.installed_permit()
    for started in (False, True):
        permit = factory("op")
        assert not permit.retired()
        if started:
            assert permit.issue("card", time.time() + 30) == 0
        identity = permit.identity()
        assert permit.close() and permit.close()
        assert permit.retired() and not permit.identity()
        assert permit.issue("late", time.time() + 30) == 1
        assert permit.settle(identity, "op", "card", 1) == 0


def test_duplicate_request_cannot_consume_pending_card(approval_image, tmp_path):
    if not approval_image:
        pytest.skip("requires the installed approval image")

    async def exercise():
        shown, release = asyncio.Event(), asyncio.Event()
        cards = []

        async def present(card):
            cards.append(card)
            shown.set()
            await release.wait()
            return consent.Decision.APPROVED

        detach = consent.attach_presenter(tmp_path, "origin", "kind", present)
        try:
            route = ("origin", "kind", "reply", "scope")
            root = str(tmp_path.resolve())
            invocation = consent.Invocation(root, route, consent.pin(root, route), lambda: True, ("call",))
            prompt = consent.Prompt("first", time.time() + 10)
            first = asyncio.create_task(invocation.request(prompt))
            await asyncio.wait_for(shown.wait(), 2)
            assert await invocation.request(consent.Prompt("second", time.time() + 10)) is consent.Decision.CANCELLED
            release.set()
            assert await first is consent.Decision.APPROVED
            assert await invocation.request(prompt) is consent.Decision.CANCELLED
            assert [card.text for card in cards] == ["first"]
        finally:
            detach()

    asyncio.run(exercise())


@pytest.mark.parametrize("open_wait", [True, False])
def test_worker_withdrawal_cancels_only_on_owner_loop(tmp_path, approval_image, open_wait):
    if not approval_image:
        pytest.skip("requires the installed approval image")

    async def exercise():
        shown, cancelled = asyncio.Event(), asyncio.Event()

        async def present(card):
            shown.set()
            try:
                await asyncio.Future()
            finally:
                cancelled.set()

        detach = consent.attach_presenter(tmp_path, "origin", "kind", present)
        try:
            route = ("origin", "kind", "reply", "scope")
            root = str(tmp_path.resolve())
            invocation = consent.Invocation(root, route, consent.pin(root, route), lambda: True, ("call",))
            prompt = consent.Prompt("first", None if open_wait else time.time() + 10)
            assert await asyncio.to_thread(lambda: asyncio.run(invocation.request(prompt))) is consent.Decision.CANCELLED
            first = asyncio.create_task(invocation.request(prompt))
            await asyncio.wait_for(shown.wait(), 2)
            await asyncio.to_thread(invocation.close)
            assert await asyncio.wait_for(first, 2) is consent.Decision.CANCELLED
            await asyncio.wait_for(cancelled.wait(), 2)
            assert invocation.permit.retired()
            assert await invocation.request(prompt) is consent.Decision.CANCELLED
        finally:
            detach()

    asyncio.run(exercise(), debug=True)


def test_approval_image_rejects_invalid_calls_without_losing_receiver(approval_image):
    if not approval_image:
        pytest.skip("requires PAL_NATIVE_RELEASE_TEST_PREFIX with the candidate approval image")
    factory = consent.installed_permit()
    assert factory.__module__ == "_pal_execution_approval"
    with pytest.raises(TypeError):
        factory(operation="op")
    with pytest.raises(TypeError):
        factory("op", "extra")

    class Permit(factory):
        pass

    permit = Permit.__new__(Permit)
    with pytest.raises(RuntimeError, match="no proxy receiver"):
        permit.identity()
    with pytest.raises(TypeError):
        permit.__init__(None)
    permit.__init__("op")
    with pytest.raises(RuntimeError, match="already initialized"):
        permit.__init__("different")
    with pytest.raises(TypeError):
        permit.issue("text", 123)
    with pytest.raises(TypeError):
        permit.issue_open("text", 1)
    assert permit.issue_open("text") == 0
    identity = permit.identity()
    with pytest.raises(TypeError):
        permit.settle(identity, "op", "text", -1)
    assert permit.identity() == identity
    assert permit.settle(identity, "op", "text", 1) == 1
