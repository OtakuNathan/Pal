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
        permit = factory("op", "确认", now + 600)
        identity = permit.identity()
        assert len(bytes.fromhex(identity)) == 16 and identity not in ids
        ids.add(identity)
        assert 0 < permit.remaining() <= 300
        assert now + 300 <= permit.expires_at() <= time.time() + 300
        assert permit.settle(identity, "op", "确认", decision) == decision
        assert permit.settle(identity, "op", "确认", 1) == 0
    for operation, prompt, change_id in [("other", "abc", False), ("op", "def", False),
                                          ("opa", "bc", False), ("op", "abc", True)]:
        permit = factory("op", "abc", now + 10)
        identity = permit.identity()
        assert permit.settle("wrong" if change_id else identity, operation, prompt, 1) == 4
        assert permit.settle(identity, "op", "abc", 1) == 0
    for prompt, deadline in [(" ", now + 10), ("abc", float("inf")), ("abc", float("nan"))]:
        permit = factory("op", prompt, deadline)
        assert permit.remaining() < 0 and not permit.identity()
        assert permit.settle("", "op", prompt, 1) == 0
    assert factory("op", "abc", 0.0).remaining() == 0
    permit = factory("op", "abc", time.time() + .05)
    identity = permit.identity()
    time.sleep(.06)
    assert permit.settle(identity, "op", "abc", 1) == 3


@pytest.mark.parametrize("case", ["replaced", "withdrawn", "cancelled", "timeout", "invalid"])
def test_stale_presentation_cannot_grant(tmp_path, monkeypatch, case, approval_image):
    class Permit:
        def __init__(self, operation, prompt, deadline):
            self.deadline = deadline
        def remaining(self):
            return self.deadline - time.time()
        def expires_at(self):
            return self.deadline
        def identity(self):
            return "id"
        def settle(self, identity, operation, prompt, value):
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
                                           requires_approval=True, consent="required"),
                 lambda *_: attempts.append("handler"))
        set_approval_policy(lambda *_: allowed)

    module.PAL_TOOL_FACET_API = 2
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
        assert reply[-1] == ("rejected", "not_started", "do_not_retry")
        assert json.loads(reply[3])["error"]["code"] == ("approval_unavailable" if allowed else "approval_denied")
        assert not attempts
    finally:
        facet.close_tool_facet(root)
