from tests import native_facet_calls as fixture_calls
import asyncio
import time

import pytest

from pal.execution import native_approval as consent


def test_installed_permit_binds_operation_and_retires_once():
    try:
        factory = consent.installed_permit()
    except ImportError:
        pytest.skip("requires installed resident approval image")
    identity, digest = "1"*32, "2"*64
    for decision in range(5):
        permit = factory(identity, digest, 5000)
        assert permit.settle(identity, digest, decision) == decision
        assert permit.settle(identity, digest, 1) == 0
    for wrong in [(identity, "3"*64), ("4"*32, digest)]:
        permit = factory(identity, digest, 5000)
        assert permit.settle(*wrong, 1) == 4
        assert permit.settle(identity, digest, 1) == 0
    permit = factory(identity, digest, 1)
    time.sleep(.01)
    assert permit.settle(identity, digest, 1) == 3


@pytest.mark.parametrize("case", ["replaced", "withdrawn", "cancelled", "timeout", "invalid"])
def test_stale_presentation_cannot_grant(tmp_path, monkeypatch, case):
    class Permit:
        def settle(self, identity, digest, value):
            return value
    monkeypatch.setattr(consent, "installed_permit", lambda: lambda *args: Permit())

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
