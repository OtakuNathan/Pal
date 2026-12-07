"""Selection owner behavior against the independent portable runtime and SQLite."""
from __future__ import annotations

import sqlite3

from peewee import SqliteDatabase
import pytest

from pal.core.runtime_config import RuntimeConfig
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.models import PalRuntimeSettingModel
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeModelHost
from pal.llm.native_settings import NativeRuntimeSettingsRepository, SettingsCode, SettingsExtent
from pal.llm.repository import RuntimeSettingRepository
from pal.llm.runtime import LLMRuntime, EndpointResolver
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_model_settings import prepare_database, rows


@pytest.mark.parametrize("initial", ["b", "missing", None])
def test_selection_snapshot_matches_portable_runtime(native_module, tmp_path, initial):
    def forbidden(*args, **kwargs):
        pytest.fail("settings acceptance unexpectedly performed provider I/O")

    native_path = prepare_database(tmp_path / "native.sqlite")
    legacy_path = prepare_database(tmp_path / "legacy.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    database = SqliteDatabase(legacy_path)
    try:
        native_settings = NativeRuntimeSettingsRepository(host, native_path)
        assert native_settings.owns_selection_settings
        with database.bind_ctx([PalRuntimeSettingModel]), database.connection_context():
            legacy_settings = RuntimeSettingRepository()
            for settings in (legacy_settings, native_settings):
                if initial is not None:
                    settings.set_active_llm_endpoint_id(initial)
                settings.set_think_level("c", "HIGH")
            native_invoker = ShapeEndpointInvoker(
                transport=DirectEndpointTransport(credential_resolver=forbidden),
                native_model_host=host, native_model_auto=True, native_model_required=True,
                native_projection_bridge=NativeProjectionBridge(host, direct=True))
            legacy_invoker = ShapeEndpointInvoker(
                transport=DirectEndpointTransport(credential_resolver=forbidden))
            def catalog():
                return EndpointResolver(endpoints=(endpoint("a"), endpoint("b"), endpoint("c")))
            legacy = LLMRuntime(catalog(), legacy_settings, endpoint_invoker=legacy_invoker,
                                config=RuntimeConfig(runtime_root=tmp_path))
            native = LLMRuntime(catalog(), native_settings, endpoint_invoker=native_invoker,
                                config=RuntimeConfig(runtime_root=tmp_path))
            try:
                def compare():
                    left, right = legacy.snapshot_turn_settings(), native.snapshot_turn_settings()
                    assert list(left.thinking_levels.items()) == list(right.thinking_levels.items())
                    assert legacy.active_endpoint_id == native.active_endpoint_id
                    assert legacy.think_level == native.think_level
                    assert legacy._observed_configured_selection == native._observed_configured_selection
                    assert rows(legacy_path) == rows(native_path)
                compare()
                for path in (legacy_path, native_path):
                    with sqlite3.connect(path) as db:
                        db.execute("INSERT OR REPLACE INTO pal_runtime_settings VALUES ('active_llm_endpoint_id','c','fixture')")
                        db.execute("INSERT OR REPLACE INTO pal_runtime_settings VALUES ('think_level:b','high','fixture')")
                compare()
                assert native.active_endpoint_id == initial
                for runtime in (legacy, native):
                    runtime.set_active_endpoint("a")
                compare()
                for runtime in (legacy, native):
                    runtime.set_think_level("high")
                    runtime.set_think_level("low", endpoint_id="b")
                compare()
                assert native.active_endpoint_id == "a"
                assert native.think_level == "high"
                for runtime in (legacy, native):
                    runtime.apply_model_selection("c", "high")
                compare()
                assert native.active_endpoint_id == "c"
            finally:
                legacy.close()
                native.close()
    finally:
        host.close()


def test_native_selection_commit_and_effort_publish_only_after_storage(native_module, tmp_path):
    path = prepare_database(tmp_path / "native.sqlite")
    host = NativeModelHost(native_module)
    try:
        settings = NativeRuntimeSettingsRepository(host, path)
        settings.set_active_llm_endpoint_id("a")
        entries = tuple((key, ("low", "high"), ("low", "high"), "low") for key in ("a", "b"))
        _, view, _, _ = settings.capture_selection(entries, inventory=True)
        assert view == ("a", "a", "low")
        with sqlite3.connect(path) as db:
            db.execute("UPDATE pal_runtime_settings SET setting_value='b' WHERE setting_key='active_llm_endpoint_id'")
        receipt, view, _, _ = settings.commit_admitted_selection("a", "b", "high")
        assert receipt[0] == int(SettingsCode.STALE)
        assert receipt[3] == int(SettingsExtent.NOT_APPLIED)
        assert view == ("a", "a", "low")
        _, view, _, _ = settings.capture_selection(entries, inventory=True)
        assert view == ("a", "b", "low")

        with sqlite3.connect(path) as db:
            db.execute("CREATE TRIGGER refuse_selection BEFORE UPDATE ON pal_runtime_settings "
                       "WHEN NEW.setting_key='active_llm_endpoint_id' "
                       "BEGIN SELECT RAISE(ABORT,'fixture refusal'); END")
        receipt, view, _, _ = settings.commit_admitted_selection("b", "b", "high")
        assert receipt[0] == int(SettingsCode.STORAGE)
        assert receipt[3] == int(SettingsExtent.NOT_APPLIED)
        assert view == ("a", "b", "low")
        assert rows(path)["think_level:b"] == "low"
        with sqlite3.connect(path) as db:
            db.execute("DROP TRIGGER refuse_selection")
        receipt, view, _, _ = settings.commit_admitted_selection("b", "b", "high")
        assert receipt[0] == int(SettingsCode.OK)
        assert receipt[3] == int(SettingsExtent.COMMITTED)
        assert view == ("b", "b", "high")

        with sqlite3.connect(path) as db:
            db.execute("CREATE TRIGGER refuse_effort BEFORE UPDATE ON pal_runtime_settings "
                       "WHEN NEW.setting_key='think_level:b' "
                       "BEGIN SELECT RAISE(ABORT,'fixture refusal'); END")
        receipt, view, _, _ = settings.write_admitted_effort("b", "low")
        assert receipt[0] == int(SettingsCode.STORAGE)
        assert receipt[3] == int(SettingsExtent.NOT_APPLIED)
        assert view == ("b", "b", "high")
        assert rows(path)["think_level:b"] == "high"
        receipt, view, _, _ = settings.write_admitted_effort("a", "high")
        assert receipt[0] == int(SettingsCode.OK)
        assert receipt[3] == int(SettingsExtent.COMMITTED)
        assert view == ("b", "b", "high")
    finally:
        host.close()
