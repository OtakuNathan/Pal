"""Real native generation CAS, fused gate admission and immutable payload compatibility."""
from __future__ import annotations

import asyncio
import gc
from concurrent.futures import ThreadPoolExecutor
from threading import Event
from types import SimpleNamespace

import pytest

from pal.execution.contracts import CapabilityCall
from pal.execution.native_dispatch import native_dispatch_factory
from pal.execution.runtime import ExecutionRuntime
from pal.execution.tool_facade import CompleteResult, EmptyToolInput, EmptyToolOutput, RejectedResult
from pal.execution.tool_semantics import DIRECT_NONE
from pal.foundation.native_lifecycle_gate import GateCode, GateMode, NativeGateError, NativeMountAdmission, native_lifecycle_gate
from pal.shared.tool_protocol import new_tool_call
from tests.capability_fixture import build_test_capability_handle, mount_test_capability
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def registry(native_module):
    if not getattr(native_module, "EXECUTION_REGISTRY_ENABLED", False):
        pytest.skip("registry-enabled native extension required")
    owner = native_lifecycle_gate(native_module, registry=True, capacity=32)
    try:
        yield owner
    finally:
        owner.close()


@pytest.fixture
def runtime(registry, native_module):
    instance = ExecutionRuntime(lifecycle_gate=registry, dispatch_factory=native_dispatch_factory(native_module))
    try:
        yield instance
    finally:
        instance.shutdown()


def options(alias="echo", path="op_test_echo"):
    return dict(alias=alias, canonical_path=path, InputModel=EmptyToolInput,
                OutputModel=EmptyToolOutput, execution=DIRECT_NONE(is_parallel_safe=False))


async def wait_for(predicate):
    async with asyncio.timeout(3):
        while not predicate():
            await asyncio.sleep(0.001)


def test_native_publication_validates_entire_candidate_before_revocation(registry):
    old, retained, new = (registry.prepare_mount() for _ in range(3))
    assert not old.live and not new.live
    registry.publish_registry(0, 1, (old, retained))
    assert old.live and retained.live and not new.live

    for base, candidate, mounts, code in [
        (0, 1, (new,), GateCode.CONFLICT),
        (1, 3, (new,), GateCode.INVALID),
        (1, 2, (new, new), GateCode.INVALID),
    ]:
        with pytest.raises(NativeGateError) as error:
            registry.publish_registry(base, candidate, mounts)
        assert error.value.code is code
        assert registry.registry_revision() == 1
        assert old.live and retained.live and not new.live

    registry.publish_registry(1, 2, (retained, new))
    assert registry.registry_revision() == 2
    assert not old.live and retained.live and new.live
    with pytest.raises(NativeGateError) as error:
        registry.publish_registry(2, 3, (old,))
    assert error.value.code is GateCode.WRONG_MOUNT
    assert registry.registry_revision() == 2 and new.live
    with pytest.raises(RuntimeError, match="revived"):
        old.live = True

    # Explicit failed-owner withdrawal may leave descriptive membership in
    # the current generation until a later rebuild; retention never revives.
    retained.live = False
    registry.publish_registry(2, 3, (retained,))
    assert registry.registry_revision() == 3
    assert not retained.live and not new.live


def test_native_private_mount_is_not_a_publishable_generation_member(registry, native_module):
    mount = registry.prepare_mount(private=True)
    assert mount.live and registry.registry_revision() == 0
    with pytest.raises(NativeGateError) as error:
        registry.publish_registry(0, 1, (mount,))
    assert error.value.code is GateCode.WRONG_PHASE
    number = mount._number
    del error, mount
    gc.collect()
    status = registry._native.admit_mount(number)
    assert status == GateCode.WITHDRAWN

    other = native_lifecycle_gate(native_module, registry=True)
    try:
        unrelated = other.prepare_mount()
        with pytest.raises(NativeGateError) as error:
            registry.publish_registry(0, 1, (unrelated,))
        assert error.value.code is GateCode.WRONG_MOUNT
        assert registry.registry_revision() == 0
    finally:
        other.close()


def test_native_registry_rollback_and_stale_handle(runtime, registry):
    old = mount_test_capability(runtime, **options(), handler=lambda _: {})
    before = runtime.registry_generation
    old_token = old.mounted_subtree.admission
    assert isinstance(old_token, NativeMountAdmission)
    assert registry.registry_revision() == before.generation_id == 1
    invalid = build_test_capability_handle(**options(path="op_test_duplicate"), handler=lambda _: {})
    with pytest.raises(ValueError):
        runtime.mount_subtree(invalid)
    assert runtime.registry_generation is before and old_token.live
    assert registry.registry_revision() == 1
    new = mount_test_capability(runtime, **options(), handler=lambda _: {})
    assert registry.registry_revision() == 2
    assert not old_token.live and new.mounted_subtree.admission.live
    assert runtime.unmount_subtree(old) == []
    assert registry.registry_revision() == 2
    runtime.unmount_subtree(new)
    assert registry.registry_revision() == 3 and not new.mounted_subtree.admission.live


def test_staged_extension_cas_cannot_overwrite_intervening_publication(runtime, registry):
    old = mount_test_capability(runtime, **options(), handler=lambda _: {})
    candidate = ExecutionRuntime(sync_executor=runtime.sync_executor)
    candidate.adopt_host_state(runtime)
    staged = build_test_capability_handle(**options(), handler=lambda _: {})
    candidate.mount_subtree(staged, retire_replaced=False)
    assert old.mounted_subtree.admission.live and not staged.mounted_subtree.admission.live
    assert registry.registry_revision() == 1
    other = mount_test_capability(runtime, **options(alias="other", path="op_test_other"), handler=lambda _: {})
    with pytest.raises(NativeGateError) as error:
        candidate.publish_staged_registry()
    assert error.value.code is GateCode.CONFLICT
    assert registry.registry_revision() == runtime.registry_generation.generation_id == 2
    assert old.mounted_subtree.admission.live and other.mounted_subtree.admission.live
    assert not staged.mounted_subtree.admission.live
    candidate.revoke_subtree_admission(staged)


def test_normal_tool_admission_does_not_issue_separate_mount_check(runtime, registry, monkeypatch):
    mount_test_capability(runtime, **options(), handler=lambda _: {})
    def no_probe(*args):
        raise AssertionError("ordinary guarded tool used an extra liveness round trip")
    monkeypatch.setattr(registry, "mount_live", no_probe)
    call = new_tool_call(name="echo", args={})
    assert isinstance(runtime.invoke_direct_tool(call), CompleteResult)
    assert isinstance(asyncio.run(runtime.invoke_direct_tool_async(call)), CompleteResult)
    assert runtime.call_registered(CapabilityCall(name="op_test_echo", args={})) == {}
    assert asyncio.run(runtime.call_registered_async(CapabilityCall(name="op_test_echo", args={}))) == {}


def test_queued_native_binding_denied_but_granted_worker_drains(runtime, registry):
    entered, finish = Event(), Event()
    invoked = []
    def old_handler(_):
        invoked.append("old")
        entered.set()
        assert finish.wait(5)
        return {}
    old = mount_test_capability(runtime, **options(), handler=old_handler)
    before = runtime.registry_generation
    call = new_tool_call(name="echo", args={})

    async def scenario():
        first = asyncio.create_task(runtime.invoke_direct_tool_async(call, generation=before))
        await wait_for(entered.is_set)
        async def writer():
            async with registry.write_async():
                pass
        fence = asyncio.create_task(writer())
        await wait_for(lambda: registry.snapshot().waiting_writers == 1)
        late = asyncio.create_task(runtime.invoke_direct_tool_async(call, generation=before))
        await wait_for(lambda: registry.snapshot().waiting_readers == 1)
        mount_test_capability(runtime, **options(), handler=lambda _: invoked.append("new") or {})
        assert not old.mounted_subtree.admission.live
        assert registry.snapshot().readers == 1 and not fence.done()
        finish.set()
        assert isinstance(await first, CompleteResult)
        await fence
        rejected = await late
        assert isinstance(rejected, RejectedResult) and rejected.error_code == "unknown_tool"
        assert isinstance(await runtime.invoke_direct_tool_async(call), CompleteResult)
        assert invoked == ["old", "new"]
    try:
        asyncio.run(asyncio.wait_for(scenario(), 7))
    finally:
        finish.set()


def test_native_binding_reentry_checks_new_mount_without_deadlocking_writer(registry):
    token = registry.prepare_mount()
    registry.publish_registry(0, 1, (token,))

    async def scenario():
        async def writer():
            async with registry.write_async():
                pass
        async with registry.binding_async(None, token) as admitted:
            assert admitted and registry.snapshot().readers == 0
        async with registry.binding_async(GateMode.SHARED, token) as admitted:
            assert admitted
            pending = asyncio.create_task(writer())
            await wait_for(lambda: registry.snapshot().waiting_writers == 1)
            async with registry.binding_async(GateMode.SHARED, token) as nested:
                assert nested and registry.snapshot().readers == 1
            token.live = False
            async with registry.binding_async(GateMode.SHARED, token) as nested:
                assert not nested and registry.snapshot().readers == 1
            assert not pending.done()
        await pending
        async with registry.binding_async(None, token) as admitted:
            assert not admitted

    asyncio.run(asyncio.wait_for(scenario(), 5))


def test_cancelled_refused_binding_retires_without_second_command(registry, monkeypatch):
    token = registry.prepare_mount()
    registry.publish_registry(0, 1, (token,))
    def no_abandon(*args):
        raise AssertionError("a terminal refusal already retired this ticket")
    monkeypatch.setattr(registry, "_abandon", no_abandon)

    async def scenario():
        async def queued():
            async with registry.binding_async(GateMode.SHARED, token):
                pytest.fail("cancelled stale binding reached its body")
        with registry.write():
            task = asyncio.create_task(queued())
            await wait_for(lambda: registry.snapshot().waiting_readers == 1)
            task.cancel("first")
            await asyncio.sleep(0)
            task.cancel("second")
            token.live = False
            assert not task.done()
        with pytest.raises(asyncio.CancelledError) as cancelled:
            await task
        assert cancelled.value.args == ("first",)
        assert registry.snapshot().readers == 0
        async with registry.binding_async(GateMode.SHARED, token) as admitted:
            assert not admitted

    asyncio.run(asyncio.wait_for(scenario(), 5))


def test_native_payload_capture_cannot_observe_commit_gap(runtime, registry, monkeypatch):
    mount_test_capability(runtime, **options(), handler=lambda _: {})
    before = runtime.registry_generation
    committed, allow_receipt, reader_started = Event(), Event(), Event()
    publish = registry.publish_registry
    def delayed_receipt(*args):
        publish(*args)
        committed.set()
        assert allow_receipt.wait(5)
    monkeypatch.setattr(registry, "publish_registry", delayed_receipt)
    def capture():
        reader_started.set()
        return runtime.registry_generation
    with ThreadPoolExecutor(max_workers=2) as executor:
        replacing = executor.submit(mount_test_capability, runtime, **options(), handler=lambda _: {})
        try:
            assert committed.wait(2)
            assert registry.registry_revision() == before.generation_id + 1
            captured = executor.submit(capture)
            assert reader_started.wait(2)
            assert not captured.done()
        finally:
            allow_receipt.set()
        replacing.result(timeout=2)
        assert captured.result(timeout=2) is runtime.registry_generation
        assert runtime.registry_generation is not before


@pytest.mark.parametrize("value", [-1, True, 2**64, "1"])
def test_portal_registry_exact_u64(registry, value):
    with pytest.raises((RuntimeError, TypeError, ValueError)):
        registry._native.admit_mount(value)
    with pytest.raises((RuntimeError, TypeError, ValueError)):
        registry._native.publish_registry((0, 1, (value,)))


def test_registry_capability_absence_is_explicit():
    with pytest.raises(RuntimeError, match="registry-enabled"):
        native_lifecycle_gate(SimpleNamespace(EXECUTION_GATE_ENABLED=1, ExecutionGate=lambda _: None), registry=True)
