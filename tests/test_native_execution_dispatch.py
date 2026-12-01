"""Native immutable routing receipts and actual Execution admission boundaries."""
from __future__ import annotations

from types import SimpleNamespace
import threading

import pytest

from pal.execution.dispatch import DispatchCode
from pal.execution.native_dispatch import NativeDispatch, native_dispatch_factory
from pal.execution.runtime import ExecutionRuntime
from pal.execution.tool_facade import CompleteResult, InvocationMode, RejectedResult
from pal.shared.tool_protocol import new_tool_call
from tests.capability_fixture import build_test_capability_handle, mount_test_capability
from tests.test_immutable_tool_facade import _echo_kwargs
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def factory(native_module):
    if not getattr(native_module, "EXECUTION_ROUTES_ENABLED", False):
        pytest.skip("dispatch-enabled native extension required")
    return native_dispatch_factory(native_module)


def manifest():
    return (
        42,
        (("direct", "op_direct", 1, True, 1), ("hidden", "op_target", 2, False, 2),
         ("exposed", "op_target", 2, True, 3)),
        (("op_direct", "__singleton__", 1), ("op_target", "z", 2), ("op_target", "a", 3)),
    )


def test_native_routes_typed_manifest_and_lookups(native_module, factory):
    routes = native_module.ExecutionRoutes(manifest())
    assert routes.build_receipt() == (0, "", 42)
    assert routes.resolve("direct", 1) == (0, "", 1, 1)
    assert routes.resolve("hidden", 1) == (DispatchCode.WRONG_MODE, "wrong invocation mode", 2, 2)
    assert routes.resolve("unknown", 0)[0] == DispatchCode.UNKNOWN_ALIAS
    assert routes.resolve("direct", 9)[0] == DispatchCode.INVALID_MODE
    assert routes.model_mode("exposed") == (0, "", 0, 2)
    assert routes.model_mode(" exposed ") == (0, "", 0, 1)
    assert routes.model_mode("hidden") == (0, "", 0, 1)
    assert routes.select_model("exposed", "exposed") == (0, "", 3, 2, 2)
    assert routes.select_model(" exposed ", "exposed") == (DispatchCode.WRONG_MODE, "wrong invocation mode", 3, 2, 1)
    assert routes.select_model("hidden", "hidden") == (DispatchCode.WRONG_MODE, "wrong invocation mode", 2, 2, 1)
    assert routes.binding("op_target", "a") == (0, "", 3)
    assert routes.binding("op_target", "missing")[0] == DispatchCode.UNKNOWN_BINDING
    assert routes.targets("op_target") == (0, "", ("a", "z"))
    assert routes.targets("op_direct") == (0, "", ())
    assert routes.canonical("hidden") == (0, "", "op_target")
    assert routes.canonical("op_target")[0] == DispatchCode.UNKNOWN_ALIAS
    observed = []
    thread = threading.Thread(target=lambda: observed.append(routes.resolve("direct", 1)))
    thread.start()
    thread.join(2)
    assert observed == [(0, "", 1, 1)]


@pytest.mark.parametrize("generation", [-1, True, 2**64, "42"])
def test_portal_manifest_rejects_non_exact_counter(native_module, factory, generation):
    _, aliases, bindings = manifest()
    with pytest.raises((TypeError, RuntimeError, ValueError)):
        native_module.ExecutionRoutes((generation, aliases, bindings))


def test_manifest_failure_is_explicit_no_partial_table(native_module, factory):
    gen, aliases, bindings = manifest()
    invalid = native_module.ExecutionRoutes((gen, aliases, bindings[:-1] + (("op_target", "z", 3),)))
    assert invalid.build_receipt()[0] == DispatchCode.DUPLICATE
    assert invalid.resolve("direct", 1)[0] == DispatchCode.DUPLICATE
    assert invalid.binding("op_direct", "__singleton__")[0] == DispatchCode.DUPLICATE


def test_native_runtime_keeps_old_generation_but_does_not_revive_withdrawal(factory):
    calls = []
    runtime = ExecutionRuntime(dispatch_factory=factory)
    try:
        handle = mount_test_capability(runtime, **_echo_kwargs(
            mode=InvocationMode.DIRECT, handler=lambda value: calls.append(value.value) or {"echo": value.value},
        ))
        generation = runtime.registry_generation
        assert isinstance(generation.dispatch, NativeDispatch)
        request = new_tool_call(name="echo", args={"value": "hello"})
        assert isinstance(runtime.invoke_direct_tool(request), CompleteResult)
        assert calls == ["hello"]
        runtime.unmount_subtree(handle)
        assert isinstance(runtime.registry_generation.dispatch, NativeDispatch)
        assert runtime.registry_generation.record_for_alias("echo") is None
        assert generation.record_for_alias("echo") is not None
        late = runtime.invoke_direct_tool(request, generation=generation)
        assert isinstance(late, RejectedResult) and late.error_code == "unknown_tool"
        assert calls == ["hello"]
    finally:
        runtime.shutdown()


def test_native_compilation_failure_leaves_current_generation(factory):
    runtime = ExecutionRuntime(dispatch_factory=factory)
    try:
        mount_test_capability(runtime, **_echo_kwargs(mode=InvocationMode.DIRECT))
        before = runtime.registry_generation
        duplicate = build_test_capability_handle(**_echo_kwargs(
            canonical_path="op_test_other", mode=InvocationMode.DIRECT), module_id="other")
        with pytest.raises(ValueError, match="alias conflict"):
            runtime.mount_subtree(duplicate)
        assert runtime.registry_generation is before
        assert isinstance(runtime.registry_generation.dispatch, NativeDispatch)
    finally:
        runtime.shutdown()


def test_missing_dispatch_capability_is_explicit():
    with pytest.raises(RuntimeError, match="dispatch-enabled"):
        native_dispatch_factory(SimpleNamespace())


def test_rejected_native_candidate_does_not_retire_current_owner(factory):
    from pal.execution.dispatch import DispatchError

    class Compiler:
        reject = False

        def __call__(self, *args):
            if self.reject:
                raise DispatchError("compile", DispatchCode.INVALID_MANIFEST, "test candidate rejected")
            return factory(*args)

    compiler = Compiler()
    runtime = ExecutionRuntime(dispatch_factory=compiler)
    try:
        mount_test_capability(runtime, **_echo_kwargs(mode=InvocationMode.DIRECT))
        before = runtime.registry_generation
        candidate = build_test_capability_handle(**_echo_kwargs(
            alias="other", canonical_path="op_test_other", mode=InvocationMode.DIRECT))
        compiler.reject = True
        with pytest.raises(DispatchError):
            runtime.mount_subtree(candidate)
        assert runtime.registry_generation is before
        assert before.record_for_alias("echo").binding.admission.live
        assert not candidate.mounted_subtree.mounted
    finally:
        runtime.shutdown()


def test_model_selection_preserves_native_function_visibility(factory):
    runtime = ExecutionRuntime(dispatch_factory=factory)
    try:
        mount_test_capability(runtime, **_echo_kwargs(
            alias="hidden", canonical_path="op_test_hidden"), module_id="hidden_owner")
        mount_test_capability(runtime, **_echo_kwargs(
            alias="exposed", canonical_path="op_test_exposed"), module_id="exposed_owner",
            metadata={"native_function": True})
        request = new_tool_call(name="exposed", args={"value": "hello"})
        assert isinstance(runtime.invoke_model_tool(request), CompleteResult)
        for name in ("hidden", " exposed "):
            rejected = runtime.invoke_model_tool(new_tool_call(name=name, args={"value": "hello"}))
            assert isinstance(rejected, RejectedResult)
            assert rejected.error_code == "wrong_invocation_mode"
            assert rejected.details["correct_invocation_mode"] == "indirect"
        assert isinstance(runtime.invoke_indirect_tool(
            new_tool_call(name="hidden", args={"value": "hello"})), CompleteResult)
    finally:
        runtime.shutdown()
