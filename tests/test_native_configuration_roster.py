"""Human configuration publication uses exact opaque generation bindings."""
from concurrent.futures import ThreadPoolExecutor

import pytest

from pal.control.configuration_contracts import ConfigurationPublication
from pal.control.configuration_registry import ConfigurationRoster
from pal.shared.native_ports import NativePortRegistry
from tests.test_native_live_bridge import native_module  # noqa: F401


async def status(_):
    return {"status": "ok"}


async def other_status(_):
    return {"status": "other"}


@pytest.fixture(params=["portable", "native"])
def roster(request):
    owner = NativePortRegistry(request.getfixturevalue("native_module")) if request.param == "native" else None
    return ConfigurationRoster(owner)


def test_configuration_publication_keeps_exact_generation_identity(roster):
    old = ConfigurationPublication.prepare("mod", {"fixture.status": status})
    successor = ConfigurationPublication.prepare("mod", {"fixture.status": status})
    roster.publish(old)
    binding = roster["fixture.status"]
    assert binding is old.bindings[0][1]
    assert roster.get("fixture.status") is binding
    roster.withdraw(old)
    roster.publish(successor)
    current = roster["fixture.status"]
    assert current == binding and current is not binding
    roster.withdraw(old)
    assert roster["fixture.status"] is current
    roster.withdraw(successor)
    assert not roster


def test_configuration_claim_is_batch_atomic_and_stale_rollback_harmless(roster):
    first = ConfigurationPublication.prepare("owner", {"fixture.status": status})
    rejected = ConfigurationPublication.prepare("rejected", {"fixture.new": other_status, "fixture.status": other_status})
    roster.publish(first)
    with pytest.raises(ValueError, match="configuration operation already registered: fixture.status"):
        roster.publish(rejected)
    roster.withdraw(rejected)
    assert list(roster) == ["fixture.status"]
    assert roster["fixture.status"] is first.bindings[0][1]


def test_native_configuration_claim_serializes_exact_binding_publication(native_module):
    owner = NativePortRegistry(native_module)
    roster = ConfigurationRoster(owner)
    publications = [ConfigurationPublication.prepare(str(index), {"fixture.status": status}) for index in range(16)]

    def claim(publication):
        try:
            roster.publish(publication)
        except ValueError:
            return False
        return True

    with ThreadPoolExecutor(max_workers=4) as pool:
        admitted = list(pool.map(claim, publications))
    assert admitted.count(True) == 1
    winner = publications[admitted.index(True)]
    assert roster["fixture.status"] is winner.bindings[0][1]
    code, bindings = owner._owner.read()
    assert code == 0 and len(bindings) == 1 and bindings[0][0] == "fixture.status"
    for other in publications:
        if other is not winner:
            roster.withdraw(other)
    assert roster["fixture.status"] is winner.bindings[0][1]
    roster.withdraw(winner)
    assert not roster and owner._owner.read() == (0, ()) and not owner._payloads


def test_actual_native_bootstrap_configuration_replacement_refuses_queued_old_binding(native_module, tmp_path, monkeypatch):
    import asyncio

    from tests.legacy_host.service import compose_runtime
    from pal.core.module_registry import ModuleHandle
    from tests.legacy_host.native_profile import _PILOTS
    from pal.wizard import WizardService
    from tests.lifecycle_gate_observer import observe_queued_readers

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)

    async def run():
        wizard = WizardService()
        provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True)
        context = handle.core.context
        service = handle.configuration_service
        gate = context.execution_runtime.lifecycle_gate
        wait_for_reader = observe_queued_readers(gate, monkeypatch)
        calls = []

        async def inspect(params):
            calls.append(params)
            return {"status": "ok"}

        old = ModuleHandle("fixture-config", "fixture", configuration_handlers={"fixture.status": inspect})
        new = ModuleHandle("fixture-config", "fixture", configuration_handlers={"fixture.status": inspect})
        pending = None
        try:
            assert service is not None
            await service.start_async()
            context.register_module(old)
            old_binding = context.configuration_operations["fixture.status"]
            publication = old.configuration_publication
            assert publication is not None
            async with gate.write_async():
                pending = asyncio.create_task(service._call_method("fixture.status", {}))
                await wait_for_reader(1)
                assert context.unregister_module(old)
                context.register_module(new)
                current = context.configuration_operations["fixture.status"]
                assert current == old_binding and current is not old_binding
                # Old payload cleanup must not revoke a replacement that
                # deliberately reused the exact same module and callback.
                context.configuration_operations.withdraw(publication)
                assert context.configuration_operations["fixture.status"] is current
            with pytest.raises(ValueError, match="Configuration operation was withdrawn"):
                await asyncio.wait_for(pending, 2)
            assert not calls
            assert await service._call_method("fixture.status", {"new": True}) == {"status": "ok"}
            assert calls == [{"new": True}]
            assert context.unregister_module(new)
            assert "fixture.status" not in context.configuration_operations
        finally:
            if pending is not None:
                await asyncio.gather(pending, return_exceptions=True)
            if service is not None:
                await service.stop_async()
            await handle.stop_async()

    asyncio.run(run())


def test_missing_native_publication_receipt_can_withdraw_exact_candidate(native_module):
    from types import SimpleNamespace

    native = native_module.PortRoster(1)

    class LostReceipt:
        def lookup(self, name):
            return native.lookup(name)

        def publish(self, values):
            native.publish(values)
            raise RuntimeError("publication receipt unavailable")

        def withdraw(self, values):
            return native.withdraw(values)

        def read(self):
            return native.read()

    owner = NativePortRegistry(SimpleNamespace(PORT_ROSTER_ENABLED=1, PortRoster=lambda _: LostReceipt()))
    roster = ConfigurationRoster(owner)
    publication = ConfigurationPublication.prepare("fixture", {"fixture.status": status, "fixture.other": other_status})
    with pytest.raises(RuntimeError, match="publication receipt unavailable"):
        roster.publish(publication)
    assert roster["fixture.status"] is publication.bindings[0][1]
    assert roster["fixture.other"] is publication.bindings[1][1]
    roster.withdraw(publication)
    assert native.read() == (0, ()) and not owner._payloads
