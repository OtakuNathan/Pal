"""Actual SQLite legacy schema and native model-owner persistence tests."""
from __future__ import annotations

import sqlite3

import pytest

from pal.llm.native_model_service import NativeModelHost
from pal.llm.native_settings import NativeRuntimeSettingsRepository, NativeSettingsError, SettingsCode, SettingsExtent
from tests.test_native_live_bridge import native_module  # noqa: F401


def prepare_database(path):
    with sqlite3.connect(path) as connection:
        connection.execute("CREATE TABLE pal_runtime_settings "
                           "(setting_key TEXT PRIMARY KEY, setting_value TEXT NOT NULL, updated_at TEXT NOT NULL)")
    return path


def rows(path):
    with sqlite3.connect(path) as connection:
        return dict(connection.execute("SELECT setting_key, setting_value FROM pal_runtime_settings"))


def test_native_model_settings_atomic_cas_and_rollback(native_module, tmp_path):
    host = NativeModelHost(native_module)
    path = prepare_database(tmp_path / "fixture.sqlite")
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        assert store.get_active_llm_endpoint_id() is None
        assert store.get_think_level("a") is None
        store.set_active_llm_endpoint_id(" a ")
        store.set_think_level("a", " low ")
        assert rows(path) == {"active_llm_endpoint_id": "a", "think_level:a": "low"}
        with sqlite3.connect(path) as database:
            database.execute("UPDATE pal_runtime_settings SET setting_value=? WHERE setting_key='active_llm_endpoint_id'",
                             ("\u3000a\u00a0",))
        assert store.get_active_llm_endpoint_id() == "a"
        store.commit_selection("a", "b", "high")
        assert rows(path) == {"active_llm_endpoint_id": "b", "think_level:a": "low", "think_level:b": "high"}
        before = rows(path)
        with pytest.raises(NativeSettingsError) as stale:
            store.commit_selection("a", "c", "low")
        assert stale.value.status is SettingsCode.STALE and stale.value.extent is SettingsExtent.NOT_APPLIED
        assert rows(path) == before

        # An independent writer may change the selection after the caller
        # captured its expected active ID. The native transaction compares
        # under the write lock and never publishes an orphan effort write.
        observed = store.get_active_llm_endpoint_id()
        with sqlite3.connect(path) as database:
            database.execute("UPDATE pal_runtime_settings SET setting_value='external' WHERE setting_key='active_llm_endpoint_id'")
            database.execute("CREATE TRIGGER refuse_fixture BEFORE UPDATE ON pal_runtime_settings "
                             "WHEN NEW.setting_key='active_llm_endpoint_id' AND NEW.setting_value='refused' "
                             "BEGIN SELECT RAISE(ABORT,'fixture refusal'); END")
        with pytest.raises(NativeSettingsError) as stale:
            store.commit_selection(observed, "c", "low")
        assert stale.value.status is SettingsCode.STALE
        before = rows(path)
        with pytest.raises(NativeSettingsError) as failed:
            store.commit_selection("external", "refused", "high")
        assert failed.value.status is SettingsCode.STORAGE
        assert failed.value.extent is SettingsExtent.NOT_APPLIED
        assert rows(path) == before
        store.commit_selection("external", "c", "low")
    finally:
        host.close()

    reopened = NativeModelHost(native_module)
    try:
        store = NativeRuntimeSettingsRepository(reopened, path)
        assert store.get_active_llm_endpoint_id() == "c"
        assert store.get_think_level("c") == "low"
    finally:
        reopened.close()


def test_native_settings_does_not_create_missing_database(native_module, tmp_path):
    host = NativeModelHost(native_module)
    path = tmp_path / "missing.sqlite"
    try:
        with pytest.raises(NativeSettingsError) as error:
            NativeRuntimeSettingsRepository(host, path)
        assert error.value.status is SettingsCode.STORAGE
        assert not path.exists()
        # A refused cold bind has not installed an unusable owner.
        prepare_database(path)
        store = NativeRuntimeSettingsRepository(host, path)
        assert store.get_active_llm_endpoint_id() is None
    finally:
        host.close()


def test_native_runtime_selection_uses_actual_sqlite_owner(native_module, tmp_path, monkeypatch):
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.runtime import LLMRuntime, EndpointResolver
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import endpoint

    def forbidden(*args, **kwargs):
        pytest.fail("selection unexpectedly performed provider I/O or split settings writes")

    path = prepare_database(tmp_path / "fixture.sqlite")
    source, target = endpoint(), endpoint("b", "fixture-model", provider="deepseek",
                                          wire_shape="openai_completion", base_url="https://example.invalid/v1")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, path)
    settings.set_active_llm_endpoint_id(source.endpoint_id)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(source, target)), settings,
                         config=RuntimeConfig(runtime_root=tmp_path), endpoint_invoker=invoker)
    try:
        monkeypatch.setattr(host, "mount", forbidden)
        monkeypatch.setattr(invoker.transport, "frames", forbidden)
        monkeypatch.setattr(settings, "set_active_llm_endpoint_id", forbidden)
        monkeypatch.setattr(settings, "set_think_level", forbidden)
        with monkeypatch.context() as patch:
            patch.setattr(host, "selection_commit", forbidden)
            patch.setattr(host, "prepare_selection", forbidden)
            patch.setattr(host, "finish_selection", forbidden)
            patch.setattr(host, "user_selected", forbidden)
            patch.setattr(host, "activate_endpoint", forbidden)
            patch.setattr(runtime, "clear_keepalive", forbidden)
            patch.setattr(runtime, "_thinking_levels", forbidden)
            with pytest.raises(ValueError, match="thinking level is no longer available"):
                runtime.apply_model_selection(target.endpoint_id, "invalid")
            runtime.apply_model_selection(target.endpoint_id, "high")
        assert runtime.active_endpoint_id == settings.get_active_llm_endpoint_id() == "b"
        assert settings.get_think_level("b") == "high"
        assert rows(path)["think_level:b"] == "high"
        # A stale detached generation must be refused before effects by
        # the native catalogue; the observer cannot grant authority.
        original_observe = invoker.observe_native_selection
        admitted_generation = runtime.cache_profile_generation
        runtime.cache_profile_generation += 1
        try:
            with pytest.raises(ValueError, match="configuration changed"):
                runtime.apply_model_selection(source.endpoint_id, "low")
        finally:
            runtime.cache_profile_generation = admitted_generation
        assert runtime.active_endpoint_id == settings.get_active_llm_endpoint_id() == "b"

        # Once the native terminal is committed, injected presentation
        # failure is reported as committed rather than lying about rollback.
        def fail_observer(**kwargs):
            original_observe(**kwargs)
            raise RuntimeError("fixture observer failure")
        with monkeypatch.context() as patch:
            patch.setattr(invoker, "observe_native_selection", fail_observer)
            with pytest.raises(RuntimeError, match=r"fixture observer failure.*settings committed=True"):
                runtime.apply_model_selection(source.endpoint_id, "low")
        assert runtime.active_endpoint_id == settings.get_active_llm_endpoint_id() == source.endpoint_id
        assert rows(path)["active_llm_endpoint_id"] == source.endpoint_id
        runtime.apply_model_selection(target.endpoint_id, "high")
        with settings.selection_transaction():
            with pytest.raises(RuntimeError, match="cannot commit inside a plugin settings batch"):
                runtime.apply_model_selection(source.endpoint_id, "low")
        runtime.apply_model_selection(source.endpoint_id, "low")
        assert runtime.active_endpoint_id == settings.get_active_llm_endpoint_id() == source.endpoint_id
    finally:
        runtime.close()


def test_native_settings_port_preserves_plugin_batch_contract(native_module, tmp_path):
    from pal.cache_reminder.settings import configure_cache_reminder_settings
    from pal.llm.settings_contracts import LLM_SETTINGS

    host = NativeModelHost(native_module)
    path = prepare_database(tmp_path / "fixture.sqlite")
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        LLM_SETTINGS.validate(store)
        updated = configure_cache_reminder_settings(store, enabled=False, mode="keep-alive", lead_seconds=90)
        assert not updated.enabled and updated.mode == "keep-alive" and updated.lead_seconds == 90
        assert rows(path)["cache_policy_mode"] == "keep-alive"

        with store.selection_transaction():
            store.set("test-a", "one")
            assert store.get("test-a") == "one" and "test-a" not in rows(path)
            with pytest.raises(ValueError):
                with store.selection_transaction():
                    store.set("test-a", "discard")
                    raise ValueError("fixture abort")
            assert store.get("test-a") == "one"
            with store.selection_transaction():
                store.set("test-b", "two")
            assert store.get("test-b") == "two"
        assert rows(path)["test-a"] == "one" and rows(path)["test-b"] == "two"

        with pytest.raises(NativeSettingsError) as stale:
            with store.selection_transaction():
                assert store.get("test-a") == "one"
                with sqlite3.connect(path) as db:
                    db.execute("UPDATE pal_runtime_settings SET setting_value='external' WHERE setting_key='test-a'")
                store.set("test-b", "not committed")
        assert stale.value.status is SettingsCode.STALE
        assert rows(path)["test-a"] == "external" and rows(path)["test-b"] == "two"
    finally:
        host.close()
