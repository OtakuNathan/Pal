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


def test_native_cache_configuration_is_one_owner_call_and_exact_before_after(native_module, tmp_path, monkeypatch):
    from pal.cache_reminder.settings import (
        configure_cache_reminder_settings_change, read_cache_reminder_settings,
    )

    from pal.cache_reminder import settings

    host = NativeModelHost(native_module)
    path = prepare_database(tmp_path / "settings.sqlite")
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        original = host.cache_configuration
        calls = []

        def observe(command):
            calls.append(command)
            return original(command)

        def forbidden(*args, **kwargs):
            pytest.fail("cache settings crossed the generic per-key or staged transaction path")

        monkeypatch.setattr(host, "cache_configuration", observe)
        monkeypatch.setattr(host, "snapshot_settings", forbidden)
        monkeypatch.setattr(settings, "_project", forbidden)
        monkeypatch.setattr(settings, "_setting_int", forbidden)
        monkeypatch.setattr(settings, "_setting_bool", forbidden)
        monkeypatch.setattr(store, "snapshot", forbidden)
        monkeypatch.setattr(store, "patch_snapshot", forbidden)
        monkeypatch.setattr(store, "get", forbidden)
        monkeypatch.setattr(store, "set", forbidden)
        monkeypatch.setattr(store, "selection_transaction", forbidden)

        initial = read_cache_reminder_settings(store)
        assert initial.mode == "reminder" and initial.enabled and initial.lead_seconds == 300
        assert calls == [(None, None, None, None, "")]
        change = configure_cache_reminder_settings_change(store, mode="keep-alive", enabled=False, lead_seconds=90)
        assert len(calls) == 2 and calls[1][:4] == ("keep-alive", False, "90", None) and calls[1][4]
        assert change.previous == initial
        assert change.current.mode == "keep-alive" and not change.current.enabled
        assert change.current.lead_seconds == 90
        assert rows(path) == {"cache_policy_mode": "keep-alive", "cache_warm_deadline_enabled": "false",
                              "cache_warm_deadline_lead_seconds": "90"}
        with sqlite3.connect(path) as conn:
            conn.execute("CREATE TRIGGER adjust_lead AFTER UPDATE ON pal_runtime_settings "
                         "WHEN NEW.setting_key='cache_warm_deadline_lead_seconds' "
                         "BEGIN UPDATE pal_runtime_settings SET setting_value='180' WHERE setting_key=NEW.setting_key; END")
        changed = configure_cache_reminder_settings_change(store, lead_seconds=60)
        assert len(calls) == 3
        assert changed.previous.lead_seconds == 90 and changed.current.lead_seconds == 180
        assert rows(path)["cache_warm_deadline_lead_seconds"] == "180"
        before = rows(path)
        with pytest.raises(NativeSettingsError) as invalid:
            configure_cache_reminder_settings_change(store, enabled=True, min_prefix_tokens=1023)
        assert invalid.value.status is SettingsCode.INVALID and invalid.value.extent is SettingsExtent.NOT_APPLIED
        assert rows(path) == before
    finally:
        host.close()


def test_native_settings_snapshot_rolls_back_and_refuses_invalid_input(native_module, tmp_path):
    host = NativeModelHost(native_module)
    path = prepare_database(tmp_path / "settings.sqlite")
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        keys = ("second", "first", "missing")
        first = store.patch_snapshot(keys, (("first", "old"), ("second", "other")))
        assert first.previous == (("second", None), ("first", None), ("missing", None))
        assert first.current == (("second", "other"), ("first", "old"), ("missing", None))
        assert store.snapshot(keys) == first.current
        before = rows(path)
        with sqlite3.connect(path) as conn:
            conn.execute("CREATE TRIGGER refuse_second BEFORE UPDATE ON pal_runtime_settings "
                         "WHEN NEW.setting_key='second' BEGIN SELECT RAISE(ABORT,'refuse second'); END")
        for command in (
            ((), (), ""),
            (("first", "first"), (), ""),
            (("first",), (("outside", "new"),), "stamp"),
            (("first",), (("first", "new"), ("first", "changed")), "stamp"),
            (("first",), (("first", "new"),), ""),
            (("first",), (), "unexpected stamp"),
        ):
            receipt, previous, current = host.snapshot_settings(command)
            assert receipt[0] == SettingsCode.INVALID and receipt[3] == SettingsExtent.NOT_APPLIED
            assert not previous and not current
            assert rows(path) == before
        with pytest.raises(NativeSettingsError) as failure:
            store.patch_snapshot(keys, (("first", "lost"), ("second", "refused")))
        assert failure.value.status is SettingsCode.STORAGE
        assert failure.value.extent is SettingsExtent.NOT_APPLIED
        assert rows(path) == before and store.snapshot(keys) == first.current
        with store.selection_transaction():
            store.set("first", "staged")
            with pytest.raises(RuntimeError, match="independent settings snapshot"):
                store.snapshot(keys)
            with pytest.raises(RuntimeError, match="independent settings snapshot"):
                store.patch_snapshot(keys, (("first", "independent"),))
            assert rows(path) == before
        assert store.snapshot(keys)[1] == ("first", "staged")
    finally:
        host.close()


@pytest.mark.parametrize("bad_value", ["CAST(X'FF' AS TEXT)", "X'6162'"])
def test_native_settings_snapshot_invalid_storage_value_refuses_before_commit(native_module, tmp_path, bad_value):
    host = NativeModelHost(native_module)
    path = prepare_database(tmp_path / "settings.sqlite")
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        store.patch_snapshot(("first", "second"), (("first", "old"), ("second", "valid")))
        with sqlite3.connect(path) as conn:
            conn.execute("CREATE TRIGGER corrupt_after_write AFTER UPDATE ON pal_runtime_settings "
                         "WHEN NEW.setting_key='second' BEGIN UPDATE pal_runtime_settings "
                         f"SET setting_value={bad_value} WHERE setting_key='second'; END")
        before = rows(path)
        with pytest.raises(NativeSettingsError) as failure:
            store.patch_snapshot(("first", "second"), (("first", "not committed"), ("second", "attempt")))
        assert failure.value.status is SettingsCode.INVALID
        assert failure.value.extent is SettingsExtent.NOT_APPLIED
        assert rows(path) == before
        assert store.snapshot(("first", "second")) == (("first", "old"), ("second", "valid"))
    finally:
        host.close()


def test_native_settings_snapshot_matches_independent_legacy_cache_cli(native_module, tmp_path):
    import json
    import os
    from pathlib import Path
    import subprocess
    import sys
    from dataclasses import asdict
    from pal.cache_reminder.settings import configure_cache_reminder_settings, read_cache_reminder_settings

    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not legacy:
        pytest.skip("independent legacy oracle root not supplied")
    legacy = Path(legacy).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    root = tmp_path / "portable"
    root.mkdir()
    reference = prepare_database(root / "pal.sqlite3")
    path = prepare_database(tmp_path / "native.sqlite")
    initial = [
        ("cache_policy_mode", "not-recognized", "fixture"),
        ("cache_warm_deadline_enabled", " YES ", "fixture"),
        ("cache_warm_deadline_lead_seconds", " ١_٢٠ ", "fixture"),
        ("cache_warm_deadline_min_prefix_tokens", str(2**140 + 17), "fixture"),
        ("unrelated-setting", "untouched", "fixture"),
    ]
    for database in (reference, path):
        with sqlite3.connect(database) as conn:
            conn.executemany("INSERT INTO pal_runtime_settings VALUES(?,?,?)", initial)
    env = dict(os.environ, PYTHONPATH=str(legacy / "src"))

    def oracle(operation, *args):
        result = subprocess.run([sys.executable, "-m", "pal.main", "core", "cache-reminder", operation,
                                 "--runtime-root", str(root), "--json", *args],
                                cwd=legacy, env=env, capture_output=True, text=True, timeout=15)
        assert result.returncode == 0, result.stderr
        return json.loads(result.stdout)["state"]

    host = NativeModelHost(native_module)
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        assert asdict(read_cache_reminder_settings(store)) == oracle("show")
        for patch, flags in (
            ({"mode": "keep-alive", "enabled": False, "lead_seconds": 45},
             ("--mode", "keep-alive", "--no-enabled", "--lead-seconds", "45")),
            ({"enabled": True, "min_prefix_tokens": 2048},
             ("--enabled", "--min-prefix-tokens", "2048")),
            ({"lead_seconds": 100}, ("--lead-seconds", "100")),
        ):
            assert asdict(configure_cache_reminder_settings(store, **patch)) == oracle("configure", *flags)
            assert rows(path) == rows(reference)
    finally:
        host.close()


def test_native_settings_snapshots_never_mix_concurrent_committed_epochs(native_module, tmp_path):
    from concurrent.futures import ThreadPoolExecutor
    import threading

    host = NativeModelHost(native_module)
    path = prepare_database(tmp_path / "settings.sqlite")
    try:
        store = NativeRuntimeSettingsRepository(host, path)
        keys = ("mode", "epoch")
        store.patch_snapshot(keys, (("mode", "0"), ("epoch", "0")))
        ready = threading.Event()
        finished = threading.Event()

        def writer():
            try:
                with sqlite3.connect(path, timeout=5) as conn:
                    ready.set()
                    for index in range(1, 81):
                        value = str(index)
                        with conn:
                            conn.execute("UPDATE pal_runtime_settings SET setting_value=? WHERE setting_key='mode'", (value,))
                            conn.execute("UPDATE pal_runtime_settings SET setting_value=? WHERE setting_key='epoch'", (value,))
            finally:
                finished.set()

        with ThreadPoolExecutor(max_workers=1) as pool:
            writing = pool.submit(writer)
            assert ready.wait(3)
            observations = []
            while not finished.is_set() or len(observations) < 30:
                snapshot = store.snapshot(keys)
                assert snapshot[0][1] == snapshot[1][1]
                observations.append(snapshot)
            writing.result(timeout=5)
        assert store.snapshot(keys) == (("mode", "80"), ("epoch", "80"))
    finally:
        host.close()


def test_native_live_cache_configuration_uses_same_policy_owner(native_module, tmp_path, monkeypatch):
    import asyncio

    from pal.cache_reminder import settings
    from pal.control.configuration import configuration_endpoint
    from tests.legacy_host.native_profile import _PILOTS
    from pal.foundation.sidecar import SidecarRpcClient
    from pal.packages.process import runtime_lease
    from tests.legacy_host.runtime_app import open_runtime

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)

    def forbidden(*args, **kwargs):
        pytest.fail("live native cache policy entered portable projection")

    monkeypatch.setattr(settings, "_project", forbidden)
    monkeypatch.setattr(settings, "_setting_int", forbidden)
    monkeypatch.setattr(settings, "_setting_bool", forbidden)

    async def run():
        root = tmp_path / "runtime"
        handle = open_runtime(root, native_core=True)
        try:
            assert "cache_reminder.inspect" in handle.core.context.configuration_operations
            assert handle.configuration_service is not None
            with runtime_lease(root):
                await handle.configuration_service.start_async()
                client = SidecarRpcClient(configuration_endpoint(root))
                before = await client.request("cache_reminder.inspect", {})
                assert before["activation"] == "live" and before["state"]["enabled"]
                changed = await client.request("cache_reminder.configure", {"enabled": False, "lead_seconds": 45})
                assert changed["activation"] == "live"
                assert not changed["state"]["enabled"] and changed["state"]["lead_seconds"] == 45
                assert not changed["state"]["timer_scheduled"]
                after = await client.request("cache_reminder.inspect", {})
                assert not after["state"]["enabled"] and after["state"]["lead_seconds"] == 45
                stored = rows(root / "pal.sqlite3")
                assert stored["cache_warm_deadline_enabled"] == "false" and stored["cache_warm_deadline_lead_seconds"] == "45"
                await handle.configuration_service.stop_async()
        finally:
            await handle.stop_async()

    asyncio.run(run())
