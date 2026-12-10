"""The native default admits one model data owner before mutable startup."""
from types import SimpleNamespace

import pytest

from pal.llm.native_model_service import NativeModelDataContract, NativeModelHost
from pal.llm.native_settings import NativeRuntimeSettingsRepository
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_model_settings import prepare_database, rows


@pytest.mark.parametrize("field,value,diagnostic", [
    ("MODEL_SERVICE_ENABLED", 0, "requires the complete model service declaration"),
    ("MODEL_SETTINGS_STORE_ENABLED", 0, "model data contract unavailable: settings_store"),
    ("MODEL_SETTINGS_SNAPSHOT_ENABLED", 0, "model data contract unavailable: settings_snapshot"),
    ("MODEL_CACHE_CONFIGURATION_ENABLED", 0, "model data contract unavailable: cache_configuration"),
    ("MODEL_EFFORT_SETTINGS_OWNER_ENABLED", 0, "model data contract unavailable: effort_resolution"),
    ("MODEL_SELECTION_TRANSACTION_ENABLED", 0, "model data contract unavailable: selection_transaction"),
    ("MODEL_CATALOGUE_VIEW_ENABLED", 1, "model data contract unavailable: catalogue_view"),
    ("MODEL_CATALOGUE_METADATA_ENABLED", 2, "model data contract unavailable: catalogue_metadata"),
    ("MODEL_ROUTE_ORIGIN_ENABLED", 0, "model data contract unavailable: route_origin"),
    ("MODEL_TYPED_BINDING_POLICY_ENABLED", 3, "model data contract unavailable: typed_binding_policy"),
    ("MODEL_REPLAY_COMPATIBILITY_VIEW_ENABLED", 0, "model data contract unavailable: replay_catalogue"),
    ("MODEL_CONFIGURATION_IDENTITY_ENABLED", 0, "native model configuration identity unavailable"),
    ("MODEL_CATALOGUE_FACTS_ENABLED", 0, "model data contract unavailable: catalogue_facts"),
    ("MODEL_CATALOGUE_FACTS_ENABLED", 1, "model data contract unavailable: catalogue_facts"),
    ("MODEL_MOUNT_OPTIONS_ENABLED", 0, "model data contract unavailable: mount_options"),
    ("MODEL_ENDPOINT_CATALOG_REVISION_ENABLED", 0, "model data contract unavailable: endpoint_catalog_revision"),
    ("MODEL_USAGE_LEDGER_ENABLED", 0, "model data contract unavailable: usage_ledger"),
    ("ModelHost", None, "model-enabled extension"),
])
def test_default_model_data_abi_refuses_before_memory_migration(native_module, tmp_path, monkeypatch,
                                                         field, value, diagnostic):
    from pal.bootstrap import compose_runtime
    from pal.core.native_profile import _PILOTS
    from pal.memory.storage import MemoryStorage
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)
    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
    monkeypatch.setattr(native_module, field, value)

    def unexpected(*args, **kwargs):
        pytest.fail("memory migration entered without the default model data ABI")

    monkeypatch.setattr(MemoryStorage, "migrate", unexpected)
    monkeypatch.setattr(MemoryStorage, "recover_abandoned_fence", unexpected)
    try:
        with pytest.raises(RuntimeError, match=diagnostic):
            compose_runtime(wizard=wizard, registration=provisioned.registration,
                            database=provisioned.database, native_core=True)
    finally:
        provisioned.database.close()


def test_model_data_declaration_does_not_construct_or_open_a_host():
    def unexpected(*args):
        pytest.fail("declaration inspection invoked constructor")

    module = SimpleNamespace(MODEL_SERVICE_ENABLED=1, ModelHost=unexpected)
    portable_pilot = NativeModelDataContract.bind(module)
    assert portable_pilot.constructor is unexpected
    assert not portable_pilot.settings_store and not portable_pilot.usage_ledger
    with pytest.raises(RuntimeError, match="model data contract unavailable: settings_store"):
        NativeModelDataContract.bind(module, required=True)


def test_admitted_model_data_contract_retains_constructor_and_versions(native_module, tmp_path, monkeypatch):
    contract = NativeModelDataContract.bind(native_module, required=True)
    monkeypatch.setattr(native_module, "ModelHost", None)
    monkeypatch.setattr(native_module, "MODEL_SETTINGS_STORE_ENABLED", 0)
    monkeypatch.setattr(native_module, "MODEL_SETTINGS_SNAPSHOT_ENABLED", 0)
    monkeypatch.setattr(native_module, "MODEL_CACHE_CONFIGURATION_ENABLED", 0)
    monkeypatch.setattr(native_module, "MODEL_ENDPOINT_CATALOG_REVISION_ENABLED", 0)
    monkeypatch.setattr(native_module, "MODEL_USAGE_LEDGER_ENABLED", 0)
    host = NativeModelHost(native_module, data_contract=contract)
    try:
        assert host.owns_settings_store and host.owns_settings_snapshot and host.owns_cache_configuration
        assert host.owns_endpoint_catalog_revision and host.owns_usage_ledger
        path = prepare_database(tmp_path / "settings.sqlite")
        store = NativeRuntimeSettingsRepository(host, path)
        store.set_think_level("fixture", "low")
        assert store.get_think_level("fixture") == "low"
        assert rows(path) == {"think_level:fixture": "low"}
    finally:
        host.close()
    with pytest.raises(RuntimeError, match="model-enabled extension"):
        NativeModelDataContract.bind(native_module, required=True)


@pytest.mark.parametrize("missing", ["read_endpoint_catalog_revision", "cache_configuration"])
def test_missing_model_data_method_joins_constructed_lane(native_module, monkeypatch, missing):
    constructor = native_module.ModelHost
    receipts = []

    class PartialBinding:
        def __init__(self, capacity):
            self._native = constructor(capacity)

        def __getattr__(self, name):
            if name == missing:
                raise AttributeError(name)
            return getattr(self._native, name)

        def shutdown(self):
            receipt = self._native.shutdown()
            receipts.append(receipt)
            return receipt

    monkeypatch.setattr(native_module, "ModelHost", PartialBinding)
    contract = NativeModelDataContract.bind(native_module, required=True)
    with pytest.raises(RuntimeError, match=f"native model data method unavailable: {missing}"):
        NativeModelHost(native_module, data_contract=contract)
    assert len(receipts) == 1 and receipts[0][0] == 0 and receipts[0][2] is True


def test_model_data_binding_cannot_be_used_with_a_different_extension(native_module):
    contract = NativeModelDataContract.bind(native_module, required=True)
    with pytest.raises(RuntimeError, match="belongs to another extension"):
        NativeModelHost(SimpleNamespace(), data_contract=contract)
