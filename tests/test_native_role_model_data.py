"""Selected role cold model data ownership, with no provider calls."""
from __future__ import annotations

from types import SimpleNamespace

import pytest

from pal.bunshin.native_role_model_data import NativeRoleModelData
from pal.bunshin.runner_components.runtime_build import build_role_llm
from pal.core.runtime_config import RuntimeConfig
from pal.foundation import PalV2Database
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from tests.test_native_endpoint_catalog import fixture_endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def role_db(tmp_path):
    db = PalV2Database(tmp_path / "role.sqlite3")
    db.initialize([LLMEndpointModel, PalRuntimeSettingModel])
    try:
        yield db
    finally:
        db.close()


def test_role_model_capture_matches_existing_catalogue_and_settings(native_module, role_db):
    portable = LLMEndpointRepository()
    settings = RuntimeSettingRepository()
    second = fixture_endpoint(portable, "second", priority=5, context_window=8000)
    first = fixture_endpoint(portable, "first", priority=1, capabilities_blob={"extension": {"wide": 2**90}})
    disabled = fixture_endpoint(portable, "disabled", enabled=False, priority=-1)
    settings.set_active_llm_endpoint_id(second.endpoint_id)
    settings.set_think_level(first.endpoint_id, "off")
    settings.set("opaque_fixture", "value")
    native = NativeRoleModelData(native_module, role_db.db_path)
    capture = native.capture()
    assert [LLMEndpointSpec.from_value(item).to_payload() for item in capture.endpoints] == [
        LLMEndpointSpec.from_value(item).to_payload() for item in portable.list_enabled()]
    assert capture.settings == {"active_llm_endpoint_id": second.endpoint_id,
                                f"think_level:{first.endpoint_id}": "off",
                                f"think_level:{second.endpoint_id}": None}
    assert [LLMEndpointSpec.from_value(item).to_payload() for item in native.endpoint_repository.list_all()] == [
        LLMEndpointSpec.from_value(item).to_payload() for item in portable.list_all()]
    assert native.endpoint_repository.get(disabled.endpoint_id).enabled is False
    assert native.endpoint_repository.get("missing") is None
    assert native.settings_repository.get("opaque_fixture") == "value"
    assert native.settings_repository.get("missing") is None
    with pytest.raises(PermissionError, match="read-only"):
        native.settings_repository.set("active_llm_endpoint_id", first.endpoint_id)
    with pytest.raises(PermissionError, match="read-only"):
        native.endpoint_repository.delete(disabled.endpoint_id)
    assert settings.get_active_llm_endpoint_id() == second.endpoint_id


def test_selected_role_llm_uses_captured_configuration_without_orm(native_module, role_db, monkeypatch):
    portable = LLMEndpointRepository()
    source = RuntimeSettingRepository()
    endpoint = fixture_endpoint(portable, "role", priority=1, context_window=1000, max_output_tokens=500)
    source.set_active_llm_endpoint_id(endpoint.endpoint_id)
    source.set_think_level(endpoint.endpoint_id, "off")
    data = NativeRoleModelData(native_module, role_db.db_path)
    capture = data.capture()
    # Changes after capture must not replace the role's already-bound
    # settings during cold composition. Its later explicit refresh is live.
    source.set_active_llm_endpoint_id("different")
    source.set_think_level(endpoint.endpoint_id, "new")
    monkeypatch.setenv("PAL_BUNSHIN_NATIVE_MODEL_RPC", "1")
    from pal.bunshin import llm_semantic_client

    def forbidden(*a, **kw):
        pytest.fail("selected model data crossed ORM or model transport")

    monkeypatch.setattr(llm_semantic_client.ManagerSemanticInvoker, "_client", forbidden)
    with monkeypatch.context() as patch:
        patch.setattr(LLMEndpointRepository, "list_enabled", forbidden)
        patch.setattr(RuntimeSettingRepository, "get", forbidden)
        patch.setattr(data.endpoint_repository, "list_enabled", forbidden)
        patch.setattr(data.settings_repository, "get", forbidden)
        runtime = build_role_llm(llm_authority="manager_proxy", runtime_root=role_db.db_path.parent,
            run_id="private-fixture", llm_repository=data.endpoint_repository, settings=data.settings_repository,
            config=RuntimeConfig.defaults(), role_model_capture=capture, max_output_tokens_override=400)
        try:
            assert runtime.endpoint_resolver.endpoints[0].max_output_tokens == 400
            local = runtime.settings_repository
            assert local.get_active_llm_endpoint_id() == endpoint.endpoint_id
            assert local.get_think_level(endpoint.endpoint_id) == "off"
            local.set_think_level(endpoint.endpoint_id, "local")
            assert local.get_think_level(endpoint.endpoint_id) == "local"
        finally:
            runtime.close()
    assert source.get_think_level(endpoint.endpoint_id) == "new"


def test_empty_role_catalogue_is_a_real_capture_and_missing_schema_refuses(native_module, role_db, tmp_path):
    from pal.bunshin.llm_output_budget import BunshinEndpointResolver
    data = NativeRoleModelData(native_module, role_db.db_path)
    capture = data.capture()
    assert capture.endpoints == () and capture.settings == {"active_llm_endpoint_id": None}
    # A newly added catalogue row is not retroactively part of the capture.
    fixture_endpoint(LLMEndpointRepository(), "later")
    resolver = BunshinEndpointResolver(repository=data.endpoint_repository, initial_capture=capture.endpoints)
    assert resolver.endpoints == ()
    assert len(resolver.refresh()) == 1
    path = tmp_path / "absent.sqlite"
    with pytest.raises(RuntimeError):
        NativeRoleModelData(native_module, path)
    assert not path.exists()
    with pytest.raises(RuntimeError, match="contract unavailable"):
        NativeRoleModelData(SimpleNamespace(), role_db.db_path)


def test_role_capture_has_one_sqlite_snapshot_under_concurrent_configuration_edits(native_module, role_db):
    from threading import Event, Thread
    import sqlite3

    portable = LLMEndpointRepository()
    source = RuntimeSettingRepository()
    first = fixture_endpoint(portable, "a")
    second = fixture_endpoint(portable, "b", enabled=False)
    ids = (first.endpoint_id, second.endpoint_id)
    source.set_active_llm_endpoint_id(ids[0])
    source.set_think_level(ids[0], "off")
    source.set_think_level(ids[1], "off")
    data = NativeRoleModelData(native_module, role_db.db_path)
    begun, stop = Event(), Event()
    errors = []

    def change():
        try:
            with sqlite3.connect(role_db.db_path, timeout=10) as db:
                begun.set()
                while not stop.is_set():
                    for identity in ids:
                        with db:
                            db.execute("UPDATE llm_endpoints SET enabled=(endpoint_id=?)", (identity,))
                            db.execute("UPDATE pal_runtime_settings SET setting_value=? WHERE setting_key='active_llm_endpoint_id'", (identity,))
                        if stop.is_set():
                            break
        except Exception as exc:
            errors.append(exc)
            begun.set()

    thread = Thread(target=change)
    thread.start()
    try:
        assert begun.wait(5)
        for _ in range(40):
            capture = data.capture()
            assert len(capture.endpoints) == 1
            identity = capture.endpoints[0].endpoint_id
            assert capture.settings == {"active_llm_endpoint_id": identity, f"think_level:{identity}": "off"}
    finally:
        stop.set()
        thread.join(10)
    assert not thread.is_alive() and not errors
