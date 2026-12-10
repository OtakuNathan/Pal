"""Actual selected read-only data facade; no artifact bytes are opened."""
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace

import pytest

from pal.artifact.contracts import ArtifactHotState, ArtifactRecord, ArtifactRepresentation
from pal.artifact.models import ArtifactHotStateModel, ArtifactRecordModel, ArtifactRepresentationModel
from pal.artifact.native_read_repository import NativeReadOnlyArtifactRepository
from pal.artifact.repository import ArtifactRepository
from pal.foundation import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from tests.test_native_live_bridge import native_module  # noqa: F401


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


def test_selected_role_cold_binds_actual_native_artifact_repository(native_module, fixture_db, monkeypatch):
    from pal.bunshin.ipc import BUNSHIN_NATIVE_MODEL_RPC_ENV, BUNSHIN_RUNTIME_DB_PATH_ENV
    from pal.bunshin.runner_components import runtime_build
    from pal.artifact import native_read_repository
    from contextlib import ExitStack

    monkeypatch.setenv(BUNSHIN_NATIVE_MODEL_RPC_ENV, "1")
    monkeypatch.setenv(BUNSHIN_RUNTIME_DB_PATH_ENV, str(fixture_db.db_path))
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    bound = []
    original = NativeReadOnlyArtifactRepository

    def observe(module, path):
        assert path == fixture_db.db_path
        repository = original(module, path)
        bound.append(repository)
        return repository

    class EndColdObservation(Exception):
        pass

    def stop_before_runtime(*args, **kwargs):
        assert kwargs["read_only"] is True
        assert len(bound) == 1
        assert bound[0].list_records() == ()
        raise EndColdObservation

    monkeypatch.setattr(native_read_repository, "NativeReadOnlyArtifactRepository", observe)
    monkeypatch.setattr(runtime_build, "ArtifactRepository", lambda: pytest.fail("selected role constructed portable artifact owner"))
    monkeypatch.setattr(runtime_build, "PalV2Database", stop_before_runtime)
    with ExitStack() as cleanup, pytest.raises(EndColdObservation):
        runtime_build._build_role_runtime(
            fixture_db.db_path.parent, run_id="data-fixture", llm_authority="manager_proxy",
            memory_workflow_id="", snapshot_root=None, max_output_tokens_override=None,
            cleanup=cleanup)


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


def test_selected_role_missing_model_read_contract_refuses_before_database(native_module, fixture_db, monkeypatch):
    from contextlib import ExitStack
    from pal.bunshin.ipc import BUNSHIN_NATIVE_MODEL_RPC_ENV, BUNSHIN_RUNTIME_DB_PATH_ENV
    from pal.bunshin.runner_components import runtime_build

    monkeypatch.setenv(BUNSHIN_NATIVE_MODEL_RPC_ENV, "1")
    monkeypatch.setenv(BUNSHIN_RUNTIME_DB_PATH_ENV, str(fixture_db.db_path))
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    monkeypatch.setattr(native_module, "ROLE_MODEL_READ_ENABLED", 0)
    monkeypatch.setattr(runtime_build, "PalV2Database", lambda *a, **kw: pytest.fail("cold refusal entered runtime construction"))
    with ExitStack() as cleanup, pytest.raises(RuntimeError, match="native role model configuration contract unavailable"):
        runtime_build._build_role_runtime(
            fixture_db.db_path.parent, run_id="data-fixture", llm_authority="manager_proxy",
            memory_workflow_id="", snapshot_root=None, max_output_tokens_override=None,
            cleanup=cleanup)


def test_selected_role_missing_local_settings_contract_refuses_before_database(native_module, fixture_db, monkeypatch):
    from contextlib import ExitStack
    from pal.bunshin.ipc import BUNSHIN_NATIVE_MODEL_RPC_ENV, BUNSHIN_RUNTIME_DB_PATH_ENV
    from pal.bunshin.runner_components import runtime_build

    monkeypatch.setenv(BUNSHIN_NATIVE_MODEL_RPC_ENV, "1")
    monkeypatch.setenv(BUNSHIN_RUNTIME_DB_PATH_ENV, str(fixture_db.db_path))
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    monkeypatch.setattr(native_module, "ROLE_SETTINGS_ENABLED", 0)
    monkeypatch.setattr(runtime_build, "PalV2Database", lambda *a, **kw: pytest.fail("cold refusal entered runtime construction"))
    with ExitStack() as cleanup, pytest.raises(RuntimeError, match="native role local settings contract unavailable"):
        runtime_build._build_role_runtime(
            fixture_db.db_path.parent, run_id="data-fixture", llm_authority="manager_proxy",
            memory_workflow_id="", snapshot_root=None, max_output_tokens_override=None,
            cleanup=cleanup)


def test_selected_role_missing_semantic_receipt_contract_refuses_before_database(native_module, fixture_db, monkeypatch):
    from contextlib import ExitStack
    from pal.bunshin.ipc import BUNSHIN_NATIVE_MODEL_RPC_ENV, BUNSHIN_RUNTIME_DB_PATH_ENV
    from pal.bunshin.runner_components import runtime_build

    monkeypatch.setenv(BUNSHIN_NATIVE_MODEL_RPC_ENV, "1")
    monkeypatch.setenv(BUNSHIN_RUNTIME_DB_PATH_ENV, str(fixture_db.db_path))
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    monkeypatch.setattr(native_module, "ROLE_SEMANTIC_RECEIPT_ENABLED", 0)
    monkeypatch.setattr(runtime_build, "PalV2Database", lambda *a, **kw: pytest.fail("cold refusal entered runtime construction"))
    with ExitStack() as cleanup, pytest.raises(RuntimeError, match="native semantic model receipt contract unavailable"):
        runtime_build._build_role_runtime(
            fixture_db.db_path.parent, run_id="data-fixture", llm_authority="manager_proxy",
            memory_workflow_id="", snapshot_root=None, max_output_tokens_override=None,
            cleanup=cleanup)


def test_selected_role_missing_semantic_aux_contract_refuses_before_database(native_module, fixture_db, monkeypatch):
    from contextlib import ExitStack
    from pal.bunshin.ipc import BUNSHIN_NATIVE_MODEL_RPC_ENV, BUNSHIN_RUNTIME_DB_PATH_ENV
    from pal.bunshin.runner_components import runtime_build

    monkeypatch.setenv(BUNSHIN_NATIVE_MODEL_RPC_ENV, "1")
    monkeypatch.setenv(BUNSHIN_RUNTIME_DB_PATH_ENV, str(fixture_db.db_path))
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    monkeypatch.setattr(native_module, "ROLE_SEMANTIC_AUX_ENABLED", 0)
    monkeypatch.setattr(runtime_build, "PalV2Database", lambda *a, **kw: pytest.fail("cold refusal entered runtime construction"))
    with ExitStack() as cleanup, pytest.raises(RuntimeError, match="native semantic model auxiliary contract unavailable"):
        runtime_build._build_role_runtime(
            fixture_db.db_path.parent, run_id="data-fixture", llm_authority="manager_proxy",
            memory_workflow_id="", snapshot_root=None, max_output_tokens_override=None,
            cleanup=cleanup)
