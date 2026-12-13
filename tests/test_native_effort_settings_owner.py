"""Native FF-owned configured thinking preference, no provider traffic."""
from __future__ import annotations

import sqlite3

import pytest

from pal.llm.native_model_service import NativeModelHost
from pal.llm.native_settings import NativeRuntimeSettingsRepository, NativeSettingsError, SettingsCode, SettingsExtent
from tests.test_native_live_bridge import native_module
from tests.test_native_model_settings import prepare_database, rows


def test_combined_native_effort_read_default_and_repair(native_module, tmp_path, monkeypatch):
    host = NativeModelHost(native_module)
    path = prepare_database(tmp_path / "fixture.sqlite")
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        assert store.owns_effort_resolution

        def resolve(*, persist=True, declared=("low", "high"), allowed=("low", "high"), default="low"):
            return store.resolve_model_effort("a", declared, allowed, default, persist=persist)

        assert resolve(persist=False) == (0, "low", True)
        assert rows(path) == {}
        assert resolve() == (0, "low", True)
        assert rows(path) == {"think_level:a": "low"}
        store.set("think_level:a", "\u3000HIGH\u00a0")

        def forbidden(*args, **kwargs):
            pytest.fail("combined native resolution went through Python setting read/write")

        with monkeypatch.context() as patch:
            patch.setattr(store, "get_think_level", forbidden)
            patch.setattr(store, "set_think_level", forbidden)
            assert resolve() == (0, "high", False)
            assert resolve(declared=("max",)) == (1, None, False)
        assert rows(path)["think_level:a"] == "\u3000HIGH\u00a0"
        store.set("think_level:a", "obsolete")
        with sqlite3.connect(path) as db:
            db.execute("CREATE TRIGGER refuse_effort BEFORE UPDATE ON pal_runtime_settings "
                       "WHEN NEW.setting_key='think_level:a' BEGIN SELECT RAISE(ABORT, 'fixture'); END")
        with pytest.raises(NativeSettingsError) as rejected:
            resolve()
        assert rejected.value.status is SettingsCode.STORAGE
        assert rejected.value.extent is SettingsExtent.NOT_APPLIED
        assert rows(path)["think_level:a"] == "obsolete"
        with sqlite3.connect(path) as db:
            db.execute("DROP TRIGGER refuse_effort")
            db.execute("UPDATE pal_runtime_settings SET setting_value=CAST(X'FF' AS TEXT)")
        with pytest.raises(NativeSettingsError) as malformed:
            resolve()
        assert malformed.value.status is SettingsCode.INVALID
        with sqlite3.connect(path) as db:
            assert db.execute("SELECT hex(setting_value) FROM pal_runtime_settings").fetchone() == ("FF",)
    finally:
        host.close()


def test_combined_native_effort_preserves_staged_plugin_values(native_module, tmp_path):
    host = NativeModelHost(native_module)
    path = prepare_database(tmp_path / "fixture.sqlite")
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        with store.selection_transaction():
            assert store.resolve_model_effort("a", ("low", "high"), None, "low", persist=True) == (0, "low", True)
            assert rows(path) == {}
            store.set_think_level("a", "high")
            assert store.resolve_model_effort("a", ("low", "high"), None, "low", persist=True) == (0, "high", False)
            assert rows(path) == {}
        assert rows(path) == {"think_level:a": "high"}
    finally:
        host.close()


def test_strict_runtime_uses_combined_configured_effort_owner(native_module, tmp_path, monkeypatch):
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.runtime import LLMRuntime, EndpointResolver
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import endpoint

    def forbidden(*args, **kwargs):
        pytest.fail("strict model preference performed a split settings operation or provider I/O")

    path = prepare_database(tmp_path / "fixture.sqlite")
    source = endpoint()
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, path)
    settings.set_active_llm_endpoint_id(source.endpoint_id)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(source,)), settings,
                         config=RuntimeConfig(runtime_root=tmp_path), endpoint_invoker=invoker)
    try:
        settings.set("think_level:a", "obsolete")
        monkeypatch.setattr(settings, "get_think_level", forbidden)
        monkeypatch.setattr(settings, "set_think_level", forbidden)
        assert runtime._effective_thinking_level(source, persist=False) == "low"
        assert rows(path)["think_level:a"] == "obsolete"
        assert runtime._effective_thinking_level(source, persist=True) == "low"
        assert rows(path)["think_level:a"] == "low"
        assert runtime.thinking_status()["current"] == "low"
    finally:
        runtime.close()
