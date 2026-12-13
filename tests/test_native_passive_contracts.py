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
    from tests.legacy_host.service import compose_runtime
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


@pytest.mark.parametrize("field,value,diagnostic", [
    ("HISTORY_PAYLOAD_ENABLED", 0, "requires the complete history cut and payload contract"),
    ("HISTORY_CONTROL_PROJECTION_ENABLED", 0, "passive history contract unavailable: control_projection"),
    ("HISTORY_SELECTION_IDENTITY_ENABLED", 0, "passive history contract unavailable: selection_identity"),
    ("HISTORY_SELECTED_SEED_ENABLED", 0, "passive history contract unavailable: selected_seed"),
    ("HISTORY_CONTINUITY_ANCHOR_ENABLED", 0, "passive history contract unavailable: continuity_anchor"),
    ("HISTORY_SELECTION_IDENTITY_ENABLED", 1, "passive history contract unavailable: selected_seed"),
    ("HISTORY_WARM_SUFFIX_ENABLED", 0, "passive history contract unavailable: warm_suffix"),
    ("HISTORY_WARM_SUFFIX_ENABLED", 1, "passive history contract unavailable: warm_suffix"),
    ("plan_warm_suffix", None, "passive history contract unavailable: warm_suffix"),
    ("HISTORY_CONVERSATION_STAMPS_ENABLED", 0, "conversation stamp owner contract unavailable"),
    ("PERSISTENCE_TYPED_MEMORY_METADATA_ENABLED", 0, "typed memory checkpoint metadata"),
    ("MEMORY_REVIEW_STORE_ENABLED", 0, "review storage contract unavailable"),
    ("L3_DIRECTORY_ENABLED", 0, "L3 directory/catalog contract unavailable"),
    ("HistoryTable", None, "payload-enabled native extension"),
    ("read_checkpoint_payload", None, "checkpoint payload reader unavailable"),
])
def test_default_native_history_and_memory_contracts_refuse_before_storage(native_module, tmp_path, monkeypatch,
                                                                          field, value, diagnostic):
    from tests.legacy_host.service import compose_runtime
    from tests.legacy_host.native_profile import _PILOTS
    from pal.memory.storage import MemoryStorage
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)
    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
    monkeypatch.setattr(native_module, field, value)

    def unexpected(*args, **kwargs):
        pytest.fail("storage mutation entered before memory contract binding")

    monkeypatch.setattr(MemoryStorage, "migrate", unexpected)
    monkeypatch.setattr(MemoryStorage, "recover_abandoned_fence", unexpected)
    try:
        with pytest.raises(RuntimeError, match=diagnostic):
            compose_runtime(wizard=wizard, registration=provisioned.registration,
                            database=provisioned.database, native_core=True)
    finally:
        provisioned.database.close()


def test_bound_history_and_memory_factories_do_not_reinspect_mutable_module(native_module, monkeypatch):
    from pal.memory.native_checkpoint_metadata import NativeMemoryCheckpointMetadata
    from pal.memory.native_providers import NativeL3PluginRegistry
    from pal.memory.native_review_store import NativeReviewStoreFactory
    from pal.memory.native_turn_storage import native_turn_table_factory

    factory = native_turn_table_factory(native_module, require_passive_contract=True)
    metadata = NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=True)
    providers = NativeL3PluginRegistry(native_module)
    review_factory = NativeReviewStoreFactory(native_module)
    old = factory()
    read_payload = native_module.read_checkpoint_payload
    read_recovery = native_module.read_reset_recovery
    read_control_seed = native_module.read_control_seed
    for field in ("HistoryTable", "read_checkpoint_payload", "read_reset_recovery", "read_control_seed", "plan_warm_suffix",
                  "decode_retired_memory_checkpoint_metadata", "L3CatalogIdentity", "MemoryReviewStore"):
        monkeypatch.setattr(native_module, field, None)
    monkeypatch.setattr(native_module, "HISTORY_CONVERSATION_STAMPS_ENABLED", 0)
    monkeypatch.setattr(native_module, "HISTORY_CONTROL_PROJECTION_ENABLED", 0)
    monkeypatch.setattr(native_module, "HISTORY_WARM_SUFFIX_ENABLED", 0)

    fresh = factory()
    assert fresh is not old and fresh._native is not old._native
    assert fresh.conversation_stamps_owned and fresh.supports_native_control_projection
    assert fresh._checkpoint_payload_reader is read_payload
    assert fresh._reset_recovery_reader is read_recovery
    assert fresh._control_seed_reader is read_control_seed
    assert metadata.decode({"context_epoch": 3}).context_epoch == 3
    assert providers.catalog_identity() is not providers.catalog_identity()
    review = review_factory(None)
    review.close()

    with pytest.raises(RuntimeError, match="payload-enabled native extension"):
        native_turn_table_factory(native_module, require_passive_contract=True)
    with pytest.raises(RuntimeError, match="checkpoint metadata contract unavailable"):
        NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=True)
    with pytest.raises(RuntimeError, match="L3 directory/catalog"):
        NativeL3PluginRegistry(native_module)
    with pytest.raises(RuntimeError, match="review storage contract unavailable"):
        NativeReviewStoreFactory(native_module)


def test_history_binding_allows_portable_table_only_in_explicit_pilot():
    from tests.legacy_host.native_history import NativeHistoryBindings
    from tests.legacy_host.native_profile import NativeCompositionProfile
    from pal.memory.turn_storage import PythonTurnTable

    module = SimpleNamespace()
    with pytest.raises(RuntimeError, match="requires a native composition profile"):
        NativeHistoryBindings.bind(module, NativeCompositionProfile())
    with pytest.raises(RuntimeError, match="requires the complete history cut and payload contract"):
        NativeHistoryBindings.bind(module, NativeCompositionProfile(mode="default"))
    pilot = NativeHistoryBindings.bind(module, NativeCompositionProfile(mode="pilot"))
    assert isinstance(pilot.turns._records, PythonTurnTable)
    assert pilot.history_owner_factory is None and pilot.checkpoint_metadata is None


@pytest.mark.parametrize("missing,diagnostic", [
    ("project_request_seed", "native passive history table methods unavailable"),
    ("select_history_identity", "native history selection identity method unavailable"),
    ("project_selected_request_seed", "native selected seed operation unavailable"),
    ("prepare_continuity_anchor", "native continuity anchor operation unavailable"),
])
def test_strict_history_refuses_claimed_but_missing_table_method(native_module, monkeypatch, missing, diagnostic):
    from tests.legacy_host.native_history import NativeHistoryBindings
    from tests.legacy_host.native_profile import NativeCompositionProfile

    constructor = native_module.HistoryTable

    class PartialTable:
        def __init__(self, version):
            self._native = constructor(version)

        def __getattr__(self, name):
            if name == missing:
                raise AttributeError(name)
            return getattr(self._native, name)

    monkeypatch.setattr(native_module, "HistoryTable", PartialTable)
    profile = NativeCompositionProfile(mode="default", history_cut=True, history_payload=True)
    with pytest.raises(RuntimeError, match=diagnostic):
        NativeHistoryBindings.bind(native_module, profile)
