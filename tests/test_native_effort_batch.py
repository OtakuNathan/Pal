"""One native owner receipt for the complete turn's configured effort values."""
from __future__ import annotations

import sqlite3

import pytest

from pal.llm.native_model_service import NativeModelHost
from pal.llm.native_settings import NativeRuntimeSettingsRepository, NativeSettingsError, SettingsCode
from tests.test_native_live_bridge import native_module
from tests.test_native_model_settings import prepare_database, rows


def _decl(endpoint, declared=("low", "high")):
    return endpoint, declared, ("low", "high"), "low"


def test_native_effort_batch_order_default_and_failure(native_module, tmp_path):
    host = NativeModelHost(native_module)
    path = prepare_database(tmp_path / "fixture.sqlite")
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        assert store.owns_effort_batch
        entries = (_decl("a"), _decl("b"), _decl("c"))
        assert store.resolve_model_effort_batch(entries, persist=False) == ((0, "low", True),) * 3
        assert rows(path) == {}
        store.set_think_level("b", "high")
        result = store.resolve_model_effort_batch((_decl("a"), _decl("bad", ("max",)), _decl("c")), persist=True)
        assert result == ((0, "low", True), (1, None, False))
        assert rows(path) == {"think_level:a": "low", "think_level:b": "high"}
        assert store.resolve_model_effort_batch(entries, persist=True) == (
            (0, "low", False), (0, "high", False), (0, "low", True),
        )
        assert rows(path) == {"think_level:a": "low", "think_level:b": "high", "think_level:c": "low"}
        with sqlite3.connect(path) as db:
            db.execute("UPDATE pal_runtime_settings SET setting_value=CAST(X'FF' AS TEXT) WHERE setting_key='think_level:b'")
        with pytest.raises(NativeSettingsError) as error:
            store.resolve_model_effort_batch((_decl("first"), _decl("b"), _decl("last")), persist=True)
        assert error.value.status is SettingsCode.INVALID
        assert store.get_think_level("first") == "low"
        assert store.get_think_level("last") is None
    finally:
        host.close()


def test_native_effort_batch_respects_staged_transaction(native_module, tmp_path):
    host = NativeModelHost(native_module)
    path = prepare_database(tmp_path / "fixture.sqlite")
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        with store.selection_transaction():
            store.set_think_level("a", "high")
            assert store.resolve_model_effort_batch((_decl("a"), _decl("b")), persist=True) == (
                (0, "high", False), (0, "low", True),
            )
            assert rows(path) == {}
        assert rows(path) == {"think_level:a": "high", "think_level:b": "low"}
    finally:
        host.close()


def test_strict_runtime_snapshot_uses_one_batch_without_split_settings_reads(native_module, tmp_path, monkeypatch):
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.runtime import LLMRuntime, EndpointResolver
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import endpoint

    def forbidden(*args, **kwargs):
        pytest.fail("native settings snapshot performed per-endpoint settings reads or provider I/O")

    path = prepare_database(tmp_path / "fixture.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, path)
    settings.set_active_llm_endpoint_id("b")
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint("a"), endpoint("b"), endpoint("c"))), settings,
                         config=RuntimeConfig(runtime_root=tmp_path), endpoint_invoker=invoker)
    try:
        original_batch = host.read_catalogue_effort
        original_selection = host.capture_catalogue_settings
        calls = []
        selections = []

        def batch(query):
            calls.append(query[:3])
            return original_batch(query)

        def selection(command):
            selections.append(command)
            return original_selection(command)

        monkeypatch.setattr(host, "read_catalogue_effort", batch)
        monkeypatch.setattr(host, "resolve_configured_effort_batch", forbidden)
        monkeypatch.setattr(host, "capture_catalogue_settings", selection)
        monkeypatch.setattr(host, "selection_settings", forbidden)
        monkeypatch.setattr(settings, "get_active_llm_endpoint_id", forbidden)
        monkeypatch.setattr(settings, "resolve_model_effort", forbidden)
        monkeypatch.setattr(settings, "get_think_level", forbidden)
        monkeypatch.setattr(settings, "set_think_level", forbidden)
        assert runtime.thinking_levels_snapshot() == {"a": "low", "b": "low", "c": "low"}
        assert calls == [(runtime.cache_profile_generation, None, True)]

        # An out-of-band selection update is observed but doesn't perform a
        # history handoff. The admitted model's effort is captured once.
        settings.set_active_llm_endpoint_id("c")
        with sqlite3.connect(path) as db:
            db.execute("UPDATE pal_runtime_settings SET setting_value='high' WHERE setting_key='think_level:b'")
        snapshot = runtime.snapshot_turn_settings()
        assert list(snapshot.thinking_levels.items()) == [("a", "low"), ("b", "high"), ("c", "low")]
        assert snapshot.cache_policy == runtime.cache_policy_snapshot()
        assert runtime.think_level == "high"
        assert runtime.active_endpoint_id == "b"
        assert runtime._observed_configured_selection == "c"
        assert calls == [(runtime.cache_profile_generation, None, True)]
        assert len(selections) == 1
        assert selections[0][:2] == (runtime.cache_profile_generation, True)

        # A refused later setting never publishes a partial in-memory
        # snapshot. The active model's default repair still precedes it.
        with sqlite3.connect(path) as db:
            db.execute("DELETE FROM pal_runtime_settings WHERE setting_key='think_level:b'")
            db.execute("UPDATE pal_runtime_settings SET setting_value=CAST(X'FF' AS TEXT) WHERE setting_key='think_level:a'")
        with pytest.raises(NativeSettingsError) as refused:
            runtime.snapshot_turn_settings()
        assert refused.value.status is SettingsCode.INVALID
        assert runtime.think_level == "high"
        with sqlite3.connect(path) as db:
            assert db.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='think_level:b'").fetchone() == ("low",)
        assert len(selections) == 2
        assert calls == [(runtime.cache_profile_generation, None, True)]
    finally:
        runtime.close()
