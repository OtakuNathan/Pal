"""Passive ABI selection is explicit and constructor identity is stable."""
from types import SimpleNamespace

import pytest

from pal.channel.native_buffer import native_delivery_buffer_factory
from pal.checklist.native_service import native_checklist_factory
from pal.foundation.native_contracts import bind_native_factory, require_native_version
from pal.memory.metadata_state import NativeMemoryMetadataState
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_binding_validates_declaration_without_invoking_factory():
    calls = []

    def constructor(value):
        calls.append(value)
        return value

    module = SimpleNamespace(version=1, Factory=constructor)

    def declaration():
        return (module.version,), module.Factory

    bound = bind_native_factory(declaration, (1,), "unavailable")
    assert not calls
    module.Factory = None
    with pytest.raises(RuntimeError, match="unavailable"):
        bind_native_factory(declaration, (1,), "unavailable")
    module.Factory = constructor
    module.version = 2
    with pytest.raises(RuntimeError, match="unavailable"):
        bind_native_factory(declaration, (1,), "unavailable")
    with pytest.raises(RuntimeError, match="unavailable"):
        require_native_version(lambda: module.version, 1, "unavailable")
    del module.version
    with pytest.raises(RuntimeError, match="unavailable") as error:
        bind_native_factory(declaration, (1,), "unavailable")
    assert isinstance(error.value.__cause__, AttributeError)
    assert not calls
    assert bound(42) == 42
    assert calls == [42]


def test_constructor_error_is_not_mislabeled_as_missing_abi():
    def factory():
        raise AttributeError("constructor failure")

    bound = bind_native_factory(lambda: ((1,), factory), (1,), "unavailable")
    with pytest.raises(AttributeError, match="constructor failure"):
        bound()


def test_passive_factories_retain_admitted_native_constructor(native_module, monkeypatch):
    checklist = native_checklist_factory(native_module)
    buffer = native_delivery_buffer_factory(native_module)
    metadata = NativeMemoryMetadataState(native_module)
    metadata.epoch = 3
    monkeypatch.setattr(native_module, "RESIDENT_CHECKLIST_ENABLED", 0)
    monkeypatch.setattr(native_module, "ResidentChecklist", None)
    monkeypatch.setattr(native_module, "ChannelDeliveryBuffer", None)
    monkeypatch.setattr(native_module, "PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED", 0)
    monkeypatch.setattr(native_module, "MemoryMetadataOwner", None)
    assert checklist().show() is None
    assert len(buffer()) == 0
    clone = metadata.with_snapshot(metadata.snapshot())
    assert clone.snapshot() == metadata.snapshot()
    clone.epoch = 4
    assert metadata.epoch == 3
    with pytest.raises(RuntimeError, match="checklist owner unavailable"):
        native_checklist_factory(native_module)
    with pytest.raises(RuntimeError, match="delivery buffer owner contract unavailable"):
        native_delivery_buffer_factory(native_module)
    with pytest.raises(RuntimeError, match="memory metadata owner contract unavailable"):
        NativeMemoryMetadataState(native_module)


def test_bootstrap_missing_passive_abi_refuses_before_storage_migration(native_module, tmp_path, monkeypatch):
    from pal.bootstrap import compose_runtime
    from pal.memory.storage import MemoryStorage
    from pal.wizard import WizardService

    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
    monkeypatch.setattr(native_module, "PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED", 0)

    def unexpected(*args, **kwargs):
        pytest.fail("storage migration entered before passive ABI admission")

    monkeypatch.setattr(MemoryStorage, "migrate", unexpected)
    monkeypatch.setattr(MemoryStorage, "recover_abandoned_fence", unexpected)
    try:
        with pytest.raises(RuntimeError, match="memory metadata owner contract unavailable"):
            compose_runtime(wizard=wizard, registration=provisioned.registration,
                            database=provisioned.database, native_core=True)
    finally:
        provisioned.database.close()
