"""Native administrative projection owner through the actual Portal boundary."""
from __future__ import annotations

import random
from types import SimpleNamespace

import pytest

from pal.core.module_publication import ModulePublications
from pal.core.module_registry import ModuleHandle
from tests.legacy_host.native_module_publication import NativeModulePublications
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_module_publication_cleanup import Projection


def test_native_projection_exact_batch_receipt(native_module):
    owner = native_module.ModulePublication(1)
    assert owner.begin((2, "observer", 11, 12)) == (0, 0, 0, ())
    code, kind, ticket, steps = owner.begin((0, "module", 21, 22))
    assert code == 0 and kind == 2 and len(steps) == 1
    identity, _, effects = steps[0]
    assert effects == ((0, 12, 21),)
    assert owner.read()[1] == ()
    assert owner.begin((0, "other", 31, 32))[0] == 2
    assert owner.settle((ticket + 1, ((identity, 1, False),)))[0] == 3
    assert owner.settle((ticket, ((identity, 0, False),)))[0] == 3
    assert owner.read()[1] == ()
    assert owner.settle((ticket, ((identity, 1, False),))) == (0, 0, 0, ())
    assert owner.read()[1] == (("module", 21, 22),)


@pytest.mark.parametrize("seed", range(5))
def test_native_publication_legacy_differential(native_module, seed):
    rng = random.Random(seed)
    registries = (ModulePublications(), NativeModulePublications(native_module))
    subject_names = ("a", "b", "c")
    observer_names = ("one", "two")
    fixtures = []
    for registry in registries:
        handles = [ModuleHandle(name, "fixture") for name in subject_names for _ in range(2)]
        owners = [ModuleHandle(name, "fixture") for name in observer_names for _ in range(2)]
        callbacks = [Projection() for _ in owners]
        fixtures.append((handles, owners, callbacks))

    def outcome(registry, index, operation, fail_publish, fail_withdraw, fixtures):
        handles, owners, callbacks = fixtures
        for callback in callbacks:
            callback.reject_publish = lambda value: fail_publish and value is handles[0]
            callback.reject_withdraw = lambda value: fail_withdraw and value is handles[0]
        try:
            if operation == 0:
                registry.publish(handles[index % len(handles)])
            elif operation == 1:
                registry.withdraw(handles[index % len(handles)])
            elif operation == 2:
                registry.subscribe(owners[index % len(owners)], callbacks[index % len(callbacks)])
            else:
                registry.unsubscribe(owners[index % len(owners)])
        except BaseException as error:
            return type(error), str(error)
        return None

    def observable(registry, fixtures):
        handles, owners, callbacks = fixtures
        identity = {id(value): index for index, value in enumerate(handles)}
        observers = {id(value): index for index, value in enumerate(owners)}
        return (
            tuple((name, identity[id(value)]) for name, value in registry.handles.items()),
            tuple((name, observers[id(pair[0])]) for name, pair in registry.observers.items()),
            tuple(tuple((name, identity[id(value)]) for name, value in callback.visible.items()) for callback in callbacks),
            tuple(tuple((kind, identity[id(value)]) for kind, value in callback.calls) for callback in callbacks),
        )

    for _ in range(100):
        index, operation = rng.randrange(12), rng.randrange(4)
        fail_publish, fail_withdraw = rng.random() < .3, rng.random() < .3
        first, second = (outcome(registry, index, operation, fail_publish, fail_withdraw, fixture)
                         for registry, fixture in zip(registries, fixtures))
        assert first == second
        assert observable(registries[0], fixtures[0]) == observable(registries[1], fixtures[1])
        native_view = registries[1]._owner.read()
        assert list(native_view[3]) == list(registries[0]._pending_publications)
        assert list(native_view[4]) == list(registries[0]._pending_subscriptions)


def test_native_reentrant_mutation_refused_without_losing_outer_plan(native_module):
    registry = NativeModulePublications(native_module)
    outer, nested = ModuleHandle("outer", "fixture"), ModuleHandle("nested", "fixture")

    class Observer(Projection):
        def published(self, handle):
            if handle is outer:
                assert registry.handles == {}
                with pytest.raises(RuntimeError, match="busy"):
                    registry.publish(nested)
            super().published(handle)

    observer = Observer()
    registry.subscribe(ModuleHandle("observer", "fixture"), observer)
    registry.publish(outer)
    assert registry.handles == {"outer": outer}
    assert observer.visible == {"outer": outer}
    assert nested not in registry._objects.values()


def test_native_publication_bound_by_actual_bootstrap(native_module, tmp_path, monkeypatch):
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
            registry = handle.core.context.module_publications
            assert isinstance(registry, NativeModulePublications)
            observer = Projection()
            owner = ModuleHandle("fixture-observer", "fixture", module_observer=observer)
            handle.core.context.register_module(owner)
            passive = ModuleHandle("fixture-passive", "fixture")
            registry.publish(passive)
            assert observer.visible["fixture-passive"] is passive
            registry.withdraw(passive)
            assert "fixture-passive" not in observer.visible
            assert handle.core.context.unregister_module(owner)
            assert "fixture-observer" not in registry.observers

            # A rejected observer replay retains the exact registered
            # generation until the failed compensation is actually settled.
            registry.publish(passive)
            failing = Projection()
            failing.reject_publish = lambda value: value is passive
            failing.reject_withdraw = lambda value: value is passive
            candidate = ModuleHandle("fixture-failing-observer", "fixture", module_observer=failing)
            with pytest.raises(OSError, match="publication failed") as refused:
                handle.core.context.register_module(candidate)
            assert any("registration cleanup remains pending" in note for note in refused.value.__notes__)
            assert handle.core.context.module_registry.get(candidate.module_id) is candidate
            assert not candidate.mounted and failing.visible["fixture-passive"] is passive
            assert candidate.module_id in registry._owner.read()[4]
            failing.reject_withdraw = lambda value: False
            assert handle.core.context.unregister_module(candidate)
            assert candidate.module_id not in registry._owner.read()[4]
            assert registry.handles["fixture-passive"] is passive
            registry.withdraw(passive)
        finally:
            await handle.stop_async()

    asyncio.run(run())


def test_native_publication_missing_conversion_receipt_is_not_replayed(native_module):
    owner = native_module.ModulePublication(1)

    class MissingReceipt:
        fail = False

        def settle(self, value):
            result = owner.settle(value)
            if self.fail:
                raise RuntimeError("settlement conversion unavailable")
            return result

        def __getattr__(self, name):
            return getattr(owner, name)

    binding = MissingReceipt()
    registry = NativeModulePublications(SimpleNamespace(
        MODULE_PUBLICATION_ENABLED=1, ModulePublication=lambda version: binding))
    observer = Projection()
    registry.subscribe(ModuleHandle("observer", "fixture"), observer)
    first = ModuleHandle("first", "fixture")
    binding.fail = True
    with pytest.raises(RuntimeError, match="settlement conversion"):
        registry.publish(first)
    assert registry.handles["first"] is first
    binding.fail = False
    registry.publish(first)
    assert observer.count("publish", first) == 1

    second = ModuleHandle("second", "fixture")
    observer.reject_publish = lambda value: value is second
    binding.fail = True
    with pytest.raises(OSError, match="publication failed") as refused:
        registry.publish(second)
    assert any("receipt unavailable" in note for note in refused.value.__notes__)
    assert "second" in owner.read()[3]  # exact compensation remains owned
    binding.fail = False
    with pytest.raises(RuntimeError, match="busy"):
        registry.publish(second)
    assert observer.count("publish", second) == 1
    assert observer.count("withdraw", second) == 0
