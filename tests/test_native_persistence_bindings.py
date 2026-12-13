"""Default Native startup retains one admitted set of core data owners."""
import asyncio
from types import SimpleNamespace

import pytest

from tests.legacy_host.native_persistence import NativePersistenceBindings
from tests.legacy_host.native_startup import NativeStartupSelection
from tests.legacy_host.native_profile import _PILOTS, NativeCompositionProfile
from pal.memory.persistence.native_journal import NativeJournalContract, NativeMappedJournalStore
from tests.test_native_live_bridge import native_module  # noqa: F401


def clear_pilots(monkeypatch):
    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)


@pytest.mark.parametrize("existing_database", [False, True])
def test_unmigrated_legacy_refuses_before_provisioning(native_module, tmp_path, monkeypatch, existing_database):
    from tests.legacy_host.runtime_app import open_runtime
    from pal.wizard import WizardService

    clear_pilots(monkeypatch)
    core = tmp_path / "data" / "core"
    core.mkdir(parents=True)
    old = core / "resident_checkpoint.json"
    original = b"private fixture legacy journal"
    old.write_bytes(original)
    database = tmp_path / "pal.sqlite3"
    if existing_database:
        database.write_bytes(b"private fixture database sentinel")

    def unexpected(*args, **kwargs):
        pytest.fail("legacy refusal entered provisioning")

    monkeypatch.setattr(WizardService, "provision_runtime", unexpected)
    monkeypatch.setattr(WizardService, "provision_stub_runtime", unexpected)
    with pytest.raises(RuntimeError, match="explicit legacy journal migration"):
        open_runtime(tmp_path, native_core=True)
    assert old.read_bytes() == original
    assert list(core.iterdir()) == [old]
    if existing_database:
        assert database.read_bytes() == b"private fixture database sentinel"
    else:
        assert not database.exists()


@pytest.mark.parametrize("field,value,diagnostic", [
    ("PERSISTENCE_V2_ENABLED", 0, "requires the complete journal contract"),
    ("PERSISTENCE_RECOVERY_VIEW_ENABLED", 0, "requires the complete journal contract"),
    ("PERSISTENCE_ARCHIVE_LANE_ENABLED", 1, "requires the archive lane contract"),
    ("AsyncResidentJournal", None, "async-enabled extension"),
    ("RESIDENT_MANIFEST_ENABLED", 6, "resident manifest contract unavailable"),
    ("RESIDENT_SNAPSHOT_TRANSACTION_ENABLED", 0, "snapshot transaction contract unavailable"),
    ("read_cold_recovery_references", None, "recovery reference contract unavailable"),
    ("REPLY_STREAM_ENABLED", 0, "resident reply stream contract unavailable"),
    ("plan_archive_reconciliation", None, "archive reconciliation contract unavailable"),
    ("ARCHIVE_RANGE_ENABLED", 1, "archive range contract unavailable"),
    ("ARCHIVE_OUTBOX_ENABLED", 10, "archive outbox contract unavailable"),
    ("PROMPT_LAYOUT_ENABLED", 0, "requires the prompt layout contract"),
    ("PROMPT_FRAGMENT_ORDER_ENABLED", 0, "prompt fragment order contract unavailable"),
])
def test_default_persistence_and_prompt_abi_refuses_before_memory_recovery(native_module, tmp_path, monkeypatch,
                                                                            field, value, diagnostic):
    from tests.legacy_host.service import compose_runtime
    from pal.memory.storage import MemoryStorage
    from pal.wizard import WizardService

    clear_pilots(monkeypatch)
    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
    monkeypatch.setattr(native_module, field, value)

    def unexpected(*args, **kwargs):
        pytest.fail("memory recovery entered before complete persistence/Prompt ABI")

    monkeypatch.setattr(MemoryStorage, "migrate", unexpected)
    monkeypatch.setattr(MemoryStorage, "recover_abandoned_fence", unexpected)
    try:
        with pytest.raises(RuntimeError, match=diagnostic):
            compose_runtime(wizard=wizard, registration=provisioned.registration,
                            database=provisioned.database, native_core=True)
    finally:
        provisioned.database.close()


@pytest.mark.parametrize("flag,missing", [
    ("EXECUTION_ROUTES_ENABLED", "execution_routes"),
    ("EXECUTION_GATE_ENABLED", "execution_gate"),
    ("EXECUTION_REGISTRY_ENABLED", "execution_registry"),
    ("EXECUTION_WORKER_ENABLED", "execution_worker"),
    ("EXECUTION_RESULT_ENABLED", "execution_result"),
    ("EXECUTION_OUTPUT_ENABLED", "execution_output"),
    ("EXECUTION_CATALOG_ENABLED", "execution_catalog"),
    ("EXECUTION_RANK_ENABLED", "execution_rank"),
    ("EXECUTION_LOGICAL_ENABLED", "execution_logical"),
    ("EXECUTION_SNAPSHOT_ENABLED", "execution_snapshot"),
    ("EXECUTION_SNAPSHOT_PREVIEW_ENABLED", "execution_snapshot"),
    ("FROZEN_TOOL_SURFACE_ENABLED", "tool_surface"),
    ("HTTP_ENABLED", "http"),
    ("WS_ENABLED", "websocket"),
])
def test_default_partial_subsystem_profile_refused_before_native_storage(native_module, tmp_path, monkeypatch,
                                                                       flag, missing):
    from tests.legacy_host.service import compose_runtime
    from tests.legacy_host.native_passive import NativePassiveOwners
    from pal.memory.storage import MemoryStorage
    from pal.wizard import WizardService

    clear_pilots(monkeypatch)
    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
    monkeypatch.setattr(native_module, flag, 0)

    def forbidden(*args, **kwargs):
        pytest.fail("partial default native profile reached owner construction or memory storage")
    monkeypatch.setattr(NativePassiveOwners, "bind", staticmethod(forbidden))
    monkeypatch.setattr(MemoryStorage, "initialize", forbidden)
    monkeypatch.setattr(MemoryStorage, "migrate", forbidden)
    try:
        with pytest.raises(RuntimeError, match=f"native default composition missing mandatory subsystem: {missing}"):
            compose_runtime(wizard=wizard, registration=provisioned.registration,
                            database=provisioned.database, native_core=True)
    finally:
        provisioned.database.close()


@pytest.mark.parametrize("field", ["model", "model_auto", "model_required", "projection", "direct"])
def test_default_startup_rejects_inconsistent_model_profile(native_module, tmp_path, monkeypatch, field):
    from dataclasses import replace
    from tests.legacy_host.native_passive import NativePassiveOwners
    from tests.legacy_host.native_profile import select_native_profile

    profile = select_native_profile(native_module, tmp_path, {})
    assert profile.model_required and profile.direct
    def forbidden(*args, **kwargs):
        pytest.fail("inconsistent default profile constructed the passive graph")
    monkeypatch.setattr(NativePassiveOwners, "bind", staticmethod(forbidden))
    with pytest.raises(RuntimeError, match="requires the complete model service declaration"):
        NativeStartupSelection.bind(tmp_path, native_module, replace(profile, **{field: False}))


@pytest.mark.parametrize("mode", ["python", "unknown"])
def test_native_startup_rejects_non_native_profile(native_module, tmp_path, monkeypatch, mode):
    def forbidden(*args, **kwargs):
        pytest.fail("invalid profile entered persistence binding")
    monkeypatch.setattr(NativePersistenceBindings, "bind", staticmethod(forbidden))
    with pytest.raises(RuntimeError, match="invalid native startup profile mode"):
        NativeStartupSelection.bind(tmp_path, native_module, NativeCompositionProfile(mode=mode))


@pytest.mark.parametrize("value", ["0", "1", ""])
def test_default_startup_refuses_ambient_pilot_before_loading_native_image(tmp_path, monkeypatch, value):
    from tests.legacy_host import native_startup
    from tests.legacy_host.native_profile import _PILOTS
    clear_pilots(monkeypatch)
    variable = _PILOTS["http"]
    monkeypatch.setenv(variable, value)
    root = tmp_path / "absent"
    def forbidden(*args, **kwargs):
        pytest.fail("ambient pilot reached the native image loader")
    monkeypatch.setattr(native_startup, "load_native_extension", forbidden)
    with pytest.raises(RuntimeError, match=f"refuses ambient pilot overrides: {variable}"):
        NativeStartupSelection.select(root)
    assert not root.exists()


def test_explicit_pilot_binding_does_not_replace_default_selection(native_module, tmp_path, monkeypatch):
    from tests.legacy_host.native_profile import _PILOTS, select_native_profile
    clear_pilots(monkeypatch)
    root = tmp_path / "absent"
    profile = select_native_profile(native_module, root, {_PILOTS["http"]: "1"})
    selected = NativeStartupSelection.bind(root, native_module, profile)
    assert selected.profile is profile and selected.profile.mode == "pilot"
    assert not selected.profile.model and not selected.profile.persistence
    assert selected.profile.http
    ordinary = NativeStartupSelection.select(root)
    assert ordinary.profile.mode == "default" and ordinary.profile.model_required
    assert ordinary.profile.persistence and ordinary.profile.http
    assert not root.exists()


def test_binding_does_not_construct_journal_or_create_storage(native_module, tmp_path, monkeypatch):
    clear_pilots(monkeypatch)
    def unexpected(*args):
        pytest.fail("cold journal declaration invoked storage constructor")

    monkeypatch.setattr(native_module, "AsyncResidentJournal", unexpected)
    root = tmp_path / "absent"
    selection = NativeStartupSelection.select(root)
    assert selection.persistence.journal.async_factory is unexpected
    assert not root.exists()
    pilot = NativePersistenceBindings.bind(native_module, root, NativeCompositionProfile(mode="pilot"))
    assert pilot.journal is None and not root.exists()


def test_frozen_journal_contract_joins_incomplete_actual_binding(native_module, tmp_path, monkeypatch):
    constructor = native_module.AsyncResidentJournal
    receipts = []

    class Partial:
        def __init__(self, root, read_only):
            self._owner = constructor(root, read_only)

        def __getattr__(self, name):
            if name == "submit_archive_inventory":
                raise AttributeError(name)
            return getattr(self._owner, name)

        def close_async(self):
            result = self._owner.close_async()
            receipts.append(result)
            return result

    monkeypatch.setattr(native_module, "AsyncResidentJournal", Partial)
    bound = NativeJournalContract.bind(native_module, history_delta=True, async_mode=True, require_archive_lane=True)
    with pytest.raises(RuntimeError, match="native journal method unavailable: submit_archive_inventory"):
        bound.open(tmp_path, read_only=True)
    assert len(receipts) == 1 and receipts[0][0] == 0


def test_actual_native_runtime_app_consumes_one_admitted_persistence_bundle(native_module, tmp_path, monkeypatch):
    from tests.legacy_host.service import compose_runtime
    from pal.core import native_backend
    from tests.legacy_runtime_app import PalRuntimeApp
    from pal.wizard import WizardService

    clear_pilots(monkeypatch)

    async def run():
        wizard = WizardService()
        provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
        selection = NativeStartupSelection.select(provisioned.registration.runtime.runtime_root)
        bundle = selection.persistence
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True, _native_startup=selection)
        app = None
        try:
            assert handle.native_persistence is bundle
            assert handle.core.context.prompt_layout is selection.prompt_layout
            assert handle.native_profile is selection.profile
            def unexpected(*args):
                pytest.fail("runtime app reloaded a native persistence constructor")
            monkeypatch.setattr(native_backend, "load_native_extension", unexpected)
            for field in ("AsyncResidentJournal", "ResidentManifest", "ReplyStream", "ArchiveOutbox",
                          "plan_archive_reconciliation", "probe_archive_range", "archive_outbox_inventory"):
                monkeypatch.setattr(native_module, field, None)
            app = PalRuntimeApp(handle)
            assert app._native_manifest is bundle.manifest
            assert app.history._streams is bundle.reply_stream
            assert app.history.archives._planner is bundle.archive_planner
            assert app.history.archives._range_writer is bundle.archive_range_writer
            assert app.history.archives._outbox is bundle.archive_outbox
            assert isinstance(app.history.store, NativeMappedJournalStore)
            assert app.history.store is app.history.native_history_store is app.history.native_async_store
            assert app.history.store.archive_lane_enabled
        finally:
            if app is not None:
                app.history.store.close()
            await handle.stop_async()

    asyncio.run(run())


@pytest.mark.parametrize("existing_database", [False, True])
@pytest.mark.parametrize("field,diagnostic", [
    ("HISTORY_PAYLOAD_ENABLED", "requires the complete history cut and payload contract"),
    ("HISTORY_CONVERSATION_STAMPS_ENABLED", "conversation stamp owner contract unavailable"),
    ("MODEL_SETTINGS_STORE_ENABLED", "model data contract unavailable: settings_store"),
    ("MODEL_CACHE_CONFIGURATION_ENABLED", "model data contract unavailable: cache_configuration"),
    ("RESIDENT_IDENTITY_ENABLED", "native resident identity owner unavailable"),
    ("ARTIFACT_READ_REPOSITORY_ENABLED", "native artifact metadata read contract unavailable"),
    ("ARTIFACT_WRITE_REPOSITORY_ENABLED", "native artifact metadata mutation contract unavailable"),
    ("RUNTIME_CONFIG_OWNER_ENABLED", "native runtime configuration owner contract unavailable"),
    ("CONTROL_LEXER_ENABLED", "native human-control lexer unavailable"),
    ("CONTROL_ROUTES_ENABLED", "native human-control routes unavailable"),
    ("PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED", "memory metadata owner contract unavailable"),
    ("MEMORY_FENCE_RECOVERY_ENABLED", "native memory fence recovery contract unavailable"),
    ("MEMORY_CATALOGUE_INIT_ENABLED", "native memory catalogue initialization contract unavailable"),
    ("MEMORY_CATALOGUE_METADATA_ENABLED", "native memory catalogue metadata contract unavailable"),
    ("MEMORY_SWAP_STORE_ENABLED", "native memory swap store contract unavailable"),
    ("MEMORY_GENERATION_IMPORT_ENABLED", "native memory generation import contract unavailable"),
    ("MEMORY_GENERATION_DATA_ENABLED", "native memory generation data contract unavailable"),
    ("MEMORY_GENERATION_LIFECYCLE_ENABLED", "native memory generation lifecycle contract unavailable"),
    ("MEMORY_SWAP_PRECOMMIT_ENABLED", "native memory swap prepublication contract unavailable"),
    ("MEMORY_GENERATION_RETENTION_ENABLED", "native memory generation retention contract unavailable"),
    ("MEMORY_REVISION_ARCHIVE_ENABLED", "native memory revision archive contract unavailable"),
    ("MEMORY_GENERATION_REINDEX_ENABLED", "native memory generation reindex contract unavailable"),
    ("MODEL_SERVICE_ENABLED", "requires the complete model service declaration"),
])
def test_public_startup_rejects_incomplete_data_owners_before_provisioning(
        native_module, tmp_path, monkeypatch, existing_database, field, diagnostic):
    from tests.legacy_host.runtime_app import open_runtime
    from pal.wizard import WizardService

    clear_pilots(monkeypatch)
    root = tmp_path / "runtime"
    if existing_database:
        root.mkdir()
        (root / "pal.sqlite3").write_bytes(b"existing database sentinel")
    monkeypatch.setattr(native_module, field, 0)

    def unexpected(*args, **kwargs):
        pytest.fail("provisioning entered without required native data ABI")

    monkeypatch.setattr(WizardService, "provision_runtime", unexpected)
    monkeypatch.setattr(WizardService, "provision_stub_runtime", unexpected)
    with pytest.raises(RuntimeError, match=diagnostic):
        open_runtime(root, native_core=True)
    if existing_database:
        assert list(root.iterdir()) == [root / "pal.sqlite3"]
        assert (root / "pal.sqlite3").read_bytes() == b"existing database sentinel"
    else:
        assert not root.exists()


def test_open_runtime_selects_and_binds_data_owners_only_once(native_module, tmp_path, monkeypatch):
    from tests.legacy_host import native_startup
    from tests.legacy_host.native_history import NativeHistoryBindings
    from tests.legacy_host.native_passive import NativePassiveOwners
    from pal.llm.native_model_service import NativeModelDataContract, NativeModelHost
    from tests.legacy_host.runtime_app import open_runtime

    clear_pilots(monkeypatch)
    selected = []
    host_contracts = []
    original = NativeStartupSelection.select
    construct_host = NativeModelHost.__init__

    def unexpected(*args, **kwargs):
        pytest.fail("composition selected an already admitted startup owner again")

    def observe(root):
        selection = original(root)
        selected.append(selection)
        assert not root.exists()
        monkeypatch.setattr(native_startup, "observe_native_default", unexpected)
        monkeypatch.setattr(NativeHistoryBindings, "bind", staticmethod(unexpected))
        monkeypatch.setattr(NativeModelDataContract, "bind", staticmethod(unexpected))
        monkeypatch.setattr(NativePassiveOwners, "bind", staticmethod(unexpected))
        # Actual identity construction occurs only after provisioning,
        # through the captured constructor and not this mutable declaration.
        monkeypatch.setattr(native_module, "ResidentIdentity", None)
        monkeypatch.setattr(native_module, "RESIDENT_IDENTITY_ENABLED", 0)
        monkeypatch.setattr(native_module, "RuntimeConfiguration", None)
        monkeypatch.setattr(native_module, "ArtifactReadRepository", None)
        monkeypatch.setattr(native_module, "ArtifactWriteRepository", None)
        for field in ("is_control_candidate", "lex_control_text", "lex_explicit_control", "HumanControlRoutes"):
            monkeypatch.setattr(native_module, field, None)
        return selection

    def capture_host(self, module, **kwargs):
        host_contracts.append(kwargs["data_contract"])
        construct_host(self, module, **kwargs)

    monkeypatch.setattr(NativeStartupSelection, "select", staticmethod(observe))
    monkeypatch.setattr(NativeModelHost, "__init__", capture_host)

    async def run():
        handle = open_runtime(tmp_path / "runtime", native_core=True)
        try:
            assert len(selected) == 1
            selection = selected[0]
            assert handle.native_profile is selection.profile
            assert handle.native_persistence is selection.persistence
            assert handle.core.context.prompt_layout is selection.prompt_layout
            assert handle.native_configuration is selection.passive.configuration
            assert handle.plugin_host.services["artifact_repository_factory"] is selection.passive.artifact_repository_factory
            assert handle.core.context.port_registry.get("artifact:artifact") is not None, handle.plugin_host._record("artifact").last_error
            artifact_repo = handle.core.context.require_port("artifact:artifact").repository
            assert artifact_repo._owner.status()[0] == 0 and artifact_repo._writer.status()[0] == 0
            assert handle.core.context.port_registry is selection.passive.ports
            assert handle.core.context.module_registry is selection.passive.modules
            assert handle.channel_runtime.native_user_route is selection.passive.user_route
            assert handle.core.context.native_control_routes is selection.passive.control_routes
            assert handle.control_plane.lexer is selection.passive.control_lexer
            assert selection.passive.control_lexer.candidate("/model", False)
            assert selection.passive.control_lexer.text("/model")[0] == "model"
            assert handle.identity_service.get_persona() is not None
            assert handle.memory_service.l1_store.turns is selection.history.turns
            assert handle.memory_service.history_owner_factory is selection.history.history_owner_factory
            assert handle.core.context.module_registry.require(
                "memory").runtime_state_port.native_checkpoint_metadata is selection.history.checkpoint_metadata
            assert len(host_contracts) == 1 and host_contracts[0] is selection.model_data
            assert selection.model_data.required
        finally:
            await handle.stop_async()

    asyncio.run(run())


def test_passive_archive_bindings_keep_exact_readers(native_module, tmp_path, monkeypatch):
    clear_pilots(monkeypatch)
    bundle = NativeStartupSelection.select(tmp_path).persistence
    expected = bundle.archive_range_writer._probe("2000-01-01")
    assert bundle.archive_outbox.inventory() == ()
    assert bundle.archive_planner.plan_admitted("fixture", set(), frozenset(), ()) == ()
    for field in ("plan_archive_reconciliation", "probe_archive_range", "archive_outbox_inventory",
                  "ArchiveOutbox", "validate_resident_header", "ResidentSnapshotTransaction"):
        monkeypatch.setattr(native_module, field, None)
    assert bundle.archive_range_writer._probe("2000-01-01") == expected
    assert bundle.archive_outbox.inventory() == ()
    assert bundle.archive_planner.plan_admitted("fixture", set(), frozenset(), ()) == ()
    assert not (tmp_path / "data").exists()
