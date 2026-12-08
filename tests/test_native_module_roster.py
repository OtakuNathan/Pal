"""Actual native module name owner, against the independent legacy registry."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import random
from types import SimpleNamespace

import pytest

from pal.core.module_registry import ModuleHandle, ModuleRegistry
from pal.core.native_module_roster import NativeModuleRegistry
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("seed", range(6))
def test_module_roster_legacy_parity(native_module, seed):
    rng = random.Random(seed)
    native = NativeModuleRegistry(native_module)
    legacy = ModuleRegistry()
    candidates = [ModuleHandle(f"module-{i % 6}", "fixture") for i in range(24)]
    for _ in range(500):
        handle = rng.choice(candidates)
        if rng.random() < .55:
            expected_error = None
            try:
                legacy.register(handle)
            except ValueError as exc:
                expected_error = str(exc)
            if expected_error is None:
                native.register(handle)
            else:
                with pytest.raises(ValueError) as refused:
                    native.register(handle)
                assert str(refused.value) == expected_error
        else:
            assert native.unregister(handle.module_id, expected=handle) is legacy.unregister(handle.module_id, expected=handle)
        assert list(native.modules) == list(legacy.modules)
        assert all(native.get(key) is value for key, value in legacy.modules.items())
        assert native.is_current(handle) == legacy.is_current(handle)
        assert len(native._payloads) == len(legacy.modules)


def test_roster_exact_ticket_and_detached_inventory(native_module):
    registry = NativeModuleRegistry(native_module)
    old = ModuleHandle("name", "fixture")
    new = ModuleHandle("name", "fixture")
    registry.register(old)
    code, ticket, payload = registry._owner.lookup("name")
    assert code == 0 and ticket > 0 and payload > 0
    snapshot = registry.modules
    snapshot.clear()
    assert registry.require("name") is old
    assert registry.unregister("name", expected=old) is old
    registry.register(new)
    current = registry._owner.lookup("name")
    assert current[1] > ticket and current[2] != payload
    assert registry._owner.release(("name", ticket)) == (0, 0, 0)
    assert registry.unregister("name", expected=old) is None and registry.require("name") is new
    new.mounted = False
    assert not registry.is_current(new) and registry.require("name") is new


def test_roster_serialized_payload_adapter_accepts_existing_cleanup_worker(native_module):
    registry = NativeModuleRegistry(native_module)
    handles = [ModuleHandle(f"fixture-{i}", "fixture") for i in range(50)]
    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(registry.register, handles))
        assert set(registry.modules) == {handle.module_id for handle in handles}
        assert all(pool.map(registry.is_current, handles))
        removed = list(pool.map(lambda h: registry.unregister(h.module_id, expected=h), handles))
    assert removed == handles
    assert not registry.modules and not registry._payloads


def test_roster_requires_exact_version_and_contract(native_module):
    assert native_module.ModuleRoster(99).read()[0] != 0
    with pytest.raises(RuntimeError, match="contract unavailable"):
        NativeModuleRegistry(SimpleNamespace())


def test_roster_bootstrap_composition_and_shutdown(native_module, tmp_path, monkeypatch):
    import asyncio
    from pal.bootstrap import compose_runtime
    from pal.core.native_profile import _PILOTS
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)

    async def run():
        wizard = WizardService()
        root = wizard.provision_stub_runtime(tmp_path / "runtime")
        handle = compose_runtime(wizard=wizard, registration=root.registration,
                                 database=root.database, native_core=True)
        try:
            registry = handle.core.context.module_registry
            assert isinstance(registry, NativeModuleRegistry)
            assert registry.require("memory").runtime_state_port is not None
            code, rows = registry._owner.read()
            assert code == 0 and list(registry.modules) == [name for name, _, _ in rows]
            assert len({ticket for _, ticket, _ in rows}) == len(rows)
            context = handle.core.context
            first = ModuleHandle("fixture-passive-module", "detachable", detachable=True)
            replacement = ModuleHandle(first.module_id, first.tier, detachable=True)
            context.register_module(first, publish_control=False)
            assert registry.require(first.module_id) is first
            assert context.unregister_module(first)
            context.register_module(replacement, publish_control=False)
            assert not context.unregister_module(first)
            assert registry.require(first.module_id) is replacement
            assert context.unregister_module(replacement)
        finally:
            await handle.stop_async()

    asyncio.run(run())


def test_roster_reconciles_missing_adapter_receipts(native_module):
    owner = native_module.ModuleRoster(1)

    class FailingReceipt:
        fail_claim = True
        fail_release = False

        def claim(self, value):
            result = owner.claim(value)
            if self.fail_claim:
                raise RuntimeError("claim conversion refused")
            return result

        def release(self, value):
            result = owner.release(value)
            if self.fail_release:
                raise RuntimeError("release conversion refused")
            return result

        def __getattr__(self, name):
            return getattr(owner, name)

    binding = FailingReceipt()
    registry = NativeModuleRegistry(SimpleNamespace(MODULE_ROSTER_ENABLED=1, ModuleRoster=lambda version: binding))
    handle = ModuleHandle("fixture", "fixture")
    with pytest.raises(RuntimeError, match="claim conversion refused"):
        registry.register(handle)
    assert not registry.modules and not registry._payloads
    binding.fail_claim = False
    registry.register(handle)
    binding.fail_release = True
    with pytest.raises(RuntimeError, match="release conversion refused"):
        registry.unregister("fixture", expected=handle)
    assert not registry.modules and not registry._payloads
