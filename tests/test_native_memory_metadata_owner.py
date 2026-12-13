"""Passive metadata owner/restore tests: neither generation nor execution."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from types import SimpleNamespace

import pytest

from pal.memory.contracts import CompactionReceipt
from pal.memory.metadata_state import NativeMemoryMetadataState
from pal.memory.native_checkpoint_metadata import NativeMemoryCheckpointMetadata
from pal.memory.runtime_state import MemoryRuntimeStatePort
from pal.memory.service import MemoryService
from tests.test_native_live_bridge import native_module


def record(identity="fixture"):
    return CompactionReceipt(identity, "installed", 1, 2, "summary", "source", "successor", 3,
                             ("old",), ("snapshot",), "pending", "time")


def test_native_owner_values_and_refusals(native_module):
    store = NativeMemoryMetadataState(native_module)
    owner = store._owner
    assert owner.read() == (0, "", 0, (), ())
    service = MemoryService(metadata_state=store)
    service.context_epoch = 7
    service.background_handoff_ids.update(("a", "中文", "a"))
    service.compaction_receipts["fixture"] = record()
    assert store.snapshot().context_epoch == 7
    assert store.snapshot().background_handoff_ids == {"a", "中文"}
    assert store.snapshot().compaction_receipts == {"fixture": record()}
    frozen = store.snapshot()
    frozen.compaction_receipts.clear()
    assert service.compaction_receipts == {"fixture": record()}
    prior = owner.read()
    with pytest.raises(ValueError, match="identity mismatch"):
        service.compaction_receipts["wrong"] = record()
    with pytest.raises(ValueError, match="refused"):
        service.background_handoff_ids.add("")
    with pytest.raises(ValueError, match="identity mismatch"):
        service.compaction_receipts.update({"new": record("new"), "wrong": record()})
    assert owner.read() == prior
    service.background_handoff_ids.difference_update(("a", "missing"))
    assert service.background_handoff_ids == {"中文"}
    del service.compaction_receipts["fixture"]
    assert service.compaction_receipts == {}
    assert store.snapshot().context_epoch == 7


def test_foreign_thread_refuses_without_mutating(native_module):
    owner = native_module.MemoryMetadataOwner(1)
    assert owner.replace((42, ("data",), (), None))[0] == 0
    with ThreadPoolExecutor(max_workers=1) as executor:
        assert executor.submit(owner.read).result()[0] == 10
        assert executor.submit(owner.replace, (99, (), (), None)).result()[0] == 10
        assert executor.submit(owner.apply, (1, (99, (), (), None), "")).result()[0] == 10
    assert owner.read() == (0, "", 42, ("data",), ())
    assert native_module.MemoryMetadataOwner(2).read()[0] == 7


def test_restore_prepares_native_candidate_without_mutating_live_state(native_module, monkeypatch):
    state = NativeMemoryMetadataState(native_module)
    service = MemoryService(metadata_state=state, l2_store=None)
    service.context_epoch = 11
    service.compaction_receipts["fixture"] = record()
    service.background_handoff_ids.add("old")
    codec = NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=True)
    port = MemoryRuntimeStatePort(service, native_checkpoint_metadata=codec)
    previous = port.snapshot_state()
    payload = {**previous, "context_epoch": 12, "background_handoff_ids": ["new"]}
    def forbidden(*args, **kwargs):
        pytest.fail("native recovery exported or re-authored metadata DTOs")

    with monkeypatch.context() as patch:
        patch.setattr(codec, "decode", forbidden)
        patch.setattr(NativeMemoryMetadataState, "with_snapshot", forbidden)
        patch.setattr(NativeMemoryMetadataState, "_replace", forbidden)
        bad = {**payload, "context_epoch": -1}
        with pytest.raises(ValueError, match="context_epoch is invalid"):
            port.prepare_restore_state(bad)
        assert state.snapshot().context_epoch == 11 and service.metadata_state is state
        bad = {**payload, "l2_entries": [{"entry_id": "", "payload": {}}]}
        with pytest.raises(ValueError, match="retired projection l2_entries"):
            port.prepare_restore_state(bad)
        assert state.snapshot().context_epoch == 11 and service.metadata_state is state
        prepared = port.prepare_restore_state(payload)
    assert prepared.metadata_state is not state
    assert service.metadata_state is state
    assert state.snapshot().context_epoch == 11
    assert prepared.context_epoch == 12
    assert prepared.background_handoff_ids == {"new"}
    port.install_prepared_state(prepared)
    assert service.metadata_state is prepared.metadata_state
    assert service.context_epoch == 12 and service.background_handoff_ids == {"new"}
    assert state.snapshot().background_handoff_ids == {"old"}
    assert port.snapshot_state()["compaction_receipts"] == previous["compaction_receipts"]

    import os
    if legacy_root := os.environ.get("PAL_NATIVE_COLD_HISTORY_LEGACY_ROOT"):
        import json
        import subprocess
        import sys
        from pathlib import Path
        legacy = Path(legacy_root).resolve()
        program = """
import json, sys
from pathlib import Path
from pal.memory import runtime_state
from pal.memory.service import MemoryService
assert Path(runtime_state.__file__).resolve().is_relative_to(Path(sys.argv[1]) / "src")
port = runtime_state.MemoryRuntimeStatePort(MemoryService())
port.install_prepared_state(port.prepare_restore_state(json.load(sys.stdin)))
value = port.snapshot_state()
print(json.dumps({key: value[key] for key in ("context_epoch", "background_handoff_ids", "compaction_receipts")}))
"""
        oracle = subprocess.run([sys.executable, "-c", program, str(legacy)], cwd=legacy,
            env={**os.environ, "PYTHONPATH": os.pathsep.join((str(legacy / "src"), str(legacy)))},
            input=json.dumps(payload), text=True, capture_output=True, check=True, timeout=10)
        current = port.snapshot_state()
        assert json.loads(oracle.stdout) == {key: current[key] for key in (
            "context_epoch", "background_handoff_ids", "compaction_receipts")}


def test_native_metadata_owner_does_not_fall_back():
    with pytest.raises(RuntimeError, match="owner contract unavailable"):
        NativeMemoryMetadataState(SimpleNamespace())


def test_native_bootstrap_binds_metadata_owner_without_starting_runtime(native_module, tmp_path, monkeypatch):
    import asyncio

    from tests.legacy_host.service import compose_runtime
    from tests.legacy_host.native_profile import _PILOTS
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)
    async def run():
        wizard = WizardService()
        provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True)
        try:
            service = handle.memory_service
            assert isinstance(service.metadata_state, NativeMemoryMetadataState)
            assert service.metadata_state.snapshot().context_epoch == 0
            service.context_epoch = 3
            port = handle.core.context.module_registry.modules["memory"].runtime_state_port
            assert port is not None
            assert port.snapshot_state()["context_epoch"] == 3
        finally:
            await handle.stop_async()
    asyncio.run(run())


def test_native_mutations_do_not_recreate_the_owner_ledger(native_module, monkeypatch):
    store = NativeMemoryMetadataState(native_module)
    store.epoch = 11
    store.receipts["first"] = record("first")
    store.handoffs.add("old")

    def forbidden(*args, **kwargs):
        pytest.fail("scoped metadata edit exported or replaced the whole ledger")

    with monkeypatch.context() as patch:
        patch.setattr(store, "snapshot", forbidden)
        patch.setattr(store, "_replace", forbidden)
        store.epoch = 12
        store.receipts.update({"first": record("first"), "second": record("second")})
        store.receipts["third"] = record("third")
        del store.receipts["second"]
        with pytest.raises(KeyError, match="missing"):
            del store.receipts["missing"]
        store.handoffs.update(("new", "中文"), ("old",))
        store.handoffs.difference_update(("old", "missing"))
        store.handoffs.discard("")
    assert store.snapshot().context_epoch == 12
    assert store.snapshot().background_handoff_ids == {"new", "中文"}
    assert list(store.snapshot().compaction_receipts) == ["first", "third"]
    with monkeypatch.context() as patch:
        patch.setattr(store, "snapshot", forbidden)
        store.receipts.clear()
        store.set_receipts({"fourth": record("fourth")})
        store.handoffs.clear()
        store.set_handoffs(("only", "only"))
    assert store.snapshot().compaction_receipts == {"fourth": record("fourth")}
    assert store.snapshot().background_handoff_ids == {"only"}
    assert store.snapshot().context_epoch == 12


def test_native_mutation_refusal_is_all_or_nothing(native_module):
    from dataclasses import replace
    from pal.memory.native_checkpoint_metadata import NativeMemoryCheckpointMetadata

    store = NativeMemoryMetadataState(native_module)
    store.epoch = 17
    store.receipts["first"] = record("first")
    store.handoffs.add("old")
    owner = store._owner
    prior = owner.read()
    bad = replace(record("bad"), cleanup_status="invalid")
    with pytest.raises(ValueError, match="refused"):
        store.receipts.update({"valid": record("valid"), "bad": bad})
    with pytest.raises(ValueError, match="refused"):
        store.handoffs.update(("new", ""))
    query = NativeMemoryCheckpointMetadata.write_query(99, (), (record("new"),))
    assert owner.apply((3, query, ""))[:2] == (7, "mutation")
    query = NativeMemoryCheckpointMetadata.write_query(0, (), (record("duplicate"), record("duplicate")))
    assert owner.apply((3, query, ""))[0] == 8
    assert owner.read() == prior

def test_native_restore_typed_refusals_and_normalization(native_module):
    from pal.memory.persistence.journal_wire import _pack_native

    owner = native_module.MemoryMetadataOwner(1)
    codec = NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=True)
    payload = codec.encode_payload(codec.write_query(19, ("b", "a", "b"), (record(),)))
    # Both variants keep the prior schema semantics; the success receipt
    # carries status only, not the imported ledger.
    assert owner.restore_retired(_pack_native(payload)) == (0, "", 0, (), ())
    committed = owner.read()
    assert committed[2:4] == (19, ("a", "b"))
    assert owner.restore_retired(b"\xc1")[0] == 1
    bad = {**payload, "compaction_receipts": {"wrong": payload["compaction_receipts"]["fixture"]}}
    assert owner.restore_retired(_pack_native(bad))[0] == 8
    with ThreadPoolExecutor(max_workers=1) as executor:
        assert executor.submit(owner.restore_retired, _pack_native(payload)).result()[0] == 10
    assert owner.read() == committed
    assert native_module.MemoryMetadataOwner(2).restore_retired(_pack_native(payload))[0] == 7
    assert owner.restore(_pack_native({**payload, "l2_entries": False}))[0] == 0
    assert owner.restore_retired(_pack_native({**payload, "l2_entries": False}))[0] == 9
    assert owner.read() == committed


def test_native_checkpoint_capture_owns_detached_values(native_module):
    state = NativeMemoryMetadataState(native_module)
    state.epoch = 19
    state.receipts["fixture"] = record()
    state.handoffs.update(("b", "a"))
    codec = NativeMemoryCheckpointMetadata(native_module)
    root = (("incarnation", "cut", 1, 2, 3, 4), ("run", "running"))
    captured = state.capture_checkpoint(root)
    original = codec.encode_payload(captured)
    assert captured.history_incarnation == "incarnation"
    assert original["context_epoch"] == 19 and original["history_root"]["incarnation"] == "incarnation"
    assert original["background_handoff_ids"] == ["a", "b"]
    with ThreadPoolExecutor(max_workers=1) as executor:
        assert executor.submit(state._owner.capture, None).result() == (10, "", None, None)
    assert native_module.MemoryMetadataOwner(2).capture(None) == (7, "owner_version", None, None)
    state.epoch = 20
    state.receipts.clear()
    state.handoffs.clear()
    assert codec.encode_payload(captured) == original
    assert state.capture_checkpoint(None).history_incarnation is None
    del state
    assert codec.encode_payload(captured) == original
