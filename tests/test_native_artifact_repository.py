"""Native resident artifact metadata mutations, with the existing private schema."""
from dataclasses import replace
from types import SimpleNamespace

import pytest

from pal.artifact.contracts import ArtifactHotState, ArtifactRecord, ArtifactRepresentation
from pal.artifact.native_repository import NativeArtifactRepository, NativeArtifactRepositoryFactory
from pal.artifact.repository import ArtifactRepository
from tests.test_native_artifact_read_repository import fixture_db, native_module  # noqa: F401


def test_native_mutations_match_existing_repository(native_module, fixture_db, monkeypatch):
    from pal.artifact import native_repository, repository

    monkeypatch.setattr(native_repository, "utc_now", lambda: "2025-01-01")
    monkeypatch.setattr(repository, "utc_now", lambda: "2025-01-01")
    native = NativeArtifactRepositoryFactory(native_module)(fixture_db.db_path)
    portable = ArtifactRepository()
    record = ArtifactRecord("row", "scope", "turn", "text", "local", "fixture.txt",
                            "opaque", "text/plain", 4, metadata={"large": 2**84, "text": "你好"})
    old = portable.upsert_record(record)
    assert native.upsert_record(record) == old
    monkeypatch.setattr(native_repository, "utc_now", lambda: "2025-01-02")
    monkeypatch.setattr(repository, "utc_now", lambda: "2025-01-02")
    changed = replace(record, summary="updated")
    saved = native.upsert_record(changed)
    assert saved == portable.upsert_record(changed)
    assert saved.created_at == "2025-01-01" and saved.updated_at == "2025-01-02"
    assert native.get_record("row") == portable.get_record("row")
    rep = ArtifactRepresentation("rep", "row", "text", {"page": 1}, "opaque", "text/plain",
                                 4, "你好", "example", metadata={"fixture": True})
    assert native.upsert_representation(rep) == portable.upsert_representation(rep)
    hot = ArtifactHotState("hot", "row", "scope", "2025-01-02", "2025-01-03", "2025-01-04", 1)
    assert native.upsert_hot_state(hot) == portable.upsert_hot_state(hot)
    assert native.upsert_hot_state(replace(hot, access_count=2)) == portable.get_hot_state("hot")
    assert native.delete_representations("row") == 1
    assert portable.list_representations("row") == ()
    assert native.delete_representations("row") == portable.delete_representations("row") == 0
    assert native.delete_hot_states("row") == 1
    assert portable.get_hot_state("hot") is None
    assert native.delete_hot_states("row") == portable.delete_hot_states("row") == 0

    for item in (replace(record, artifact_id="legacy", status="retired"),
                 replace(record, artifact_id="complete", status="retired", metadata={"managed_cleanup": "complete"})):
        native.upsert_record(item)
    assert native.migrate_legacy_pending_cleanup_records() == 1
    assert portable.get_record("legacy").status == "retiring"
    assert portable.get_record("complete").status == "retired"
    assert native.migrate_legacy_pending_cleanup_records() == portable.migrate_legacy_pending_cleanup_records() == 0


def test_native_mutation_refusal_retains_existing_row(native_module, fixture_db):
    repo = NativeArtifactRepository(native_module, fixture_db.db_path)
    record = ArtifactRecord("row", "scope", "turn", "text", "local", "fixture.txt", "", "text/plain", 0)
    saved = repo.upsert_record(record)
    fixture_db.peewee_db.execute_sql(
        "CREATE TRIGGER refuse_fixture BEFORE INSERT ON artifact_records BEGIN SELECT RAISE(ABORT,'fixture refused'); END")
    with pytest.raises(RuntimeError, match="extent=2"):
        repo.upsert_record(replace(record, summary="must not commit"))
    assert repo.get_record("row") == saved
    raw = native_module.ArtifactWriteRepository(2, str(fixture_db.db_path))
    assert raw.mutate(100, (), "")[0:4] == (1, 0, 0, 0)
    assert raw.mutate(0, ("bad",), "")[0:4] == (1, 0, 0, 0)
    assert repo.get_record("row") == saved


def test_selected_builtin_artifact_factory_recovers_and_ingests_fixture(native_module, fixture_db, monkeypatch):
    from pal.plugins.contracts import PluginBuildContext
    from pal.plugins_builtin.artifact import runtime

    root = fixture_db.db_path.parent
    factory = NativeArtifactRepositoryFactory(native_module)
    plugin = runtime.build_plugin(PluginBuildContext(root, services={
        "runtime_db_path": fixture_db.db_path, "artifact_repository_factory": factory,
    }))
    assert isinstance(plugin.repository, NativeArtifactRepository)
    managers = []

    def observe(context, manager):
        managers.append(manager)
        return manager

    monkeypatch.setattr(runtime, "register_with_core", observe)
    # No old ORM operation is allowed on this selected plugin's real lifecycle.
    with monkeypatch.context() as patch:
        for operation in ("upsert_record", "get_record", "list_records", "upsert_representation",
                          "list_pending_cleanup_records", "list_records_missing_hot_state",
                          "list_expired_hot_states", "migrate_legacy_pending_cleanup_records",
                          "get_hot_state", "upsert_hot_state"):
            patch.setattr(ArtifactRepository, operation, lambda *a, **kw: pytest.fail("selected plugin entered legacy ORM"))
        manager = plugin.start(SimpleNamespace(context=object()))
        source = root / "private-fixture.txt"
        source.write_text("ordinary user-supplied fixture", encoding="utf-8")
        ref = manager.register_ingested(source, scope_key="scope", turn_id="turn", source_channel="local")
        assert ref.status == "ready"
        assert manager.info(ref.artifact_id, "scope")["artifact"]["artifact_id"] == ref.artifact_id
        assert manager.repository.inspect_counts(scope_key="scope")["record_count"] == 1
        with pytest.raises(KeyError, match="artifact_not_found"):
            manager.info(ref.artifact_id, "other-scope")
    assert len(managers) == 1
    assert ArtifactRepository().get_record(ref.artifact_id).status == "ready"
    assert source.read_text() == "ordinary user-supplied fixture"


def test_artifact_contract_admission_does_not_create_missing_database(native_module, tmp_path):
    with pytest.raises(RuntimeError, match="mutation contract unavailable"):
        NativeArtifactRepositoryFactory(SimpleNamespace())
    path = tmp_path / "absent.sqlite3"
    with pytest.raises(RuntimeError, match="artifact metadata read refused"):
        NativeArtifactRepositoryFactory(native_module)(path)
    assert not path.exists()


def test_native_retirement_retains_debt_and_rejects_stale_receipts(native_module, fixture_db, monkeypatch):
    from pal.artifact import native_repository

    repo = NativeArtifactRepository(native_module, fixture_db.db_path)
    record = ArtifactRecord("row", "scope", "turn", "text", "local", "fixture.txt", "opaque", "text/plain", 4,
                            status="ready", metadata={"wide": 2**84})
    repo.upsert_record(record)
    rep = ArtifactRepresentation("rep", "row", "text", path="opaque")
    repo.upsert_representation(rep)
    hot = ArtifactHotState("hot", "row", "scope", "1", "2", "3")
    repo.upsert_hot_state(hot)
    times = iter(("4", "5", "6", "7", "8", "9", "10"))
    monkeypatch.setattr(native_repository, "utc_now", lambda: next(times))
    first = repo.prepare_retirement("row", reason="hot_ttl_expired", retired_at="4")
    assert first.first_retirement and first.record.status == "retiring"
    assert first.record.metadata == {"retired_at": "4", "retirement_reason": "hot_ttl_expired", "managed_cleanup": "pending"}
    assert first.record.original_path == "" and first.record.original_size_bytes == 0
    repo.settle_retirement(first, cleanup_error="fixture cleanup failed")
    pending = repo.get_record("row")
    assert pending.status == "retiring" and pending.metadata["cleanup_error"] == "fixture cleanup failed"
    assert repo.get_representation("rep") is not None and repo.get_hot_state("hot") == hot
    with pytest.raises(RuntimeError, match="extent=2"):
        repo.settle_retirement(first)
    retry = repo.prepare_retirement("row", reason="new reason", retired_at="7")
    assert not retry.first_retirement and retry.record.metadata["retirement_reason"] == "hot_ttl_expired"
    fixture_db.peewee_db.execute_sql(
        "CREATE TRIGGER refuse_fixture BEFORE INSERT ON artifact_records BEGIN SELECT RAISE(ABORT,'fixture refused'); END")
    with pytest.raises(RuntimeError, match="extent=2"):
        repo.settle_retirement(retry)
    assert repo.get_record("row") == retry.record
    assert repo.get_representation("rep") is not None and repo.get_hot_state("hot") == hot
    fixture_db.peewee_db.execute_sql("DROP TRIGGER refuse_fixture")
    repo.settle_retirement(retry)
    retired = repo.get_record("row")
    assert retired.status == "retired" and retired.metadata["managed_cleanup"] == "complete"
    assert "cleanup_error" not in retired.metadata
    assert repo.get_representation("rep") is None and repo.get_hot_state("hot") is None
    with pytest.raises(RuntimeError, match="extent=2"):
        repo.settle_retirement(retry)


def test_actual_artifact_facade_retries_native_cleanup_debt(native_module, fixture_db, monkeypatch):
    from datetime import datetime, timedelta, timezone
    from pal.artifact.service import ArtifactManager

    root = fixture_db.db_path.parent
    repo = NativeArtifactRepository(native_module, fixture_db.db_path)
    manager = ArtifactManager(root, repo)
    source = root / "ordinary-fixture.txt"
    source.write_text("human-only private attachment", encoding="utf-8")
    ref = manager.register_ingested(source, scope_key="scope", turn_id="turn", source_channel="local")
    original = repo.get_record(ref.artifact_id)
    assert original is not None and original.original_path
    future = datetime.now(timezone.utc) + timedelta(days=2)

    def failing_cleanup(*args, **kwargs):
        raise OSError("fixture cleanup failed")

    with monkeypatch.context() as patch:
        patch.setattr(manager, "_remove_managed_artifact_tree", failing_cleanup)
        patch.setattr(ArtifactRepository, "prepare_retirement", lambda *a, **k: pytest.fail("portable retirement preparation"))
        patch.setattr(ArtifactRepository, "settle_retirement", lambda *a, **k: pytest.fail("portable retirement settlement"))
        first = manager.reap_expired(now=future, scope_key="scope")
        assert first == {"retired": 1, "cleaned": 0, "pending": 1}
        assert repo.get_record(ref.artifact_id).metadata["managed_cleanup"] == "pending"
    retry = manager.reap_expired(now=future, scope_key="scope")
    assert retry == {"retired": 0, "cleaned": 1, "pending": 0}
    assert repo.get_record(ref.artifact_id).status == "retired"
    assert repo.list_representations(ref.artifact_id) == ()
    assert repo.list_hot_states(scope_key="scope") == ()
    assert source.read_text() == "human-only private attachment"
