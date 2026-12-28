"""Selection owner behavior against the independent portable runtime and SQLite."""
from __future__ import annotations

import sqlite3

from peewee import SqliteDatabase
import pytest

from pal.core.runtime_config import RuntimeConfig
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.models import PalRuntimeSettingModel
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeModelHost, NativeSelectionCode, NativeCatalogCode
from pal.llm.native_settings import NativeRuntimeSettingsRepository, NativeSettingsError, SettingsCode, SettingsExtent
from pal.llm.repository import RuntimeSettingRepository
from pal.llm.runtime import LLMRuntime, EndpointResolver
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_model_settings import prepare_database, rows


@pytest.mark.parametrize("initial", ["b", "missing", None])
def test_selection_snapshot_matches_portable_runtime(native_module, tmp_path, initial, monkeypatch):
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
                return EndpointResolver(endpoints=(endpoint("c", supports_vision=False), endpoint("a"), endpoint("b")))
            legacy = LLMRuntime(catalog(), legacy_settings, endpoint_invoker=legacy_invoker,
                                config=RuntimeConfig(runtime_root=tmp_path))
            native = LLMRuntime(catalog(), native_settings, endpoint_invoker=native_invoker,
                                config=RuntimeConfig(runtime_root=tmp_path))
            try:
                def compare():
                    left = legacy.snapshot_turn_settings()
                    with monkeypatch.context() as patch:
                        patch.setattr(native, "_effort_declaration", forbidden)
                        patch.setattr(native_settings, "capture_selection", forbidden)
                        right = native.snapshot_turn_settings()
                    assert list(left.thinking_levels.items()) == list(right.thinking_levels.items())
                    assert legacy.active_endpoint_id == native.active_endpoint_id
                    assert legacy.think_level == native.think_level
                    assert legacy._observed_configured_selection == native._observed_configured_selection
                    assert rows(legacy_path) == rows(native_path)
                    for preferred in (None, "a", "b", "c", "missing", " "):
                        for vision in (False, True):
                            for fallback in ("enabled", "none"):
                                query = dict(preferred_endpoint_id=preferred, requires_vision=vision, endpoint_fallback_policy=fallback)
                                assert [ep.endpoint_id for ep in native._enabled_endpoints_for_preference(**query)] == [
                                    ep.endpoint_id for ep in legacy._enabled_endpoints_for_preference(**query)]
                compare()
                # The facade view is not the route authority.
                observed = native.active_endpoint_id
                try:
                    native.active_endpoint_id = "c"
                    assert [ep.endpoint_id for ep in native._enabled_endpoints_for_preference()] == [
                        ep.endpoint_id for ep in legacy._enabled_endpoints_for_preference()]
                    assert getattr(native.active_endpoint(), "endpoint_id", None) == getattr(legacy.active_endpoint(), "endpoint_id", None)
                finally:
                    native.active_endpoint_id = observed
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


def test_native_effort_publishes_only_after_storage(native_module, tmp_path):
    path = prepare_database(tmp_path / "native.sqlite")
    host = NativeModelHost(native_module)
    try:
        settings = NativeRuntimeSettingsRepository(host, path)
        settings.set_active_llm_endpoint_id("b")
        entries = tuple((key, ("low", "high"), ("low", "high"), "low") for key in ("a", "b"))
        settings.set_think_level("b", "high")
        _, view, _, _ = settings.capture_selection(entries, inventory=True)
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


def test_native_selection_transaction_pins_effects_until_authorized_commit(native_module, tmp_path):
    path = prepare_database(tmp_path / "native.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    try:
        settings = NativeRuntimeSettingsRepository(host, path)
        settings.set_active_llm_endpoint_id("a")
        entries = tuple((key, ("low", "high"), ("low", "high"), "low") for key in ("a", "b"))
        settings.capture_selection(entries, inventory=True)
        spec = LLMEndpointSpec.from_value(endpoint("b"))
        catalogue = tuple((key, "fixture", "origin", False, False, False, (), ("low", "high")) for key in ("a", "b"))
        initial = host.configure_catalog(0, catalogue)
        assert initial.code is NativeCatalogCode.OK and initial.generation == 1
        assert host.owns_selection_transaction
        # Exercise the real native economic owner without any provider I/O.
        from time import monotonic
        from pal.llm.cache_capabilities import KeepaliveProfile
        from pal.llm.cache_keepalive import NativeCacheKeepalive, NativeAnthropicKeepaliveMaterial
        from pal.llm.native_anthropic_evidence import NativeKeepaliveToken
        from tests.test_cache_keepalive import usage
        account = NativeCacheKeepalive(host)
        assert account.capture(epoch="epoch", endpoint_id="a", binding="binding", scope_key="scope",
            turn_id="turn", profile=KeepaliveProfile(.1, 1.25, 5., 1800, 16, 2.),
            usage=usage(0, 40000), started_at=monotonic(), provider="fixture",
            native=NativeAnthropicKeepaliveMaterial(NativeKeepaliveToken(1)))
        assert account.snapshot("binding")["eligible"]

        def prepare(expected="a", generation=1):
            return host.prepare_selection("default_assembly", spec, expected, "high", "fixture", generation)

        refused = prepare("wrong")
        assert refused.code is NativeSelectionCode.CONFLICT and not refused.access_settled
        assert account.snapshot("binding")["eligible"]

        prepared = prepare()
        assert prepared.code is NativeSelectionCode.OK and prepared.ticket
        assert prepared.access_settled and not prepared.access_rearmed
        assert prepared.keepalive_cleared and prepared.transport_retired
        assert not account.snapshot("binding")["eligible"]
        assert not prepared.settings_committed and not prepared.published
        assert rows(path)["active_llm_endpoint_id"] == "a"
        assert prepare().code is NativeSelectionCode.BUSY
        assert host.configure_catalog(1, catalogue).code is NativeCatalogCode.BUSY
        assert host.finish_selection(prepared.ticket + 1, "fixture", 1).code is NativeSelectionCode.INVALID
        wrong_generation = host.finish_selection(prepared.ticket, "fixture", 2)
        assert wrong_generation.code is NativeSelectionCode.CONFLICT and wrong_generation.transport_retired
        assert not wrong_generation.published
        assert rows(path)["think_level:b"] == "low"
        assert host.finish_selection(prepared.ticket, "fixture", 1).code is NativeSelectionCode.INVALID

        prepared = prepare()
        with sqlite3.connect(path) as db:
            db.execute("UPDATE pal_runtime_settings SET setting_value='external' WHERE setting_key='active_llm_endpoint_id'")
        refused = host.finish_selection(prepared.ticket, "fixture", 1)
        assert refused.code is NativeSelectionCode.CONFLICT and not refused.settings_committed
        assert rows(path)["think_level:b"] == "low"
        settings.capture_selection(entries, inventory=True)

        prepared = prepare("external")
        aborted = host.finish_selection(prepared.ticket, "", 0, abort=True)
        assert aborted.code is NativeSelectionCode.OK and not aborted.published and aborted.transport_retired
        assert rows(path)["active_llm_endpoint_id"] == "external"

        prepared = prepare("external")
        with sqlite3.connect(path) as db:
            db.execute("CREATE TRIGGER refuse_model BEFORE UPDATE ON pal_runtime_settings "
                       "WHEN NEW.setting_key='active_llm_endpoint_id' "
                       "BEGIN SELECT RAISE(ABORT,'fixture refusal'); END")
        refused = host.finish_selection(prepared.ticket, "fixture", 1)
        assert refused.code is NativeSelectionCode.STORAGE and not refused.settings_committed
        assert refused.setting[1] == ("a", "external", "low")
        assert rows(path)["think_level:b"] == "low"
        with sqlite3.connect(path) as db:
            db.execute("DROP TRIGGER refuse_model")
        prepared = prepare("external")
        committed = host.finish_selection(prepared.ticket, "fixture", 1)
        assert committed.code is NativeSelectionCode.OK and committed.settings_committed and committed.published
        assert committed.setting[1] == ("b", "b", "high")
        assert rows(path)["think_level:b"] == "high"
    finally:
        host.close()


def test_native_selection_commit_is_one_terminal_operation(native_module, tmp_path):
    """The caller cannot forget to finish/abort the model settings transaction."""
    path = prepare_database(tmp_path / "native.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    try:
        settings = NativeRuntimeSettingsRepository(host, path)
        settings.set_active_llm_endpoint_id("a")
        entries = tuple((key, ("low", "high"), ("low", "high"), "low") for key in ("a", "b"))
        settings.capture_selection(entries, inventory=True)
        spec = LLMEndpointSpec.from_value(endpoint("b"))
        catalogue = tuple((key, "fixture", "origin", False, False, False, (), ("low", "high")) for key in ("a", "b"))
        assert host.configure_catalog(0, catalogue).code is NativeCatalogCode.OK

        def select(observed="a", generation=1):
            return host.commit_selection("default_assembly", spec, observed, "high", "fixture", generation)

        stale = select(generation=2)
        assert stale.code is NativeSelectionCode.CONFLICT and not stale.access_settled
        wrong = select("wrong")
        assert wrong.code is NativeSelectionCode.CONFLICT and not wrong.access_settled
        invalid = host.commit_selection("default_assembly", spec, "a", "invalid", "fixture", 1)
        assert invalid.code is NativeSelectionCode.INVALID and not invalid.access_settled
        assert rows(path)["active_llm_endpoint_id"] == "a"

        with sqlite3.connect(path) as db:
            db.execute("CREATE TRIGGER refuse_model BEFORE UPDATE ON pal_runtime_settings "
                       "WHEN NEW.setting_key='active_llm_endpoint_id' "
                       "BEGIN SELECT RAISE(ABORT,'fixture refusal'); END")
        refused = select()
        assert refused.code is NativeSelectionCode.STORAGE and not refused.settings_committed
        assert refused.ticket == 0 and refused.access_settled and refused.transport_retired
        assert not refused.published
        assert rows(path)["active_llm_endpoint_id"] == "a"
        assert rows(path)["think_level:b"] == "low"
        with sqlite3.connect(path) as db:
            db.execute("DROP TRIGGER refuse_model")
        committed = select()
        assert committed.code is NativeSelectionCode.OK and committed.ticket == 0
        assert committed.settings_committed and committed.published and committed.transport_retired
        assert committed.setting[1] == ("b", "b", "high")
        assert rows(path)["active_llm_endpoint_id"] == "b"
        assert rows(path)["think_level:b"] == "high"
        assert select().code is NativeSelectionCode.CONFLICT
        # The successful command retired all transaction state rather than
        # handing an unfinished operation back to the application.
        assert host.configure_catalog(1, catalogue).code is NativeCatalogCode.OK
    finally:
        host.close()


def test_catalogue_effort_commit_refuses_stale_and_unregistered_levels(native_module, tmp_path, monkeypatch):
    path = prepare_database(tmp_path / "native.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, path)
    settings.set_active_llm_endpoint_id("a")
    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=lambda *_: pytest.fail("effort is local configuration")),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(endpoint("a"), endpoint("b"))), settings,
                         config=RuntimeConfig(runtime_root=tmp_path), endpoint_invoker=invoker)
    try:
        generation = runtime.cache_profile_generation
        assert host.owns_catalogue_effort
        choices = runtime._thinking_levels(runtime.active_endpoint())
        before = rows(path)
        stale, _, _, _ = settings.write_catalogue_effort(generation + 1, "a", "high")
        assert stale == NativeCatalogCode.STALE
        missing, _, _, _ = settings.write_catalogue_effort(generation, "missing", "high")
        assert missing == NativeCatalogCode.INVALID
        invalid, selected, declared, _ = settings.write_catalogue_effort(generation, "a", "invalid")
        assert invalid == NativeCatalogCode.INVALID and selected == "a" and declared == choices
        assert rows(path) == before
        frozen_cache = runtime.cache_policy_snapshot()
        candidate = runtime._endpoint_by_id("b")
        preparation = host.prepare_selection("default_assembly", LLMEndpointSpec.from_value(candidate), "a",
            "high", runtime._endpoint_config_digest(candidate), generation)
        assert preparation.code is NativeSelectionCode.OK and preparation.ticket
        busy, _, _, _ = settings.write_catalogue_effort(generation, "a", "high")
        assert busy == NativeCatalogCode.BUSY and rows(path) == before
        assert settings.capture_catalogue_settings(generation, inventory=True)[0] == NativeCatalogCode.BUSY
        assert runtime.cache_policy_snapshot() == frozen_cache
        assert host.finish_selection(preparation.ticket, "", 0, abort=True).code is NativeSelectionCode.OK

        def forbidden(*args, **kwargs):
            pytest.fail("strict effort write entered former Python admission or split setting path")

        monkeypatch.setattr(runtime, "_thinking_levels", forbidden)
        monkeypatch.setattr(runtime, "_effort_policy_facts", forbidden)
        monkeypatch.setattr(settings, "write_admitted_effort", forbidden)
        monkeypatch.setattr(settings, "set_think_level", forbidden)
        with pytest.raises(ValueError, match="invalid think level"):
            runtime.set_think_level("unknown")
        with pytest.raises(RuntimeError, match="cannot commit inside a plugin settings batch"):
            with settings.selection_transaction():
                runtime.set_think_level("high")
        assert runtime.set_think_level(" HIGH ") == "high"
        assert runtime.think_level == rows(path)["think_level:a"] == "high"
        assert runtime.set_think_level("low", endpoint_id="b") == "low"
        assert rows(path)["think_level:b"] == "low"
        assert runtime.think_level == "high"

        with sqlite3.connect(path) as db:
            db.execute("CREATE TRIGGER refuse_effort BEFORE UPDATE ON pal_runtime_settings "
                       "WHEN NEW.setting_key='think_level:a' "
                       "BEGIN SELECT RAISE(ABORT,'fixture refusal'); END")
        with pytest.raises(NativeSettingsError) as failure:
            runtime.set_think_level("low")
        assert failure.value.extent is SettingsExtent.NOT_APPLIED
        assert runtime.think_level == rows(path)["think_level:a"] == "high"
    finally:
        runtime.close()


def test_catalogue_output_query_matches_portable_limits_without_facade_route(native_module, tmp_path, monkeypatch):
    from tests.test_model_switch import Settings
    sources = (endpoint("a"), endpoint("b", max_output_tokens=None, context_window=32000),
               endpoint("c", max_output_tokens=None, context_window=None),
               endpoint("d", max_output_tokens=None, context_window=100000))
    config = RuntimeConfig(runtime_root=tmp_path, fallback_max_output_tokens=2048)
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "native.sqlite"))
    settings.set_active_llm_endpoint_id("a")

    def forbidden(*args, **kwargs):
        pytest.fail("an output-limit query must not select a Python route or perform provider I/O")

    native = LLMRuntime(EndpointResolver(endpoints=sources), settings, config=config,
        endpoint_invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
            native_model_host=host, native_model_auto=True, native_model_required=True,
            native_projection_bridge=NativeProjectionBridge(host, direct=True)))
    portable = LLMRuntime(EndpointResolver(endpoints=sources), Settings("a"), config=config,
        endpoint_invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden)))
    try:
        generation = native.cache_profile_generation
        assert host.owns_catalogue_output
        monkeypatch.setattr(native, "_enabled_endpoints_for_preference", forbidden)
        for preferred in (None, "a", "b", "c", "d", "missing", " ", " b "):
            assert native.resolve_max_output_tokens(preferred_endpoint_id=preferred) == portable.resolve_max_output_tokens(preferred_endpoint_id=preferred)
            with monkeypatch.context() as patch:
                patch.setattr(native, "resolve_max_output_tokens", forbidden)
                for requested in (None, 1, 8192, 65536, 2**100):
                    assert native.resolve_output_budget(preferred_endpoint_id=preferred, requested=requested) == portable.resolve_output_budget(
                        preferred_endpoint_id=preferred, requested=requested)
        for requested in (0, -1):
            with pytest.raises(ValueError, match="Requested output budget must be positive"):
                native.resolve_output_budget(requested=requested)
        assert host.read_catalogue_output((generation + 1, "a", None, 2048))[0] == NativeCatalogCode.STALE
        assert host.read_catalogue_output((generation, "a", 0, 2048))[0] == NativeCatalogCode.INVALID
        assert host.read_catalogue_output((generation, "b", None, 2048)) == (NativeCatalogCode.OK, 32000, 32000)
        assert native.resolve_output_budget(preferred_endpoint_id="c") == 2048
    finally:
        native.close()
        portable.close()


def test_catalogue_settings_capture_owns_order_and_generation(native_module, tmp_path, monkeypatch):
    path = prepare_database(tmp_path / "native.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, path)
    settings.set_active_llm_endpoint_id("a")
    sources = (endpoint("b"), endpoint("a"), endpoint("c"))
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda *_: pytest.fail("unexpected provider I/O")),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=sources), settings, endpoint_invoker=invoker,
                         config=RuntimeConfig(runtime_root=tmp_path))
    try:
        generation = runtime.cache_profile_generation
        assert host.owns_catalogue_settings
        before = rows(path)
        assert settings.capture_catalogue_settings(generation + 1, inventory=True)[0] == NativeCatalogCode.STALE
        assert rows(path) == before

        def forbidden(*args, **kwargs):
            pytest.fail("catalogue capture rebuilt its declarations in Python")

        monkeypatch.setattr(runtime, "_effort_declaration", forbidden)
        monkeypatch.setattr(settings, "capture_selection", forbidden)
        assert tuple(runtime.snapshot_turn_settings().thinking_levels) == ("b", "a", "c")
        assert runtime.active_endpoint_id == "a"
        with settings.selection_transaction():
            with pytest.raises(RuntimeError, match="selection capture cannot run inside a plugin settings batch"):
                runtime.snapshot_turn_settings()
        # A coherent configuration replacement publishes the new ordering
        # together with its new catalogue generation.
        runtime.endpoint_resolver.endpoints = tuple(reversed(sources))
        runtime.refresh_llm_endpoints()
        assert runtime.cache_profile_generation > generation
        assert tuple(runtime.snapshot_turn_settings().thinking_levels) == ("c", "a", "b")
        assert settings.capture_catalogue_settings(generation, inventory=True)[0] == NativeCatalogCode.STALE
        # The actual native declaration refusal carries the exact diagnostic
        # choices, without re-entering Python's binding policy.
        facts = runtime._native_catalog_facts(runtime.endpoint_resolver.endpoints, runtime.model_adapters,
                                             runtime.model_hooks, runtime.provider_response_hooks)
        invalid = []
        for row in facts:
            if row[0] == "b":
                rules = row[9]
                row = (*row[:9], (rules[0], rules[1], ("low",), rules[3]), *row[10:])
            invalid.append(row)
        publication = host.configure_catalog(runtime.cache_profile_generation, tuple(invalid))
        assert publication.code is NativeCatalogCode.OK
        runtime.cache_profile_generation = publication.generation
        code, refused, allowed, cache = settings.capture_catalogue_settings(publication.generation, inventory=True)
        assert code == NativeCatalogCode.OK and refused[2] == "b" and allowed == ("low",)
        with pytest.raises(ValueError, match="endpoint b declares unsupported thinking levels; allowed: low"):
            runtime.snapshot_turn_settings()
        assert runtime.active_endpoint_id == "a"
    finally:
        runtime.close()


def test_catalogue_effort_read_separates_status_from_explicit_inventory_repair(native_module, tmp_path, monkeypatch):
    from tests.test_model_switch import Settings
    path = prepare_database(tmp_path / "native.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, path)
    settings.set_active_llm_endpoint_id("a")
    sources = (endpoint("b"), endpoint("a"))
    config = RuntimeConfig(runtime_root=tmp_path)

    def forbidden(*args, **kwargs):
        pytest.fail("catalogue effort read unexpectedly rebuilt Python policy or performed provider I/O")

    runtime = LLMRuntime(EndpointResolver(endpoints=sources), settings, config=config,
        endpoint_invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
            native_model_host=host, native_model_auto=True, native_model_required=True,
            native_projection_bridge=NativeProjectionBridge(host, direct=True)))
    portable = LLMRuntime(EndpointResolver(endpoints=sources), Settings("a"), config=config,
        endpoint_invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden)))
    try:
        assert host.owns_catalogue_effort_read
        generation = runtime.cache_profile_generation
        with sqlite3.connect(path) as db:
            db.execute("DELETE FROM pal_runtime_settings WHERE setting_key='think_level:b'")
        before = rows(path)
        assert settings.read_catalogue_effort(generation + 1, None, inventory=True)[0] == NativeCatalogCode.STALE
        with monkeypatch.context() as patch:
            patch.setattr(runtime, "_thinking_levels", forbidden)
            patch.setattr(runtime, "_effort_policy_facts", forbidden)
            patch.setattr(runtime, "_effort_declaration", forbidden)
            patch.setattr(settings, "resolve_model_effort", forbidden)
            patch.setattr(settings, "resolve_model_effort_batch", forbidden)
            for preferred in (None, "a", "b", "missing", " "):
                assert runtime.thinking_status(preferred) == portable.thinking_status(preferred)
            assert rows(path) == before
            assert "think_level:b" not in rows(path)
            assert list(runtime.thinking_levels_snapshot().items()) == [("b", "low"), ("a", "low")]
            assert rows(path)["think_level:b"] == "low"
        # A plugin's explicit staged settings are a separate owner; the
        # status path must not ignore their uncommitted values.
        with settings.selection_transaction():
            settings.set_think_level("b", "high")
            assert runtime.thinking_status("b")["current"] == "high"
            assert rows(path)["think_level:b"] == "low"
            with pytest.raises(RuntimeError, match="cannot bypass a plugin settings batch"):
                settings.read_catalogue_effort(generation, "b", inventory=False)
        assert runtime.thinking_status("b")["current"] == "high"
        assert runtime.think_level == "low"
        with sqlite3.connect(path) as db:
            db.execute("DELETE FROM pal_runtime_settings WHERE setting_key='think_level:b'")
            db.execute("UPDATE pal_runtime_settings SET setting_value=CAST(X'FF' AS TEXT) WHERE setting_key='think_level:a'")
        with pytest.raises(NativeSettingsError) as refused:
            runtime.thinking_levels_snapshot()
        assert refused.value.status is SettingsCode.INVALID
        with sqlite3.connect(path) as db:
            assert db.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='think_level:b'").fetchone() == ("low",)
        assert runtime.think_level == "low"
    finally:
        runtime.close()
        portable.close()


@pytest.mark.parametrize("initial", ["a", "missing", None])
def test_passive_native_catalogue_view_owns_order_and_selection(native_module, tmp_path, monkeypatch, initial):
    from pal.llm.capabilities import LLMIntrospectionProvider
    from pal.llm.native_model_service import NativeBudgetError, BudgetCode
    from pal.shared import IntrospectionCall

    def forbidden(*args, **kwargs):
        pytest.fail("passive catalogue inspection invoked or recomputed an endpoint")

    path = prepare_database(tmp_path / "settings.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, path)
    if initial is not None:
        settings.set_active_llm_endpoint_id(initial)
    sources = (endpoint("b", display_name="Public B", priority=-7, supports_vision=False), endpoint("a"), endpoint("c"))
    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=sources), settings, endpoint_invoker=invoker,
                         config=RuntimeConfig(runtime_root=tmp_path))
    try:
        assert host.owns_catalogue_view
        generation = runtime.cache_profile_generation
        original = host.read_catalogue_view(generation)
        selected, effective = original.selected, original.effective
        assert [entry[0] for entry in original.entries] == ["b", "a", "c"]
        assert [entry.endpoint_id for entry in original.presentations] == ["b", "a", "c"]
        assert original.presentations[0].display_name == "Public B"
        assert original.presentations[0].priority == -7
        assert not original.presentations[0].supports_vision
        assert all(not hasattr(entry, "credential_ref") and not hasattr(entry, "base_url") for entry in original.presentations)
        assert selected == runtime.active_endpoint_id
        assert effective == (selected if selected in {"a", "b", "c"} else None)
        before = rows(path)
        with pytest.raises(NativeBudgetError) as error:
            host.read_catalogue_view(generation + 1)
        assert error.value.code is BudgetCode.STALE_CATALOG

        # Facade order and stale scalar selection cannot become native facts.
        runtime.endpoint_resolver.endpoints = tuple(reversed(sources))
        runtime.active_endpoint_id = "foreign-facade"
        monkeypatch.setattr(runtime.endpoint_resolver, "enabled", forbidden)
        monkeypatch.setattr(runtime.endpoint_resolver, "primary", forbidden)
        monkeypatch.setattr(runtime, "refresh_runtime_settings", forbidden)
        monkeypatch.setattr(runtime, "refresh_llm_endpoints", forbidden)
        calls = 0
        read = host.read_catalogue_view

        def count(value):
            nonlocal calls
            calls += 1
            return read(value)

        monkeypatch.setattr(host, "read_catalogue_view", count)
        provider = LLMIntrospectionProvider(runtime)
        report = provider.inspect(IntrospectionCall(name="inspect_llm", args={"all_endpoints": True})).structured
        assert calls == 1
        assert report["configured_active_endpoint_id"] == selected
        assert report["effective_primary_endpoint_id"] == effective
        assert [row["endpoint_id"] for row in report["endpoints"]] == ["b", "a", "c"]
        assert all(row["label"] == row["endpoint_id"] + (" (active)" if row["endpoint_id"] == effective else "")
                   for row in report["endpoints"])
        assert rows(path) == before

        # Independent legacy-process oracle when the pinned worktree is
        # supplied. Compare public model facts, not process-lifetime usage.
        import os
        if legacy_root := os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT"):
            import json
            import subprocess
            import sys
            from pathlib import Path
            legacy = Path(legacy_root).resolve()
            program = """
import json, sys
from pathlib import Path
from pal.llm import capabilities
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.runtime import LLMRuntime, EndpointResolver
from pal.shared import IntrospectionCall
from tests.test_llm_usage import _Settings
assert Path(capabilities.__file__).resolve().is_relative_to(Path(sys.argv[1]) / "src")
value = json.load(sys.stdin)
runtime = LLMRuntime(EndpointResolver(endpoints=tuple(LLMEndpointSpec.from_value(row) for row in value["endpoints"])),
                     _Settings(active_endpoint_id=value["initial"], think_level="low"))
try:
    report = capabilities.LLMIntrospectionProvider(runtime).inspect(IntrospectionCall(name="inspect_llm")).structured
    for row in report["endpoints"]:
        row.pop("usage", None)
    print(json.dumps({key: report[key] for key in ("configured_active_endpoint_id", "effective_primary_endpoint_id", "endpoints")}))
finally:
    runtime.close()
"""
            oracle = subprocess.run([sys.executable, "-c", program, str(legacy)],
                cwd=legacy, env={**os.environ, "PYTHONPATH": os.pathsep.join((str(legacy / "src"), str(legacy)))},
                input=json.dumps({"initial": initial, "endpoints": [LLMEndpointSpec.from_value(item).to_payload() for item in sources]}),
                text=True, capture_output=True, timeout=10, check=True)
            facts = {key: report[key] for key in ("configured_active_endpoint_id", "effective_primary_endpoint_id", "endpoints")}
            facts["endpoints"] = [{key: value for key, value in item.items() if key != "usage"} for item in report["endpoints"]]
            assert json.loads(json.dumps(facts)) == json.loads(oracle.stdout)

        # The native inventory is complete and remains independent of the
        # mutable resolver presentation, including its display details.
        runtime.endpoint_resolver.endpoints = sources[:1]
        sources[0].display_name = "foreign"
        sources[0].priority = -40
        assert runtime.catalogue_snapshot().endpoints == original.presentations
        assert [item["endpoint_id"] for item in provider.inspect(IntrospectionCall(name="inspect_llm", args={"all_endpoints": True})).structured["endpoints"]] == ["b", "a", "c"]
    finally:
        runtime.close()
        host.close()


def test_native_cache_policy_is_frozen_with_catalogue_and_joined_turn_settings(native_module, tmp_path, monkeypatch):
    from pal.llm.native_model_service import NativeBudgetError, BudgetCode

    def forbidden(*args, **kwargs):
        pytest.fail("native cache snapshot recomputed Python policy or invoked a provider")

    path = prepare_database(tmp_path / "cache.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, path)
    settings.set_active_llm_endpoint_id("a")
    sources = (endpoint("b", capabilities_blob={}),
               endpoint("a", capabilities_blob={"prompt_cache": {"enabled": False}}))
    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=sources), settings, endpoint_invoker=invoker,
                         config=RuntimeConfig(runtime_root=tmp_path))
    try:
        generation = runtime.cache_profile_generation
        assert host.owns_catalogue_cache_snapshot
        first = runtime.cache_policy_snapshot()
        assert tuple(first) == ("b", "a")
        assert first["b"]["policy"] == {"origin": "default", "generation": str(generation)}
        assert first["a"]["policy"] == {"enabled": False, "origin": "endpoint", "generation": str(generation)}
        assert first["a"]["model_id"] == sources[1].model_id
        with pytest.raises(NativeBudgetError) as error:
            host.read_catalogue_cache_snapshot(generation + 1)
        assert error.value.code is BudgetCode.STALE_CATALOG

        declared = runtime._native_catalog_facts(sources, runtime.model_adapters,
                                                runtime.model_hooks, runtime.provider_response_hooks)
        invalid = tuple((*row[:14], (*row[14][:2], "[]"), *row[15:]) if row[0] == "a" else row for row in declared)
        assert host.configure_catalog(generation, invalid).code is NativeCatalogCode.INVALID
        assert runtime.cache_policy_snapshot() == first

        changed = runtime.cache_policy_snapshot()
        changed["a"]["policy"]["enabled"] = True
        assert runtime.cache_policy_snapshot() == first
        # A mutable fixture projection cannot re-author a frozen generation.
        sources[0].capabilities_blob = {"prompt_cache": {"enabled": False}}
        assert runtime.cache_policy_snapshot() == first
        with monkeypatch.context() as patch:
            patch.setattr(runtime, "cache_policy_snapshot", forbidden)
            patch.setattr(host, "read_catalogue_cache_snapshot", forbidden)
            snapshot = runtime.snapshot_turn_settings()
            assert snapshot.cache_policy == first and tuple(snapshot.thinking_levels) == ("b", "a")

        # Explicit committed refresh replaces only the new generation.
        runtime.refresh_llm_endpoints()
        assert runtime.cache_profile_generation > generation
        next_snapshot = runtime.cache_policy_snapshot()
        assert next_snapshot["b"]["policy"]["enabled"] is False
        assert next_snapshot["b"]["policy"]["generation"] == str(runtime.cache_profile_generation)
        assert first["b"]["policy"]["origin"] == "default"
        with pytest.raises(NativeBudgetError) as stale:
            host.read_catalogue_cache_snapshot(generation)
        assert stale.value.code is BudgetCode.STALE_CATALOG

        import os
        if legacy_root := os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT"):
            import json
            import subprocess
            import sys
            from pathlib import Path
            legacy = Path(legacy_root).resolve()
            program = """
import json, sys
from pathlib import Path
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm import runtime as module
from tests.test_llm_usage import _Settings
assert Path(module.__file__).resolve().is_relative_to(Path(sys.argv[1]) / "src")
value = json.load(sys.stdin)
runtime = module.LLMRuntime(module.EndpointResolver(endpoints=tuple(LLMEndpointSpec.from_value(row) for row in value["endpoints"])),
                            _Settings(active_endpoint_id="a", think_level="low"))
try:
    runtime.cache_profile_generation = value["generation"]
    print(json.dumps(runtime.cache_policy_snapshot()))
finally:
    runtime.close()
"""
            result = subprocess.run([sys.executable, "-c", program, str(legacy)], cwd=legacy,
                env={**os.environ, "PYTHONPATH": os.pathsep.join((str(legacy / "src"), str(legacy)))},
                input=json.dumps({"generation": runtime.cache_profile_generation,
                                  "endpoints": [LLMEndpointSpec.from_value(item).to_payload() for item in sources]}),
                text=True, capture_output=True, check=True, timeout=10)
            assert json.loads(result.stdout) == next_snapshot
    finally:
        runtime.close()
        host.close()

def test_committed_public_metadata_uses_native_catalogue(native_module, tmp_path, monkeypatch):
    from pal.llm import runtime as runtime_module
    from pal.llm.native_model_service import NativeBudgetError, BudgetCode

    def forbidden(*args, **kwargs):
        pytest.fail("committed metadata recomputed policy or invoked a provider")

    path = prepare_database(tmp_path / "metadata.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, path)
    settings.set_active_llm_endpoint_id("a")
    wide = 2**1200
    sources = (endpoint("b"), endpoint("a", capabilities_blob={
        "prompt_cache": {"enabled": False}, "catalog_extension": {"wide": wide, "exact": "中文"},
    }), endpoint("c", model="gpt-5.6-sol"))
    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=sources), settings, endpoint_invoker=invoker,
                         config=RuntimeConfig(runtime_root=tmp_path))
    try:
        assert host.owns_catalogue_metadata
        generation = runtime.cache_profile_generation
        declared = runtime._native_catalog_facts(sources, runtime.model_adapters,
                                                runtime.model_hooks, runtime.provider_response_hooks)
        before = rows(path)
        preferred = (None, "a", "b", "c", "missing", " ")
        expected = [runtime.metadata(preferred_endpoint_id=key).to_payload() for key in preferred]
        assert expected[0]["endpoint_id"] == "a"
        assert expected[1] == expected[0]
        assert expected[4]["model_id"] is None and expected[5]["model_id"] is None
        selected, facts = host.read_catalogue_metadata(generation, "a")
        assert selected == "a" and facts is not None
        row = next(row for row in declared if row[0] == "a")
        assert facts["replay_compatible_bindings"] == [list(item) for item in row[15][2]]
        assert facts["replay_compatible_bindings"]
        assert facts["capabilities"]["catalog_extension"]["wide"] == wide
        assert facts["context_window"] == sources[1].context_window
        invalid = tuple((*row[:15], (*row[15][:2], (), row[15][3])) if row[0] == "a" else row for row in declared)
        assert host.configure_catalog(generation, invalid).code is NativeCatalogCode.INVALID
        assert host.read_catalogue_metadata(generation, "a") == (selected, facts)
        import json
        malformed = json.loads(row[15][3])
        malformed["thinking_levels"] = ["foreign-level"]
        invalid = tuple((*row[:15], (*row[15][:3], json.dumps(malformed))) if row[0] == "a" else row for row in declared)
        assert host.configure_catalog(generation, invalid).code is NativeCatalogCode.INVALID
        assert host.read_catalogue_metadata(generation, "a") == (selected, facts)
        with pytest.raises(NativeBudgetError) as stale:
            host.read_catalogue_metadata(generation + 1, None)
        assert stale.value.code is BudgetCode.STALE_CATALOG

        # Deliberately poison the previous policy and route readers after
        # a committed publication: the native owner must answer instead.
        runtime.endpoint_resolver.endpoints = tuple(reversed(sources))
        runtime.active_endpoint_id = "foreign-facade"
        with monkeypatch.context() as patch:
            patch.setattr(runtime_module, "compatible_replay_bindings", forbidden)
            patch.setattr(runtime_module, "native_origin", forbidden)
            patch.setattr(invoker, "model_binding_policy", forbidden)
            patch.setattr(runtime, "_enabled_endpoints_for_preference", forbidden)
            patch.setattr(runtime, "_effort_policy_facts", forbidden)
            patch.setattr(runtime, "_endpoint_by_id", forbidden)
            patch.setattr(runtime, "_native_direct_for", forbidden)
            patch.setattr(runtime_module, "endpoint_output_upper_limit", forbidden)
            assert [runtime.metadata(preferred_endpoint_id=key).to_payload()
                    for key in preferred] == expected
        assert rows(path) == before

        import os
        if legacy_root := os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT"):
            import json
            import subprocess
            import sys
            from pathlib import Path
            legacy = Path(legacy_root).resolve()
            program = """
import json, sys
from pathlib import Path
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm import runtime as module
from tests.test_llm_usage import _Settings
assert Path(module.__file__).resolve().is_relative_to(Path(sys.argv[1]) / "src")
value = json.load(sys.stdin)
runtime = module.LLMRuntime(module.EndpointResolver(endpoints=tuple(LLMEndpointSpec.from_value(row) for row in value["endpoints"])),
                            _Settings(active_endpoint_id="a", think_level="low"))
try:
    print(json.dumps([runtime.metadata(preferred_endpoint_id=key).to_payload() for key in value["preferred"]]))
finally:
    runtime.close()
"""
            result = subprocess.run([sys.executable, "-c", program, str(legacy)], cwd=legacy,
                env={**os.environ, "PYTHONPATH": os.pathsep.join((str(legacy / "src"), str(legacy)))},
                input=json.dumps({"preferred": preferred,
                                  "endpoints": [LLMEndpointSpec.from_value(item).to_payload() for item in sources]}),
                text=True, capture_output=True, check=True, timeout=10)
            actual = json.loads(json.dumps(expected))
            oracle = json.loads(result.stdout)
            for left, right in zip(actual, oracle, strict=True):
                left["capabilities"].pop("_pal_native_direct_projection", None)
                # The earlier portable layout had no explicit append
                # relation; native's bound model policy supplies it.
                if "effort_append_from" not in right:
                    left.pop("effort_append_from", None)
                assert left == right

        # Committed public display belongs to Native, not the mutable
        # resolver DTO. This cannot authorize a generation.
        runtime.endpoint_resolver.endpoints = sources[:1]
        assert runtime.metadata(preferred_endpoint_id="a").to_payload() == expected[1]
        sources[0].context_window = 150000
        sources[0].capabilities_blob = {"catalog_extension": {"changed": True}}
        sources[0].display_name = "Refreshed B"
        assert runtime.metadata(preferred_endpoint_id="b").to_payload() == expected[2]
        runtime.endpoint_resolver.endpoints = sources
        runtime.refresh_llm_endpoints()
        assert runtime.cache_profile_generation > generation
        refreshed = runtime.metadata(preferred_endpoint_id="b").to_payload()
        assert refreshed["context_window"] == 150000
        assert refreshed["capabilities"]["catalog_extension"] == {"changed": True}
        public = runtime.catalogue_snapshot().endpoint("b")
        assert public is not None and public.context_window == 150000 and public.display_name == "Refreshed B"
        assert expected[2]["context_window"] != 150000
        with pytest.raises(NativeBudgetError) as stale:
            host.read_catalogue_metadata(generation, "b")
        assert stale.value.code is BudgetCode.STALE_CATALOG
    finally:
        runtime.close()
        host.close()


def test_actual_native_reminder_observation_uses_one_committed_model_read(native_module, tmp_path, monkeypatch):
    from pal.llm.cache_reminder import CacheReminderBasis, NativeCacheReminderTracker, reminder_binding
    from pal.llm.ir import LLMUsageIR
    from pal.llm.native_model_service import NativeBudgetError, BudgetCode
    import pal.llm.cache_reminder as reminder
    import pal.llm.cache_policy as cache_policy
    from types import SimpleNamespace

    def forbidden(*args, **kwargs):
        pytest.fail("native reminder reentered Python policy, resolver, or provider")

    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "observer.sqlite"))
    settings.set_active_llm_endpoint_id("b")
    a = endpoint("a")
    b = endpoint("b", capabilities_blob={})
    sources = (a, b)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=sources), settings, endpoint_invoker=invoker,
                         config=RuntimeConfig(runtime_root=tmp_path))
    try:
        generation = runtime.cache_profile_generation
        assert host.owns_catalogue_reminder
        assert runtime.prompt_cache_reminder_snapshot() == {"eligible": False, "estimated": True, "reason": "no_successful_response"}
        clock = [100.]
        monkeypatch.setattr(reminder, "time", SimpleNamespace(monotonic=lambda:clock[0]))
        import pal.llm.runtime as runtime_module
        # Keep the native observer and old portable oracle at the same tick.
        monkeypatch.setattr(runtime_module, "time", SimpleNamespace(monotonic=lambda:clock[0], time=__import__("time").time))
        tracker = invoker.prompt_cache._reminders
        assert isinstance(tracker, NativeCacheReminderTracker)
        def basis(row, scope, epoch):
            binding = reminder_binding(endpoint_id=row.endpoint_id, model_id=row.model_id,
                provider_id=row.provider, wire_shape=row.wire_shape, base_url=row.base_url)
            return CacheReminderBasis(scope, binding, row.endpoint_id, row.model_id,
                row.provider, 1800, "provider_policy", 51, clock[0], epoch)
        other = basis(b, "other-scope", "other-epoch")
        tracker.record_success(other, LLMUsageIR(), maximum=8)
        assert runtime.prompt_cache_reminder_snapshot()["reason"] == "no_successful_response"
        resident = basis(b, "pal:resident", "resident-epoch")
        tracker.record_success(resident, LLMUsageIR(input_tokens=50000, reported_fields=("input_tokens",)), maximum=8)
        expected = tracker.snapshot(logical_scope_id=resident.logical_scope_id, binding=resident.binding)
        with monkeypatch.context() as patch:
            patch.setattr(runtime, "active_endpoint", forbidden)
            patch.setattr(runtime, "cache_policy_snapshot", forbidden)
            patch.setattr(host, "read_catalogue_cache_snapshot", forbidden)
            patch.setattr(invoker.prompt_cache, "reminder_snapshot", forbidden)
            patch.setattr(cache_policy, "resolve_mode", forbidden)
            assert runtime.prompt_cache_reminder_snapshot() == expected
            clock[0] = 130.
            assert runtime.prompt_cache_reminder_snapshot()["anchor_remaining_ttl_seconds"] == 1770.
            clock[0] = 1900.
            assert runtime.prompt_cache_reminder_snapshot()["reason"] == "estimated_lifetime_elapsed"
            clock[0] = 2000.
            tracker.renew("resident-epoch", started_at=clock[0])
            assert runtime.prompt_cache_reminder_snapshot()["anchor_remaining_ttl_seconds"] == 1800.
        # A committed switch selects only the new endpoint; a disabled
        # declaration cannot accidentally expose the previous observation.
        assert runtime.set_active_endpoint("a") == "a"
        assert runtime.prompt_cache_reminder_snapshot() == {"eligible": False, "estimated": True, "reason": "cache_disabled"}
        assert runtime.set_active_endpoint("b") == "b"
        assert runtime.prompt_cache_reminder_snapshot()["anchor_epoch"] == "resident-epoch"
        declared = runtime._native_catalog_facts(sources, runtime.model_adapters, runtime.model_hooks, runtime.provider_response_hooks)
        invalid = tuple((*row[:14], (*row[14][:3], "bad-mode", row[14][4]), *row[15:]) if row[0] == "b" else row for row in declared)
        assert host.configure_catalog(generation, invalid).code is NativeCatalogCode.INVALID
        assert runtime.prompt_cache_reminder_snapshot()["anchor_epoch"] == "resident-epoch"
        # A replay-affecting edit cannot publish through ordinary refresh.
        # Neither mutable facade values nor a refused candidate may affect
        # the committed observer, even when endpoint/model names match.
        original_url = b.base_url
        b.base_url = "https://replacement.invalid/v1"
        with pytest.raises(ValueError, match="offline replacement"):
            runtime.refresh_llm_endpoints()
        assert runtime.cache_profile_generation == generation
        assert runtime.prompt_cache_reminder_snapshot()["anchor_epoch"] == "resident-epoch"
        b.base_url = original_url
        b.capabilities_blob = {"prompt_cache": {"enabled": False}}
        runtime.refresh_llm_endpoints()
        assert runtime.cache_profile_generation > generation
        assert runtime.prompt_cache_reminder_snapshot()["reason"] == "cache_disabled"
        with pytest.raises(NativeBudgetError) as stale:
            host.read_catalogue_reminder(generation, now=clock[0])
        assert stale.value.code == BudgetCode.STALE_CATALOG
    finally:
        runtime.close()
