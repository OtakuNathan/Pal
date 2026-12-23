from __future__ import annotations

from types import SimpleNamespace

import pytest
from pydantic import BaseModel, ConfigDict

from pal.core.tool_surface import ToolSurface
from pal.execution.frozen_surface import SurfaceCode, SurfaceContractError, native_surface_constructor
from pal.execution.runtime import ExecutionRuntime
from pal.execution.tool_facade import EmptyToolInput, EmptyToolOutput, ToolGuidance
from pal.execution.tool_semantics import DIRECT_NONE
from pal.shared.tool_protocol import new_tool_call
from tests.capability_fixture import build_test_capability_handle, mount_test_capability
from tests.test_native_live_bridge import native_module  # noqa: F401


def _kwargs(alias, *, execution=None, InputModel=EmptyToolInput, description="initial"):
    return dict(alias=alias, canonical_path="op_" + alias, InputModel=InputModel,
                OutputModel=EmptyToolOutput, handler=lambda _: {}, execution=execution,
                guidance=ToolGuidance(purpose=description, use_when="test", do_not_use_when="unrelated"))


@pytest.fixture(params=["portable", "native"])
def constructor(request):
    if request.param == "portable":
        return None
    module = request.getfixturevalue("native_module")
    if not getattr(module, "FROZEN_TOOL_SURFACE_ENABLED", False):
        pytest.skip("native frozen tool surface capability required")
    return native_surface_constructor(module)


def test_frozen_provider_surface_independent_of_live_routes(constructor):
    runtime = ExecutionRuntime()
    try:
        direct = mount_test_capability(runtime, **_kwargs("static_tool", execution=DIRECT_NONE(is_parallel_safe=False)))
        surface = ToolSurface(SimpleNamespace(execution_runtime=runtime))
        runtime.freeze_tool_surface(constructor)
        frozen = surface.build_llm_tool_contracts()
        definitions = surface.frozen_definitions()
        assert definitions is surface.frozen_definitions()
        assert tuple(tool.name for tool in definitions) == ("static_tool",)
        assert [c["function"]["name"] for c in frozen] == ["static_tool"]
        # No detached caller can change the frozen values.
        detached = surface.build_llm_tool_contracts()
        detached[0]["function"]["description"] = "bad"
        assert surface.build_llm_tool_contracts() == frozen
        indirect = mount_test_capability(runtime, **_kwargs("grown_tool"))
        assert runtime.registry_generation.record_for_alias("grown_tool") is not None
        assert surface.build_llm_tool_contracts() == frozen
        old = runtime.registry_generation
        forbidden = build_test_capability_handle(**_kwargs("late_direct", execution=DIRECT_NONE(is_parallel_safe=False)))
        with pytest.raises(SurfaceContractError) as error:
            runtime.mount_subtree(forbidden)
        assert error.value.code is SurfaceCode.NEW_DIRECT
        assert runtime.registry_generation is old and not forbidden.mounted_subtree.mounted
        # Withdrawal does not alter the exposed wire surface, but it really
        # revokes the live invocation authority.
        runtime.unmount_subtree(direct)
        assert not runtime.execute_tool(new_tool_call(name="static_tool", args={})).ok
        assert surface.build_llm_tool_contracts() == frozen
        direct = mount_test_capability(runtime, **_kwargs("static_tool", execution=DIRECT_NONE(is_parallel_safe=True), description="replacement"))
        assert runtime.execute_tool(new_tool_call(name="static_tool", args={})).ok
        assert surface.build_llm_tool_contracts() == frozen
        runtime.unmount_subtree(indirect)
        runtime.unmount_subtree(direct)
        with pytest.raises(RuntimeError, match="already frozen"):
            runtime.freeze_tool_surface(constructor)
    finally:
        runtime.shutdown()


def test_incompatible_replacement_never_retires_active_route(constructor):
    class ChangedInput(BaseModel):
        model_config = ConfigDict(strict=True, extra="forbid")
        value: str
    runtime = ExecutionRuntime()
    try:
        direct = mount_test_capability(runtime, **_kwargs("static_tool", execution=DIRECT_NONE(is_parallel_safe=False)))
        runtime.freeze_tool_surface(constructor)
        old = runtime.registry_generation
        forbidden = build_test_capability_handle(**_kwargs("static_tool", execution=DIRECT_NONE(is_parallel_safe=False), InputModel=ChangedInput), examples=({"value": "x"},))
        with pytest.raises(SurfaceContractError) as error:
            runtime.mount_subtree(forbidden)
        assert error.value.code is SurfaceCode.INCOMPATIBLE
        assert runtime.registry_generation is old
        assert direct.mounted_subtree.admission.live
        assert runtime.execute_tool(new_tool_call(name="static_tool", args={})).ok
        forbidden = build_test_capability_handle(**_kwargs("static_tool"))
        with pytest.raises(SurfaceContractError) as error:
            runtime.mount_subtree(forbidden)
        assert error.value.code is SurfaceCode.INCOMPATIBLE
        assert runtime.registry_generation is old
    finally:
        runtime.shutdown()


def test_native_surface_receipts(native_module):
    if not getattr(native_module, "FROZEN_TOOL_SURFACE_ENABLED", False):
        pytest.skip("native frozen tool surface capability required")
    surface = native_module.FrozenToolSurface((("frozen", "signature", "provider"),))
    assert surface.status() == (0, "")
    assert surface.contracts() == (0, ("provider",))
    assert surface.validate(()) == (0, "")
    assert surface.validate((("frozen", "signature", "changed description"), ("new", "indirect", ""))) == (0, "")
    assert surface.validate((("new", "signature", "provider"),)) == (2, "new")
    assert surface.validate((("frozen", "new signature", "provider"),)) == (3, "frozen")
    assert surface.validate((("frozen", "signature", ""),)) == (3, "frozen")
    assert surface.contracts() == (0, ("provider",))
    bad = native_module.FrozenToolSurface((("same", "signature", "provider"), ("same", "signature", "provider")))
    assert bad.status() == (1, "same")


def test_frozen_model_tools_preserve_budget_and_revoke_on_override(native_module):
    import json
    from dataclasses import replace
    from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.runtime import _estimate_request_tokens
    from pal.shared.tool_protocol import ToolDefinitionIR

    if not getattr(native_module, "FROZEN_MODEL_TOOLS_ENABLED", False):
        pytest.skip("native frozen model tools required")
    runtime = ExecutionRuntime()
    host = NativeModelHost(native_module)
    try:
        mount_test_capability(runtime, **_kwargs("static_tool", execution=DIRECT_NONE(is_parallel_safe=False), description="中文"))
        runtime.freeze_tool_surface(native_surface_constructor(native_module))
        frozen = runtime.frozen_tool_surface.native_tools
        user = LLMMessageIR(MessageRole.USER, (TextPartIR("hello"),), message_id="u")
        reply = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("ok"),), message_id="r")
        req = LLMRequestIR((user,), frozen.definitions, GenerationPolicyIR(128), native_tools=frozen)
        inline = replace(req, tools=tuple(list(req.tools)))
        disabled = replace(req, tools=())
        override = replace(req, tools=(ToolDefinitionIR("another", "override", {}),))
        assert replace(req).native_tools is frozen
        assert inline == req and inline.native_tools is disabled.native_tools is override.native_tools is None
        for request in (req, inline, override, disabled):
            sent = host._request("ep", request, 1000)
            if request.native_tools is not None:
                assert sent[3:] == (None, frozen.handle) and json.loads(sent[1])["tools"] == []
            else:
                assert len(sent) == 3
                assert [tool["name"] for tool in json.loads(sent[1])["tools"]] == [tool.name for tool in request.tools]
            assert host.measure_budget("ep", "scope", "", request).estimate == _estimate_request_tokens(request)
        for source in (req, inline):
            host.remember_budget("ep", "scope", "boundary", source, reply, 81)
            for followup in (req, inline, override, disabled):
                receipt = host.measure_budget("ep", "scope", "boundary", replace(followup, messages=(user, reply)))
                assert receipt.matched is (followup.tools == req.tools)
                assert receipt.baseline == (81 if receipt.matched else 0)
        conflict = (*host._budget_value("ep", "scope", "", inline), None, frozen.handle)
        code, diagnostic, *_ = host._require().measure_budget(conflict)
        assert code != 0 and "conflicting" in diagnostic
        malformed = native_module.FrozenToolSurface((("bad", "sig", '{"type":"function","function":{}}'),))
        code, diagnostic, pin = malformed.model_tools()
        assert code != 0 and diagnostic and pin is None
    finally:
        host.close()
        runtime.shutdown()


def test_terminal_host_retirement_releases_frozen_surface_for_overlay_cleanup(constructor):
    runtime = ExecutionRuntime()
    try:
        original = mount_test_capability(runtime, **_kwargs("static_tool", execution=DIRECT_NONE(is_parallel_safe=False)))
        runtime.freeze_tool_surface(constructor)
        incompatible = build_test_capability_handle(**_kwargs(
            "late_direct", execution=DIRECT_NONE(is_parallel_safe=False)))
        # Runtime changes are still rejected before process retirement.
        with pytest.raises(SurfaceContractError):
            runtime.mount_subtree(incompatible)
        runtime.retire_tool_surface_for_shutdown()
        assert runtime.frozen_tool_surface is None
        runtime.unmount_subtree(original)
        runtime.mount_subtree(incompatible)
        runtime.unmount_subtree(incompatible)
    finally:
        runtime.shutdown()
