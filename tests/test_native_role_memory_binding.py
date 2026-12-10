"""Read-only role Memory generation/provider admission without worker execution."""
from __future__ import annotations

from contextlib import closing
import os
from pathlib import Path
import sqlite3
import subprocess
import threading
from types import SimpleNamespace

import pytest

from pal.bunshin.runner_components import memory_runtime
from pal.memory import MemoryService
from pal.memory.native_generation_retention import (
    Extent, NativeGenerationRetentionError, NativeRoleMemoryBinding, Stage,
)
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def storage(tmp_path):
    store = MemoryStorage(tmp_path)
    assert store.create_initial() == "initial"
    assert store.pin("workflow") == "initial"
    return store


def test_native_role_memory_binding_keeps_retained_pin_and_provider(native_module, tmp_path, storage):
    from tests.test_native_generation_retention import _generation, _publish_head

    _generation(storage, "next")
    _publish_head(storage, "next")
    assert storage.current() == "next" and storage.pinned("workflow") == "initial"
    owner = NativeRoleMemoryBinding(native_module)
    before = storage.catalog_path.read_bytes()
    receipt = owner.observe(tmp_path, "workflow")
    assert (receipt.generation, receipt.provider, receipt.extent) == ("initial", "sqlite_vec_l3", Extent.NOT_APPLIED)
    assert storage.catalog_path.read_bytes() == before


@pytest.mark.parametrize("kind", ["missing", "released", "missing-binding", "collected", "unpublished", "invalid-provider"])
def test_native_role_memory_binding_refuses_incomplete_source(native_module, tmp_path, storage, kind):
    workflow = "missing" if kind == "missing" else "workflow"
    if kind == "released":
        storage.release(workflow)
    elif kind not in {"missing", "released"}:
        with storage.connection(write=True) as connection:
            if kind == "missing-binding":
                connection.execute("DELETE FROM generation_bindings WHERE generation_id='initial'")
            elif kind == "collected":
                connection.execute("UPDATE generations SET collected=1 WHERE generation_id='initial'")
            elif kind == "unpublished":
                connection.execute("UPDATE generations SET published_at=NULL WHERE generation_id='initial'")
            else:
                connection.execute("UPDATE generation_bindings SET provider_id='bad/provider' WHERE generation_id='initial'")
    before = storage.catalog_path.read_bytes()
    owner = NativeRoleMemoryBinding(native_module)
    with pytest.raises(NativeGenerationRetentionError) as raised:
        owner.observe(tmp_path, workflow)
    receipt = raised.value.receipt
    assert receipt.stage is Stage.READ and receipt.extent is Extent.NOT_APPLIED
    assert not receipt.generation and not receipt.provider
    assert storage.catalog_path.read_bytes() == before


def test_native_role_memory_binding_missing_store_is_not_provisioned(native_module, tmp_path):
    root = tmp_path / "absent"
    with pytest.raises(NativeGenerationRetentionError) as raised:
        NativeRoleMemoryBinding(native_module).observe(root, "workflow")
    assert raised.value.receipt.stage is Stage.OPEN and not root.exists()


def test_native_role_memory_binding_refuses_old_image():
    with pytest.raises(RuntimeError, match="native role memory binding contract unavailable"):
        NativeRoleMemoryBinding(SimpleNamespace(MEMORY_GENERATION_RETENTION_ENABLED=1))


def test_native_role_memory_binding_reads_one_committed_snapshot(native_module, tmp_path, storage):
    from tests.test_native_generation_retention import _generation, _publish_head
    _generation(storage, "next")
    _publish_head(storage, "next")
    with storage.connection(write=True) as connection:
        connection.execute("UPDATE generation_bindings SET provider_id='fixture_a' WHERE generation_id='initial'")
        connection.execute("UPDATE generation_bindings SET provider_id='fixture_b' WHERE generation_id='next'")
    stop = threading.Event()
    errors = []

    def writer():
        try:
            with closing(sqlite3.connect(storage.catalog_path, timeout=5)) as db:
                for i in range(60):
                    if stop.is_set():
                        break
                    selected = "next" if i % 2 else "initial"
                    with db:
                        db.execute("UPDATE workflow_pins SET generation_id=? WHERE workflow_id='workflow'", (selected,))
                        db.execute("UPDATE generation_bindings SET provider_id=? WHERE generation_id='initial'",
                                   ("wrong_a" if selected == "next" else "fixture_a",))
                        db.execute("UPDATE generation_bindings SET provider_id=? WHERE generation_id='next'",
                                   ("fixture_b" if selected == "next" else "wrong_b",))
        except BaseException as exc:
            errors.append(exc)

    thread = threading.Thread(target=writer)
    thread.start()
    try:
        owner = NativeRoleMemoryBinding(native_module)
        for _ in range(60):
            found = owner.observe(tmp_path, "workflow")
            assert (found.generation, found.provider) in {("initial", "fixture_a"), ("next", "fixture_b")}
    finally:
        stop.set()
        thread.join(timeout=10)
    assert not thread.is_alive() and not errors


@pytest.mark.parametrize("with_space", [False, True])
def test_actual_selected_role_memory_open_uses_native_binding_and_existing_read_lease(native_module, tmp_path, storage, monkeypatch, with_space):
    if with_space:
        from pal.memory.embedding import HashingEmbedder
        from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
        writer = SQLiteVecL3Plugin(MemoryService(), repository=storage.open(),
                                  embedding_provider=HashingEmbedder(dimension=24))
        writer.close()
    native = NativeRoleMemoryBinding(native_module)

    def forbidden(*args, **kwargs):
        pytest.fail("selected role used the portable pin/provider selector")

    monkeypatch.setattr(MemoryStorage, "pinned", forbidden)
    monkeypatch.setattr(MemoryStorage, "provider_for_generation", forbidden)
    role = memory_runtime.build_role_memory(tmp_path, service=MemoryService(), workflow_id="workflow", native_binding=native)
    try:
        assert role.provider.repository.generation_id == "initial"
        assert role.provider.provider_id == "sqlite_vec_l3"
        assert role.provider.read_only and role.provider.repository.read_only
        assert role.provider.repository.connection_lease is not None
    finally:
        role.close()


def test_native_role_memory_binding_release_during_open_refuses_and_joins_reader(native_module, tmp_path, storage, monkeypatch):
    native = NativeRoleMemoryBinding(native_module)
    original = MemoryStorage.open
    opened = []

    def open_then_release(self, generation_id, *, read_only=False):
        repo = original(self, generation_id, read_only=read_only)
        opened.append(repo)
        storage.release("workflow")
        return repo

    monkeypatch.setattr(MemoryStorage, "open", open_then_release)
    with pytest.raises(NativeGenerationRetentionError):
        memory_runtime.build_role_memory(tmp_path, service=MemoryService(), workflow_id="workflow", native_binding=native)
    assert len(opened) == 1 and opened[0].database.is_closed() and opened[0].connection_lease is None


@pytest.mark.parametrize("case", ["valid", "missing", "released", "malformed"])
def test_native_role_memory_binding_direct_and_portal_agree(native_module, tmp_path, storage, case):
    workflow = "absent" if case == "missing" else "workflow"
    if case == "released":
        storage.release(workflow)
    if case == "malformed":
        with storage.connection(write=True) as db:
            db.execute("DELETE FROM generation_bindings WHERE generation_id='initial'")
    configured = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not configured:
        pytest.skip("native direct build not supplied")
    binary = Path(configured) / "native_generation_retention_driver"
    args = [str(binary), "role-binding", str(tmp_path), workflow]
    if os.environ.get("PAL_NATIVE_ROLE_BINDING_MEMCHECK") == "1":
        args = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                "--errors-for-leak-kinds=definite,indirect,possible", *args]
    result = subprocess.run(args, capture_output=True, text=True, timeout=30)
    assert result.returncode == (0 if case == "valid" else 1), result.stderr
    wire = native_module.read_role_memory_binding(str(tmp_path), workflow)
    assert result.stdout.split() == [str(value) for value in wire if value != ""]



def test_selected_role_cold_composition_refuses_missing_binding_before_other_owners(tmp_path, monkeypatch):
    from pal.bunshin.ipc import BUNSHIN_NATIVE_MODEL_RPC_ENV
    from pal.bunshin.runner_components import runtime_build

    monkeypatch.setenv(BUNSHIN_NATIVE_MODEL_RPC_ENV, "1")
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: SimpleNamespace(MEMORY_GENERATION_RETENTION_ENABLED=1))
    monkeypatch.setattr(runtime_build, "PalV2Database", lambda *args, **kwargs: pytest.fail("cold binding failure entered runtime construction"))
    with pytest.raises(RuntimeError, match="native role memory binding contract unavailable"):
        runtime_build.build_slim_bunshin_runtime(
            tmp_path, llm_authority="manager_proxy", run_id="private-role-fixture", memory_workflow_id="workflow",
        )
    assert not list(tmp_path.iterdir())
