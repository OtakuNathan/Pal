"""Read-only, exact producer lineage observation; no role or tool execution."""
from __future__ import annotations

import asyncio
from contextlib import closing
import json
import logging
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import threading

import pytest

from pal.bunshin.config import bunshin_db_path
from pal.bunshin.contracts import AggregateSnapshot, AggregateType
from pal.bunshin.memory_source import (
    NativeMemoryProposalSourceGuard, PortableMemoryProposalSourceGuard, SourceCode, SourceStage,
)
from pal.bunshin.paths import bunshin_archive_cutover_marker
from pal.bunshin.repository import BunshinRepository
from tests.test_native_live_bridge import native_module  # noqa: F401


def seed(repo: BunshinRepository) -> None:
    repo.database.ensure_schema()
    stamp = "2025-01-01T00:00:00+00:00"
    with repo.database.write_connection() as connection:
        for snapshot in (
            AggregateSnapshot(AggregateType.WORKFLOW, "workflow", "workflow", "ACTIVE", 1,
                              {"task_id": "task", "execution_epoch_id": "epoch", "opaque": 10**100}, stamp, stamp),
            AggregateSnapshot(AggregateType.DAG_NODE_RUN, "node", "workflow", "ACCEPTED", 1,
                              {"epoch_id": "epoch", "opaque": 10**100}, stamp, stamp),
        ):
            repo.snapshots.write_snapshot_locked(connection, None, snapshot)


def source(**deps):
    return {"workflow_id": "workflow", "task_id": "task",
            "source_dependencies": deps or {"epoch_id": "epoch", "node_run_id": "node", "requires_accepted": True},
            "opaque": {"wide": 10**100, "text": "记录🌈"}}


@pytest.fixture
def guard(native_module, tmp_path):
    if getattr(native_module, "ROLE_MEMORY_SOURCE_ENABLED", 0) != 1:
        pytest.skip("native role memory source validation image not supplied")
    repo = BunshinRepository(tmp_path)
    seed(repo)
    owner = NativeMemoryProposalSourceGuard(native_module, tmp_path, logging.getLogger(__name__))
    return repo, owner


def update(repo, kind, **values):
    fields = ", ".join(f"{key}=?" for key in values)
    with repo.database.write_connection() as connection:
        connection.execute(f"UPDATE bunshin_aggregate_snapshots SET {fields} WHERE aggregate_type=?",
                           (*values.values(), kind))


def test_native_role_memory_source_matches_canonical_portable_read(guard):
    repo, owner = guard
    portable = PortableMemoryProposalSourceGuard(repo.snapshots)
    valid = source()
    no_node = {**valid, "source_dependencies": {}}
    cases = [valid, no_node, {**valid, "task_id": "other"}, {**valid, "workflow_id": "absent"},
             source(epoch_id="other", node_run_id="node"), source(node_run_id="absent")]
    for item in cases:
        assert owner.validate(item) is portable.validate(item)
    with repo.database.read_connection() as connection:
        before = [tuple(row) for row in connection.execute("SELECT * FROM bunshin_aggregate_snapshots ORDER BY aggregate_type")]
    for state in ("STALE", "SUPERSEDED", "CANCELLED", "READY", "ACCEPTED"):
        update(repo, "dag_node_run", state=state)
        for item in (valid, source(epoch_id="epoch", node_run_id="node", requires_accepted=False)):
            assert owner.validate(item) is portable.validate(item)
    with repo.database.read_connection() as connection:
        after = [tuple(row) for row in connection.execute("SELECT * FROM bunshin_aggregate_snapshots ORDER BY aggregate_type")]
    assert after == before  # the fixture restored the initial state; reads never wrote
    assert owner.observe(valid).code is SourceCode.VALID


@pytest.mark.parametrize("kind,values,expected", [
    ("workflow", {"payload_json": '{"task_id":"other","execution_epoch_id":"epoch"}'}, SourceCode.WORKFLOW_MISMATCH),
    ("workflow", {"payload_json": '{"task_id":"task","execution_epoch_id":"successor"}'}, SourceCode.WORKFLOW_MISMATCH),
    ("dag_node_run", {"workflow_id": "other"}, SourceCode.NODE_MISMATCH),
    ("dag_node_run", {"payload_json": '{"epoch_id":"other"}'}, SourceCode.NODE_MISMATCH),
    ("dag_node_run", {"state": "STALE"}, SourceCode.STALE_NODE),
    ("dag_node_run", {"state": "SUPERSEDED"}, SourceCode.STALE_NODE),
    ("dag_node_run", {"state": "CANCELLED"}, SourceCode.STALE_NODE),
    ("dag_node_run", {"state": "READY"}, SourceCode.STALE_NODE),
    ("workflow", {"payload_json": "[]"}, SourceCode.MALFORMED_ROW),
    ("workflow", {"payload_json": '{"task_id":"task","task_id":"task","execution_epoch_id":"epoch"}'}, SourceCode.MALFORMED_ROW),
    ("dag_node_run", {"version": 0}, SourceCode.MALFORMED_ROW),
])
def test_native_role_memory_source_exact_typed_refusal(guard, kind, values, expected):
    repo, owner = guard
    update(repo, kind, **values)
    result = owner.observe(source())
    assert result.code is expected
    assert result.stage is (SourceStage.WORKFLOW if kind == "workflow" else SourceStage.NODE)


@pytest.mark.parametrize("changes", [
    {"workflow_id": ""}, {"task_id": None}, {"source_dependencies": None}, {"source_dependencies": []},
    {"source_dependencies": {"requires_accepted": "true"}},
    {"source_dependencies": {"requires_accepted": True}},
    {"source_dependencies": {"node_run_id": 7}},
    {"source_dependencies": {"epoch_id": True}},
])
def test_native_role_memory_source_refuses_noncanonical_source(guard, changes):
    _, owner = guard
    assert owner.observe({**source(), **changes}).code is SourceCode.INVALID_SOURCE


def test_native_role_memory_source_refuses_cutover_and_unsupported_schema(guard, tmp_path):
    repo, owner = guard
    marker = bunshin_archive_cutover_marker(tmp_path)
    marker.write_text("{}")
    try:
        assert owner.observe(source()).code is SourceCode.CUTOVER_PENDING
        assert not owner.validate(source())
    finally:
        marker.unlink()
    marker.symlink_to(tmp_path / "missing-marker-target")
    try:
        assert owner.observe(source()).code is SourceCode.CUTOVER_PENDING
    finally:
        marker.unlink()
    assert owner.validate(source())
    with repo.database.write_connection() as connection:
        connection.execute("UPDATE bunshin_schema_meta SET schema_value='31' WHERE schema_key='schema_version'")
    assert owner.observe(source()).code is SourceCode.SCHEMA
    with repo.database.write_connection() as connection:
        connection.execute("UPDATE bunshin_schema_meta SET schema_value='32' WHERE schema_key='schema_version'")
        connection.execute("CREATE TABLE bunshin_v2_schema_meta(schema_key TEXT, schema_value TEXT)")
    assert owner.observe(source()).code is SourceCode.SCHEMA
    with repo.database.write_connection() as connection:
        connection.execute("DROP TABLE bunshin_v2_schema_meta")
    assert owner.validate(source())


def test_native_role_memory_source_missing_or_substituted_store_refuses(native_module, guard, tmp_path):
    _, owner = guard
    missing = tmp_path / "missing"
    missing_guard = NativeMemoryProposalSourceGuard(native_module, missing, logging.getLogger(__name__))
    assert missing_guard.observe(source()).code is SourceCode.STORAGE
    assert not missing.exists()
    db = bunshin_db_path(tmp_path)
    saved = db.with_suffix(".saved")
    db.rename(saved)
    db.symlink_to(saved)
    try:
        assert owner.observe(source()).code is SourceCode.STORAGE
    finally:
        db.unlink()
        saved.rename(db)
    assert owner.validate(source())


def test_native_role_memory_source_storage_busy_is_typed_refusal(native_module, tmp_path):
    # Independent rollback-journal storage fault fixture. The real schema
    # fixture uses WAL, where an ordinary writer need not block readers.
    path = bunshin_db_path(tmp_path)
    path.parent.mkdir(parents=True)
    owner = NativeMemoryProposalSourceGuard(native_module, tmp_path, logging.getLogger(__name__))
    with closing(sqlite3.connect(path, isolation_level=None)) as connection:
        connection.executescript("""
            CREATE TABLE bunshin_schema_meta(schema_key TEXT PRIMARY KEY, schema_value TEXT);
            INSERT INTO bunshin_schema_meta VALUES ('schema_version','32');
            CREATE TABLE bunshin_aggregate_snapshots(
                aggregate_type TEXT, aggregate_id TEXT, workflow_id TEXT,
                state TEXT, version INTEGER, payload_json TEXT,
                PRIMARY KEY(aggregate_type,aggregate_id));
            INSERT INTO bunshin_aggregate_snapshots VALUES
                ('workflow','workflow','workflow','ACTIVE',1,'{"task_id":"task","execution_epoch_id":"epoch"}'),
                ('dag_node_run','node','workflow','ACCEPTED',1,'{"epoch_id":"epoch"}');
        """)
        assert connection.execute("PRAGMA journal_mode").fetchone()[0] == "delete"
        assert owner.validate(source())
        connection.execute("BEGIN EXCLUSIVE")
        try:
            receipt = owner.observe(source())
            assert receipt.code is SourceCode.STORAGE
            assert receipt.sqlite_code in (sqlite3.SQLITE_BUSY, sqlite3.SQLITE_LOCKED)
        finally:
            connection.execute("ROLLBACK")
    assert owner.validate(source())


def test_native_role_memory_source_reads_one_committed_snapshot(guard, tmp_path):
    repo, owner = guard
    # Neither committed pair supports the requested source. A split read
    # of workflow E from A and node E from B would falsely admit it.
    with repo.database.write_connection() as connection:
        connection.execute("UPDATE bunshin_aggregate_snapshots SET payload_json=? WHERE aggregate_type='dag_node_run'",
                           ('{"epoch_id":"other"}',))
    started = threading.Event()
    errors = []

    def writer():
        try:
            with closing(sqlite3.connect(bunshin_db_path(tmp_path), timeout=5)) as connection:
                started.set()
                for i in range(120):
                    workflow_epoch, node_epoch = ("epoch", "other") if i % 2 else ("other", "epoch")
                    with connection:
                        connection.execute("UPDATE bunshin_aggregate_snapshots SET payload_json=? WHERE aggregate_type='workflow'",
                                           (json.dumps({"task_id": "task", "execution_epoch_id": workflow_epoch}),))
                        connection.execute("UPDATE bunshin_aggregate_snapshots SET payload_json=? WHERE aggregate_type='dag_node_run'",
                                           (json.dumps({"epoch_id": node_epoch}),))
        except Exception as error:
            errors.append(error)
            started.set()

    thread = threading.Thread(target=writer)
    thread.start()
    try:
        assert started.wait(5)
        for _ in range(120):
            assert owner.observe(source()).code in (SourceCode.WORKFLOW_MISMATCH, SourceCode.NODE_MISMATCH, SourceCode.STORAGE)
    finally:
        thread.join(10)
    assert not thread.is_alive() and not errors


def test_native_role_memory_source_driver_and_portal_agree(guard, tmp_path):
    _, owner = guard
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("direct native build not supplied")
    binary = Path(build) / "native_role_memory_source_driver"
    for item in (source(), {**source(), "task_id": "other"}, source(node_run_id="absent")):
        result = subprocess.run([str(binary), str(tmp_path)], input=json.dumps(item), text=True, capture_output=True, check=True)
        observed = owner.observe(item)
        assert json.loads(result.stdout) == {"code": int(observed.code), "stage": int(observed.stage),
                                            "sqlite": observed.sqlite_code, "system": observed.system_code}


def test_selected_manager_source_rpc_never_reads_portable_snapshots(native_module, tmp_path, monkeypatch):
    from pal.bunshin.manager import BunshinManager
    from pal.bunshin.llm_semantic_proxy import NativeSemanticBroker

    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    from types import SimpleNamespace
    from pal.llm.usage import LLMUsageLedger
    # This fixture isolates the checkpoint/review owner from model construction.
    monkeypatch.setattr(NativeSemanticBroker, "from_runtime_root",
        classmethod(lambda cls, *args, **kwargs: SimpleNamespace(usage=LLMUsageLedger())))
    manager = BunshinManager(tmp_path, native_model_service=True)
    assert isinstance(manager.memory_source_guard, NativeMemoryProposalSourceGuard)
    repo = manager.workflow_service.repository
    seed(repo)

    def forbidden(*args, **kwargs):
        pytest.fail("Native Manager entered portable snapshot reader")

    monkeypatch.setattr(repo.snapshots, "read_snapshot", forbidden)
    assert asyncio.run(manager._call_method("validate_memory_proposal_source", {"source": source()})) == {"valid": True}
    update(repo, "dag_node_run", state="SUPERSEDED")
    assert asyncio.run(manager._call_method("validate_memory_proposal_source", {"source": source()})) == {"valid": False}


def test_selected_manager_refuses_missing_source_abi_before_bootstrap(native_module, monkeypatch, tmp_path):
    from types import SimpleNamespace
    from pal.bunshin.manager import BunshinManager, BunshinCatalogService

    module = SimpleNamespace(ROLE_CHECKPOINT_AUTH_ENABLED=native_module.ROLE_CHECKPOINT_AUTH_ENABLED,
                             RoleCheckpointAuthentication=native_module.RoleCheckpointAuthentication)
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: module)
    monkeypatch.setattr(BunshinCatalogService, "bootstrap", lambda *args: pytest.fail("bootstrap entered before source ABI admission"))
    with pytest.raises(RuntimeError, match="native memory proposal source validation unavailable"):
        BunshinManager(tmp_path, native_model_service=True)
    assert not list(tmp_path.iterdir())


def test_independent_legacy_memory_source_oracle(guard, tmp_path):
    _, owner = guard
    configured = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not configured:
        pytest.skip("independent pinned legacy tree required")
    legacy = Path(configured).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(legacy), "status", "--porcelain", "--", "src"], text=True).strip()
    # The old manager observes a separate private copy, not the Native store.
    clone = tmp_path / "legacy"
    path = bunshin_db_path(clone)
    path.parent.mkdir(parents=True)
    with closing(sqlite3.connect(bunshin_db_path(tmp_path))) as original, closing(sqlite3.connect(path)) as target:
        original.backup(target)
    cases = [source(), {**source(), "task_id": "other"}, source(epoch_id="other", node_run_id="node"),
             source(node_run_id="absent"), {**source(), "source_dependencies": {}}]
    code = """
import json,sys
from pathlib import Path
from types import SimpleNamespace
from pal.bunshin.manager import BunshinManager
from pal.bunshin.repository import BunshinRepository
root=Path(sys.argv[1]); repo=BunshinRepository(root)
manager=SimpleNamespace(workflow_service=SimpleNamespace(repository=repo))
print(json.dumps([BunshinManager._validate_memory_proposal_source(manager, x) for x in json.load(sys.stdin)]))
"""
    result = subprocess.run([sys.executable, "-c", code, str(clone)], cwd=legacy, text=True,
                            input=json.dumps(cases), capture_output=True, check=True,
                            env={**os.environ, "PYTHONPATH": str(legacy / "src")})
    assert [owner.validate(case) for case in cases] == json.loads(result.stdout)


@pytest.mark.parametrize("mode", ["valid", "stale", "missing", "malformed", "old-contract", "portable"])
def test_human_review_source_receipt_through_existing_local_sidecar(native_module, tmp_path, monkeypatch, mode):
    from pal.bunshin.ipc import start_manager_server, cleanup_manager_endpoint
    from pal.bunshin.manager import BunshinManager
    from pal.bunshin.llm_semantic_proxy import NativeSemanticBroker
    from pal.bunshin.native_memory_source_facade import review_source_facet

    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    from types import SimpleNamespace
    from pal.llm.usage import LLMUsageLedger
    # This fixture isolates the checkpoint/review owner from model construction.
    monkeypatch.setattr(NativeSemanticBroker, "from_runtime_root",
        classmethod(lambda cls, *args, **kwargs: SimpleNamespace(usage=LLMUsageLedger())))
    manager = BunshinManager(tmp_path, native_model_service=True)
    repo = manager.workflow_service.repository
    seed(repo)
    if mode == "portable":
        manager.memory_source_guard = PortableMemoryProposalSourceGuard(repo.snapshots)
    if mode == "stale":
        update(repo, "dag_node_run", state="SUPERSEDED")
    monkeypatch.setattr(repo.snapshots, "read_snapshot", lambda *a: pytest.fail("portable reader used"))
    raw = json.dumps(source(), ensure_ascii=False)
    original = manager._call_method
    seen = []

    async def call(method, params):
        assert method == "validate_memory_proposal_source_v1"
        assert params == {"source_json": raw}
        seen.append(params)
        if mode == "malformed":
            return {"contract": 1, "code": False, "stage": 5, "sqlite_code": 0, "system_code": 0}
        if mode == "old-contract":
            return {"valid": True}
        return await original(method, params)

    monkeypatch.setattr(manager, "_call_method", call)

    async def run():
        if mode == "missing":
            return await asyncio.to_thread(review_source_facet, str(tmp_path), raw)
        server, _ = await start_manager_server(tmp_path, manager._handle_client)
        try:
            return await asyncio.to_thread(review_source_facet, str(tmp_path), raw)
        finally:
            server.close()
            await server.wait_closed()
            await cleanup_manager_endpoint(tmp_path)

    receipt = asyncio.run(run())
    assert receipt[0] == (0 if mode == "valid" else 2 if mode == "stale" else 3)
    assert len(seen) == (0 if mode == "missing" else 1)
    assert "记录" not in receipt[1]
