"""Native administrative module lifecycle, independent legacy parity."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import random
from types import SimpleNamespace

import pytest

from pal.core.lifecycle_owner import ModuleLifecycleOwnerRegistry, ModuleLifecycleOwnerResult
from tests.legacy_host.module_lifecycle import ModuleLifecycle
from pal.core.module_registry import ModuleHandle, ModuleRegistry
from tests.legacy_host.native_module_lifecycle import Action, NativeLifecycleDirectory, NativeModuleLifecycle
from pal.shared import RuntimeStatus
from tests.test_native_live_bridge import native_module  # noqa: F401


class Owner:
    def __init__(self, owner_id, members):
        self.owner_id = owner_id
        self.members = set(members)
        self.status = RuntimeStatus.OK
        self.reject_membership = False
        self.calls = []

    def owns_module(self, module_id):
        self.calls.append(("owns", module_id))
        if self.reject_membership:
            raise ValueError("fixture membership refused")
        return module_id in self.members

    def detach_module(self, module_id):
        self.calls.append(("detach", module_id))
        return ModuleLifecycleOwnerResult(self.status, module_id, self.owner_id)

    def attach_module(self, module_id):
        self.calls.append(("attach", module_id))
        return ModuleLifecycleOwnerResult(self.status, module_id, self.owner_id)


class ReloadOwner(Owner):
    def reload_module(self, module_id):
        self.calls.append(("reload", module_id))
        return ModuleLifecycleOwnerResult(self.status, module_id, self.owner_id)


@pytest.mark.parametrize("seed", range(5))
def test_native_lifecycle_directory_and_maintenance_legacy_parity(native_module, seed):
    rng = random.Random(seed)
    legacy = ModuleLifecycleOwnerRegistry()
    native = NativeLifecycleDirectory(native_module)
    state = SimpleNamespace(detached_modules=set())
    contexts = [SimpleNamespace(lifecycle_owner_registry=value, module_registry=ModuleRegistry())
                for value in (legacy, native)]
    facades = ModuleLifecycle(contexts[0], state), NativeModuleLifecycle(contexts[1], native)
    owners = [
        [Owner("first", {"a"}), ReloadOwner("second", {"b", "c"}), Owner("first", {"c"})]
        for _ in range(2)
    ]
    for context in contexts:
        for name in ("a", "b", "c"):
            context.module_registry.register(ModuleHandle(name, "fixture"))
    for directory, values in zip((legacy, native), owners):
        directory.register_owner(values[0])
        directory.register_owner(values[1])

    def run(directory, facade, values, module, operation, index, status, reject):
        for value in values:
            value.status = status
            value.reject_membership = reject
        if operation == 0:
            directory.register_owner(values[index])
        elif operation == 1:
            directory.bind_module(module, ("first", "second", "absent")[index])
        elif operation == 2:
            resolved = directory.resolve(module)
            return resolved.owner_id if resolved else None
        else:
            try:
                return facade.detach_module(module) if operation == 3 else facade.reattach_module(module)
            except KeyError as error:
                return type(error), str(error)
        return None

    for _ in range(200):
        module = rng.choice(("a", "b", "c", "absent"))
        operation, index = rng.randrange(5), rng.randrange(3)
        status = rng.choice((RuntimeStatus.OK, RuntimeStatus.ERROR, RuntimeStatus.FORBIDDEN))
        reject = rng.random() < .15
        expected = run(legacy, facades[0], owners[0], module, operation, index, status, reject)
        actual = run(native, facades[1], owners[1], module, operation, index, status, reject)
        assert actual == expected
        assert set(native.detached_modules()) == state.detached_modules
        assert list(native.owners) == list(legacy.owners)
        assert native.module_owners == legacy.module_owners
        assert [value.calls for value in owners[0]] == [value.calls for value in owners[1]]


def test_native_lifecycle_captured_generation_and_no_lock_across_callback(native_module):
    directory = NativeLifecycleDirectory(native_module)
    replacement = Owner("owner", {"module"})

    class ReplacingOwner(Owner):
        def detach_module(self, module_id):
            with ThreadPoolExecutor(max_workers=1) as pool:
                # Existing callbacks may coordinate with a different
                # lifecycle worker. It must be able to publish a new binding.
                pool.submit(directory.register_owner, replacement).result(timeout=2)
                assert directory.resolve(module_id) is replacement
                with pytest.raises(RuntimeError, match="busy"):
                    pool.submit(directory.perform, module_id, Action.DETACH).result(timeout=2)
            return super().detach_module(module_id)

    first = ReplacingOwner("owner", {"module"})
    directory.register_owner(first)
    directory.bind_module("module", "owner")
    assert directory.perform("module", Action.DETACH) == RuntimeStatus.OK
    assert directory.detached_modules() == ("module",)
    assert directory.resolve("module") is replacement and len(directory._payloads) == 1
    assert directory.perform("module", Action.REATTACH) == RuntimeStatus.OK
    assert not directory.detached_modules()
    assert replacement.calls == [("attach", "module")]


def test_native_lifecycle_foreign_receipt_and_callback_failure(native_module):
    directory = NativeLifecycleDirectory(native_module)

    class Failed(Owner):
        mode = "foreign"

        def detach_module(self, module_id):
            if self.mode == "foreign":
                return ModuleLifecycleOwnerResult(RuntimeStatus.OK, "other", self.owner_id)
            if self.mode == "raise":
                raise OSError("fixture callback refused")
            return super().detach_module(module_id)

    owner = Failed("owner", {"module"})
    directory.register_owner(owner, owner_id="alias")
    directory.bind_module("module", "alias")
    with pytest.raises(RuntimeError, match="foreign receipt"):
        directory.perform("module", Action.DETACH)
    assert not directory.detached_modules()
    owner.mode = "raise"
    with pytest.raises(OSError, match="callback refused"):
        directory.perform("module", Action.DETACH)
    assert not directory.detached_modules()
    owner.mode = "normal"
    assert directory.perform("module", Action.DETACH) == RuntimeStatus.OK
    assert directory.detached_modules() == ("module",)


def test_native_lifecycle_missing_conversion_receipt_is_honest(native_module):
    owner = native_module.ModuleLifecycleDirectory(1)

    class MissingReceipt:
        def settle(self, value):
            assert owner.settle(value) == 0
            raise RuntimeError("lifecycle settlement converter refused")

        def __getattr__(self, name):
            return getattr(owner, name)

    binding = MissingReceipt()
    directory = NativeLifecycleDirectory(SimpleNamespace(
        MODULE_LIFECYCLE_DIRECTORY_ENABLED=1, ModuleLifecycleDirectory=lambda version: binding))
    callback = Owner("owner", {"module"})
    directory.register_owner(callback)
    directory.bind_module("module", "owner")
    with pytest.raises(RuntimeError, match="converter refused"):
        directory.perform("module", Action.DETACH)
    assert directory.detached_modules() == ("module",)
    assert callback.calls == [("detach", "module")]


def test_native_lifecycle_actual_root_composition(native_module, tmp_path, monkeypatch):
    import asyncio
    from tests.legacy_host.service import compose_runtime
    from tests.legacy_host.native_profile import _PILOTS
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)

    async def run():
        wizard = WizardService()
        root = wizard.provision_stub_runtime(tmp_path / "runtime")
        handle = compose_runtime(wizard=wizard, registration=root.registration,
                                 database=root.database, native_core=True)
        try:
            core, context = handle.core, handle.core.context
            directory = context.lifecycle_owner_registry
            assert isinstance(directory, NativeLifecycleDirectory)
            assert isinstance(core.module_lifecycle, NativeModuleLifecycle)
            module_id = "fixture-passive-lifecycle"
            current = ModuleHandle(module_id, "detachable", detachable=True)
            context.register_module(current, publish_control=False)

            class PassiveOwner(Owner):
                def detach_module(self, module_id):
                    assert context.unregister_module(context.module_registry.require(module_id))
                    return super().detach_module(module_id)

                def attach_module(self, module_id):
                    context.register_module(ModuleHandle(module_id, "detachable", detachable=True), publish_control=False)
                    return super().attach_module(module_id)

            owner = PassiveOwner("fixture-owner", {module_id})
            directory.register_owner(owner)
            directory.bind_module(module_id, owner.owner_id)
            assert core.detach_module(module_id) == RuntimeStatus.OK
            assert context.module_registry.get(module_id) is None
            assert core.state.detached_modules == (module_id,)
            assert core.reattach_module(module_id) == RuntimeStatus.OK
            replacement = context.module_registry.require(module_id)
            assert replacement is not current and not core.state.detached_modules
            assert context.unregister_module(replacement)
        finally:
            await handle.stop_async()

    asyncio.run(run())


def test_native_lifecycle_normalization_is_checked_at_owner(native_module):
    directory = NativeLifecycleDirectory(native_module)
    callback = Owner("owner", {"module"})
    directory.register_owner(callback)
    directory.bind_module("module", "owner")
    assert directory._owner.begin((0, "different", "module"))[0] == 1
    original = " module\u3000"
    assert directory.resolve(original) is callback
    assert directory.perform(original, Action.DETACH) == RuntimeStatus.OK
    assert directory.detached_modules() == (original,)
    assert callback.calls == [("detach", original)]


def test_native_host_refuses_legacy_lifecycle_directory():
    from tests.legacy_host.native_host import NativeCoreHost
    from pal.core.runtime_config import RuntimeConfig

    context = SimpleNamespace(lifecycle_owner_registry=ModuleLifecycleOwnerRegistry())
    with pytest.raises(RuntimeError, match="requires a native module lifecycle directory"):
        NativeCoreHost(context, RuntimeConfig.defaults())
