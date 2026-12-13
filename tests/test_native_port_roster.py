"""The real native port registry retains legacy service-publication behavior."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import random
from types import SimpleNamespace
from typing import Protocol

import pytest

from pal.shared.native_ports import NativePortRegistry
from pal.shared.ports import PortContractError, PortKey, PortRegistry
from tests.test_native_live_bridge import native_module  # noqa: F401


class Echo(Protocol):
    async def echo(self, text: str, *, suffix: str = "") -> str: ...


class Other(Protocol):
    def other(self) -> int: ...


class Service:
    async def echo(self, text: str, *, suffix: str = "") -> str:
        return text + suffix


@pytest.mark.parametrize("seed", range(6))
def test_native_port_roster_differential(native_module, seed):
    rng = random.Random(seed)
    registry = NativePortRegistry(native_module)
    legacy = PortRegistry()
    keys = [PortKey[Echo](f"fixture:{i}", Echo) for i in range(6)]
    native_refs = [registry.observe(key) for key in keys]
    legacy_refs = [legacy.observe(key) for key in keys]
    names = [key.name for key in keys] + ["raw:a", "raw:b"]
    objects = [Service() for _ in range(12)]
    for _ in range(500):
        selected = rng.sample(names, rng.randint(1, 4))
        batch = {name: rng.choice(objects) for name in selected}
        if rng.random() < .55:
            registry.publish(batch)
            legacy.publish(batch)
        else:
            for name in selected:
                if name in legacy and rng.random() < .6:
                    batch[name] = legacy[name]
            registry.withdraw(batch)
            legacy.withdraw(batch)
        assert list(registry) == list(legacy)
        assert all(registry[name] is legacy[name] for name in registry)
        assert all(one.optional is two.optional for one, two in zip(native_refs, legacy_refs))
        assert len(registry._payloads) == len(legacy)


def test_native_port_contract_and_batch_rejection(native_module):
    registry = NativePortRegistry(native_module, {"raw": None})
    assert "raw" in registry and registry["raw"] is None
    first = PortKey[Echo]("fixture:first", Echo)
    second = PortKey[Echo]("fixture:second", Echo)
    ref = registry.observe(first)
    registry.declare(second)
    original = Service()
    registry.register(first, original)
    with pytest.raises(PortContractError):
        registry.publish({first.name: Service(), second.name: object()})
    assert registry.require(first) is original and ref.current is original
    assert second.name not in registry
    with pytest.raises(PortContractError, match="conflicting contract lookup"):
        registry.require(PortKey(first.name, Other))
    replacement = Service()
    registry.publish({first.name: replacement, second.name: Service()})
    registry.withdraw({first.name: original, second.name: registry[second.name]})
    assert list(registry) == ["raw", first.name] and ref.current is replacement
    del registry[first.name]
    assert ref.optional is None
    assert registry.optional(first) is None
    with pytest.raises(PortContractError, match="conflicting contract declaration"):
        registry.declare(PortKey(first.name, Other))
    with pytest.raises(KeyError):
        del registry[first.name]


def test_native_port_roster_exact_receipt_reconciliation(native_module):
    owner = native_module.PortRoster(1)

    class MissingReceipt:
        fail_publish = False
        fail_withdraw = False
        fail_declare = False

        def publish(self, values):
            result = owner.publish(values)
            if self.fail_publish:
                raise RuntimeError("publication receipt unavailable")
            return result

        def withdraw(self, values):
            result = owner.withdraw(values)
            if self.fail_withdraw:
                raise RuntimeError("withdrawal receipt unavailable")
            return result

        def declare(self, value):
            result = owner.declare(value)
            if self.fail_declare:
                raise RuntimeError("declaration receipt unavailable")
            return result

        def __getattr__(self, name):
            return getattr(owner, name)

    binding = MissingReceipt()
    registry = NativePortRegistry(SimpleNamespace(PORT_ROSTER_ENABLED=1, PortRoster=lambda version: binding))
    key = PortKey[Echo]("fixture:echo", Echo)
    binding.fail_declare = True
    with pytest.raises(RuntimeError, match="declaration receipt"):
        registry.declare(key)
    binding.fail_declare = False
    ref = registry.observe(key)
    original = Service()
    registry.publish({key.name: original})
    replacement = Service()
    binding.fail_publish = True
    with pytest.raises(RuntimeError, match="publication receipt"):
        registry.publish({key.name: replacement})
    assert registry.require(key) is replacement and ref.current is replacement
    assert len(registry._payloads) == 1
    binding.fail_withdraw = True
    with pytest.raises(RuntimeError, match="withdrawal receipt"):
        registry.withdraw({key.name: replacement})
    assert not registry and not registry._payloads and ref.optional is None


def test_native_port_roster_serializes_existing_adapter_workers(native_module):
    registry = NativePortRegistry(native_module)
    values = {f"fixture:{i}": object() for i in range(40)}
    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(lambda row: registry.publish(dict((row,))), values.items()))
        assert dict(registry) == values
        list(pool.map(lambda row: registry.withdraw(dict((row,))), values.items()))
    assert not registry and not registry._payloads


def test_native_port_roster_required_at_real_bootstrap(native_module, tmp_path, monkeypatch):
    import asyncio
    from tests.legacy_host.service import compose_runtime
    from pal.core.module_registry import ModuleHandle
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
            context = handle.core.context
            registry = context.port_registry
            assert isinstance(registry, NativePortRegistry)
            assert registry["memory:memory"] is handle.memory_service
            module = ModuleHandle("fixture-passive-port", "detachable", detachable=True,
                                  ports={"echo": Service()})
            key = PortKey[Echo]("fixture-passive-port:echo", Echo)
            ref = registry.observe(key)
            context.register_module(module, publish_control=False)
            assert ref.current is module.ports["echo"]
            assert context.unregister_module(module)
            assert ref.optional is None
        finally:
            await handle.stop_async()

    asyncio.run(run())
