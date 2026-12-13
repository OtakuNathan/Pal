"""Actual native module name owner, against the independent legacy registry."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import random
from types import SimpleNamespace

import pytest

from pal.core.module_registry import ModuleHandle, ModuleRegistry
from tests.legacy_host.native_module_roster import NativeModuleRegistry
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
            lease = first.background_work.acquire()
            assert lease is not None
            with pytest.raises(RuntimeError, match="active background work"):
                context.unregister_module(first)
            assert first.mounted and registry.require(first.module_id) is first
            lease.close()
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
    registry = NativeModuleRegistry(SimpleNamespace(MODULE_ROSTER_ENABLED=1, MODULE_BACKGROUND_GATE_ENABLED=1, ModuleRoster=lambda version: binding))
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


@pytest.mark.parametrize("seed", range(5))
def test_native_module_background_work_matches_legacy_gate(native_module, seed):
    from pal.core.module_background import ModuleBackgroundWork

    rng = random.Random(seed)
    registry = NativeModuleRegistry(native_module)
    handle = ModuleHandle("fixture", "fixture")
    registry.register(handle)
    native = handle.background_work
    legacy = ModuleBackgroundWork()
    leases = []
    for _ in range(250):
        operation = rng.randrange(5)
        if operation == 0:
            one, two = native.acquire(), legacy.acquire()
            assert (one is None) == (two is None)
            if one is not None:
                leases.append((one, two))
        elif operation == 1 and leases:
            one, two = rng.choice(leases)
            one.close()
            two.close()
        elif operation == 2:
            try:
                legacy.retire()
            except RuntimeError as expected:
                with pytest.raises(RuntimeError) as refused:
                    native.retire()
                assert str(refused.value) == str(expected)
            else:
                native.retire()
        elif operation == 3:
            native.resume()
            legacy.resume()
        else:
            try:
                legacy.check_idle()
            except RuntimeError as expected:
                with pytest.raises(RuntimeError) as refused:
                    native.check_idle()
                assert str(refused.value) == str(expected)
            else:
                native.check_idle()
        assert native.retired == legacy.retired
    for one, two in leases:
        one.close()
        two.close()
    native.check_idle()
    assert registry.unregister(handle.module_id, expected=handle) is handle


def test_native_module_work_prevents_unload_and_stale_reopening(native_module):
    from tests.legacy_host.native_module_roster import NativeModuleBackgroundWork

    registry = NativeModuleRegistry(native_module)
    old = ModuleHandle("fixture", "fixture")
    old_candidate = old.background_work
    registry.register(old)
    gate = old.background_work
    assert isinstance(gate, NativeModuleBackgroundWork)
    assert old_candidate.retired and old_candidate.acquire() is None
    first = gate.acquire()
    second = gate.acquire()
    assert first is not None and second is not None
    with pytest.raises(RuntimeError, match="active background work"):
        registry.unregister("fixture", expected=old)
    with pytest.raises(RuntimeError, match="active background work"):
        gate.retire()
    first.close()
    first.close()
    with pytest.raises(RuntimeError, match="active background work"):
        gate.check_idle()
    second.close()
    gate.retire()
    assert gate.acquire() is None
    gate.resume()
    assert not gate.retired
    assert registry.unregister("fixture", expected=old) is old
    registry.register(old)  # new ticket even when the detached handle is reused
    new_gate = old.background_work
    assert new_gate is not gate and not new_gate.retired
    current = new_gate.acquire()
    assert current is not None
    gate.resume()
    assert gate.retired and gate.acquire() is None
    first.close()
    second.close()
    with pytest.raises(RuntimeError, match="active background work"):
        new_gate.check_idle()
    current.close()
    assert registry.unregister("fixture", expected=old) is old


def test_native_work_candidate_and_cross_thread_cleanup(native_module):
    registry = NativeModuleRegistry(native_module)
    handle = ModuleHandle("fixture", "fixture")
    candidate = handle.background_work
    outstanding = candidate.acquire()
    assert outstanding is not None
    with pytest.raises(RuntimeError, match="active background work"):
        registry.register(handle)
    assert registry.get("fixture") is None and handle.background_work is candidate
    assert not candidate.retired
    outstanding.close()
    registry.register(handle)
    another = NativeModuleRegistry(native_module)
    with pytest.raises(RuntimeError, match="live generation"):
        another.register(handle)
    assert another.get("fixture") is None and registry.require("fixture") is handle
    gate = handle.background_work
    with ThreadPoolExecutor(max_workers=4) as pool:
        leases = list(pool.map(lambda _: gate.acquire(), range(20)))
        assert all(lease is not None for lease in leases)
        with pytest.raises(RuntimeError, match="active background work"):
            registry.unregister("fixture", expected=handle)
        list(pool.map(lambda lease: lease.close(), leases))
    gate.check_idle()
    assert registry.unregister("fixture", expected=handle) is handle
