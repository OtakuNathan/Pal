"""Default Native startup has one admitted persistence and Prompt boundary."""
import asyncio
from types import SimpleNamespace

import pytest

from pal.bootstrap.native_persistence import NativePersistenceBindings
from pal.bootstrap.native_startup import NativeStartupSelection
from pal.core.native_profile import _PILOTS, NativeCompositionProfile
from pal.memory.persistence.native_journal import NativeJournalContract, NativeMappedJournalStore
from tests.test_native_live_bridge import native_module  # noqa: F401


def clear_pilots(monkeypatch):
    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)


@pytest.mark.parametrize("existing_database", [False, True])
def test_unmigrated_legacy_refuses_before_provisioning(native_module, tmp_path, monkeypatch, existing_database):
    from pal.runtime_app import open_runtime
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
    from pal.bootstrap import compose_runtime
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
    from pal.bootstrap import compose_runtime
    from pal.core import native_backend
    from pal.runtime_app import PalRuntimeApp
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


def test_open_runtime_selects_and_binds_persistence_only_once(native_module, tmp_path, monkeypatch):
    from pal.bootstrap import service
    from pal.runtime_app import open_runtime

    clear_pilots(monkeypatch)
    selected = []
    original = NativeStartupSelection.select

    def observe(root):
        selection = original(root)
        selected.append(selection)
        return selection

    monkeypatch.setattr(NativeStartupSelection, "select", staticmethod(observe))

    def unexpected(*args):
        pytest.fail("composition selected the runtime profile a second time")

    monkeypatch.setattr(service, "select_native_profile", unexpected)

    async def run():
        handle = open_runtime(tmp_path / "runtime", native_core=True)
        try:
            assert len(selected) == 1
            assert handle.native_profile is selected[0].profile
            assert handle.native_persistence is selected[0].persistence
            assert handle.core.context.prompt_layout is selected[0].prompt_layout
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
