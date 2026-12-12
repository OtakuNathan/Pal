"""Actual selected read-only data facade; no artifact bytes are opened."""
from dataclasses import replace
import os
from pathlib import Path
from types import SimpleNamespace

import pytest

from pal.artifact.contracts import ArtifactHotState, ArtifactRecord, ArtifactRepresentation
from pal.artifact.models import ArtifactHotStateModel, ArtifactRecordModel, ArtifactRepresentationModel
from pal.artifact.native_read_repository import NativeReadOnlyArtifactRepository
from pal.artifact.repository import ArtifactRepository
from pal.foundation import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.artifact import native_repository


@pytest.fixture
def native_module(monkeypatch):
    if prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX"):
        executable = Path(prefix).absolute() / "bin" / "pal-native"
        monkeypatch.setattr(native_repository, "installed_executable", lambda: executable)
        native_repository.installed_artifact_factory.cache_clear()
        try:
            module = native_repository.installed_artifact_factory()._module
            assert Path(module.__file__) == executable.parent.parent / "lib/pal-native/_pal_artifact_metadata.so"
            assert not hasattr(module, "LiveSession") and not hasattr(module, "RoleCheckpointAuthentication")
            yield module
        finally:
            native_repository.installed_artifact_factory.cache_clear()
        return
    if build := os.environ.get("PAL_NATIVE_LIVE_DIR"):
        monkeypatch.syspath_prepend(build)
    yield pytest.importorskip("_pal_native_resident", reason="development Portal image not built")



@pytest.fixture
def fixture_db(tmp_path):
    db = PalV2Database(tmp_path / "artifact.sqlite3")
    db.initialize([ArtifactRecordModel, ArtifactRepresentationModel, ArtifactHotStateModel, LLMEndpointModel, PalRuntimeSettingModel])
    try:
        yield db
    finally:
        db.close()


def test_native_read_repository_matches_existing_rows(native_module, fixture_db):
    old = ArtifactRepository()
    # Opaque paths in these records are not opened by the metadata owner.
    first = ArtifactRecord("a", "scope", "turn", "text", "local", "résumé.txt",
                           "/not-a-real-artifact", "text/plain", 12, status="ready",
                           metadata={"wide": 2**84, "note": "你好"}, created_at="2025-01-01", updated_at="2025-01-02")
    second = replace(first, artifact_id="b", status="retiring", turn_id="other", created_at="2025-01-03")
    third = replace(first, artifact_id="c", scope_key="other", status="ready")
    for value in (first, second, third):
        old.upsert_record(value)
    rep = ArtifactRepresentation("rep", "a", "text", {"page": 1}, "/opaque", "text/plain",
                                 4, "你好", "example", metadata={"fixture": True},
                                 created_at="2025-01-01", updated_at="2025-01-02")
    old.upsert_representation(rep)
    old.upsert_hot_state(ArtifactHotState("h", "a", "scope","2025-01-02","2025-01-03","2025-01-04", 2))
    native = NativeReadOnlyArtifactRepository(native_module, fixture_db.db_path)
    assert native.get_record("a") == old.get_record("a")
    assert native.get_record("missing") is None
    for filters in ({}, {"scope_key": "scope"}, {"turn_id": "other"}, {"scope_key": "scope", "turn_id": "turn"}):
        assert native.list_records(**filters) == old.list_records(**filters)
    assert native.list_pending_cleanup_records(scope_key="scope") == old.list_pending_cleanup_records(scope_key="scope")
    assert native.list_records_missing_hot_state() == old.list_records_missing_hot_state()
    assert native.list_records_missing_hot_state(scope_key="scope") == old.list_records_missing_hot_state(scope_key="scope")
    assert native.get_representation("rep") == old.get_representation("rep")
    assert native.get_representation("missing") is None
    assert native.list_representations("a") == old.list_representations("a")
    assert native.list_representations("a", representation_kind="text") == old.list_representations("a", representation_kind="text")
    assert native.list_representations("a", representation_kind="binary") == ()
    assert native.get_hot_state("h") == old.get_hot_state("h")
    assert native.get_hot_state("missing") is None
    assert native.list_hot_states() == old.list_hot_states()
    assert native.list_hot_states(scope_key="scope") == old.list_hot_states(scope_key="scope")
    assert native.list_expired_hot_states(expires_at="2025-01-03", scope_key="scope") == old.list_expired_hot_states(expires_at="2025-01-03", scope_key="scope")
    assert native.inspect_counts(scope_key="scope") == old.inspect_counts(scope_key="scope")
    assert native.inspect_counts(scope_key="empty") == old.inspect_counts(scope_key="empty")
    for operation, args in (
        (native.upsert_record, (first,)), (native.upsert_representation, (rep,)),
        (native.upsert_hot_state, (old.get_hot_state("h"),)), (native.migrate_legacy_pending_cleanup_records, ()),
        (native.delete_representations, ("a",)), (native.delete_hot_states, ("a",)),
    ):
        with pytest.raises(PermissionError, match="read-only"):
            operation(*args)
    with pytest.raises(PermissionError, match="read-only"):
        native.prepare_retirement("a", reason="expired", retired_at="2025-01-02")
    with pytest.raises(PermissionError, match="read-only"):
        native.settle_retirement(None)
    assert old.get_record("a") == first
    assert old.get_representation("rep") == rep
    assert old.get_hot_state("h").access_count == 2
    # Subsequent reads use one fresh snapshot rather than a stale copy.
    old.upsert_record(replace(first, summary="changed"))
    assert native.get_record("a").summary == "changed"


def test_missing_or_incompatible_schema_refuses_without_creation(native_module, tmp_path):
    missing = tmp_path / "missing.sqlite3"
    with pytest.raises(RuntimeError, match="native artifact metadata read refused"):
        NativeReadOnlyArtifactRepository(native_module, missing)
    assert not missing.exists()
    import sqlite3
    empty = tmp_path / "empty.sqlite3"
    sqlite3.connect(empty).close()
    with pytest.raises(RuntimeError, match="native artifact metadata read refused"):
        NativeReadOnlyArtifactRepository(native_module, empty)
    with pytest.raises(RuntimeError, match="contract unavailable"):
        NativeReadOnlyArtifactRepository(SimpleNamespace(), empty)
    owner = native_module.ArtifactReadRepository(0, str(empty))
    assert owner.status()[0] != 0




def test_existing_read_only_manager_preserves_scope_and_ttl(native_module, fixture_db, monkeypatch):
    from pal.artifact.service import ArtifactManager, _hot_id
    from datetime import datetime, timedelta, timezone

    old = ArtifactRepository()
    now = datetime.now(timezone.utc)
    record = ArtifactRecord("owned", "scope", "turn", "text", "local", "fixture.txt", "", "text/plain", 0,
                            status="ready")
    old.upsert_record(record)
    hot = ArtifactHotState(_hot_id("scope", "owned"), "owned", "scope", now.isoformat(),
                           (now + timedelta(hours=1)).isoformat(), (now + timedelta(hours=2)).isoformat(), 1)
    old.upsert_hot_state(hot)
    native = NativeReadOnlyArtifactRepository(native_module, fixture_db.db_path)
    portable_manager = ArtifactManager(fixture_db.db_path.parent, old, writable=False)
    expected = portable_manager.info("owned", "scope")
    native_manager = ArtifactManager(fixture_db.db_path.parent, native, writable=False)
    with monkeypatch.context() as patch:
        for method in ("get_record", "get_hot_state", "list_representations", "upsert_hot_state"):
            patch.setattr(ArtifactRepository, method, lambda *a, **kw: pytest.fail("selected read owner used legacy ORM"))
        assert native_manager.info("owned", "scope") == expected
        with pytest.raises(KeyError, match="artifact_not_found"):
            native_manager.info("owned", "another-scope")
    assert old.get_hot_state(hot.hot_id) == hot










def test_partial_row_conversion_releases_unpublished_tuple(native_module, fixture_db):
    import sqlite3

    repository = ArtifactRepository()
    for name in ("first", "second"):
        repository.upsert_record(ArtifactRecord(
            name, "scope", "turn", "text", "local", "résumé.txt", "/opaque",
            "text/plain", 12, status="ready", summary="clean",
        ))
    owner = native_module.ArtifactReadRepository(1, str(fixture_db.db_path))
    with sqlite3.connect(fixture_db.db_path) as connection:
        connection.execute("UPDATE artifact_records SET summary=CAST(x'FF' AS TEXT) WHERE artifact_id='second'")
    with pytest.raises(RuntimeError, match="portal Python string conversion failed"):
        owner.query(0, "second", "")
    assert owner.query(0, "first", "")[2][0][0] == "first"
    with sqlite3.connect(fixture_db.db_path) as connection:
        connection.execute("UPDATE artifact_records SET summary='fixed' WHERE artifact_id='second'")
    assert owner.query(0, "second", "")[2][0][12] == "fixed"


def test_invalid_mutation_shape_never_calls_repository(native_module, fixture_db):
    owner = native_module.ArtifactWriteRepository(native_module.ARTIFACT_WRITE_REPOSITORY_ENABLED, str(fixture_db.db_path))
    for fields in ((None,), ("name", 2**100), ("bad\ud800",), ("",) * 20, ["not-a-tuple"]):
        with pytest.raises(TypeError):
            owner.mutate(0, fields, "")
    assert owner.status()[0] == 0
    assert ArtifactRepository().list_records() == ()
