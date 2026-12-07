"""Native configuration publication and refresh against portable runtime semantics."""
from __future__ import annotations

from peewee import SqliteDatabase
import pytest

from pal.core.runtime_config import RuntimeConfig
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.models import PalRuntimeSettingModel
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeCatalogCode, NativeModelHost
from pal.llm.native_settings import NativeRuntimeSettingsRepository
from pal.llm.repository import RuntimeSettingRepository
from pal.llm.runtime import EndpointResolver, LLMRuntime
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_model_settings import prepare_database


def facts(key, *, digest="d", origin="origin", levels=("low", "high"), relation=()):
    return (key, digest, origin, False, bool(relation), bool(relation), relation, levels)


def test_native_catalog_generation_and_replay_guard(native_module):
    host = NativeModelHost(native_module)
    try:
        first = host.configure_catalog(0, (facts("a"), facts("b")))
        assert first.code is NativeCatalogCode.OK
        assert (first.generation, first.before, first.count, first.added, first.removed) == (1, 0, 2, ("a", "b"), ())
        assert not first.keepalive_cleared and not first.transports_retired
        assert host.configure_catalog(0, ()).code is NativeCatalogCode.STALE
        assert host.configure_catalog(1, (facts("a"), facts("a"))).code is NativeCatalogCode.INVALID
        for invalid in (facts("a", origin="other"), facts("a", levels=("low",)),
                        facts("a", relation=(("high", ("low",)),))):
            rejected = host.configure_catalog(1, (invalid,))
            assert rejected.code is NativeCatalogCode.REPLAY_CONFLICT
            assert rejected.generation == 1 and rejected.refused == "a"
            assert not rejected.keepalive_cleared and not rejected.transports_retired
        next_snapshot = host.configure_catalog(1, (facts("a", digest="d2", levels=("high", "low", "extra")), facts("c")))
        assert next_snapshot.code is NativeCatalogCode.OK
        assert (next_snapshot.generation, next_snapshot.before, next_snapshot.count, next_snapshot.added, next_snapshot.removed) == (2, 2, 2, ("c",), ("b",))
        assert next_snapshot.keepalive_cleared and next_snapshot.transports_retired
        empty = host.configure_catalog(2, ())
        assert empty.code is NativeCatalogCode.OK and empty.generation == 3
        assert empty.removed == ("a", "c")
    finally:
        host.close()


class Inventory:
    def __init__(self, values):
        self.values = values

    def list_enabled(self):
        return list(self.values)


def test_native_refresh_matches_portable_and_preserves_native_selection(native_module, tmp_path, monkeypatch):
    def forbidden(*args, **kwargs):
        pytest.fail("native catalogue refresh performed provider I/O or called the old Python effect path")

    legacy_path = prepare_database(tmp_path / "legacy.sqlite")
    native_path = prepare_database(tmp_path / "native.sqlite")
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    database = SqliteDatabase(legacy_path)
    try:
        native_settings = NativeRuntimeSettingsRepository(host, native_path)
        with database.bind_ctx([PalRuntimeSettingModel]), database.connection_context():
            legacy_settings = RuntimeSettingRepository()
            for settings in (legacy_settings, native_settings):
                settings.set_active_llm_endpoint_id("a")
            legacy_repo, native_repo = Inventory((endpoint("a"), endpoint("b"))), Inventory((endpoint("a"), endpoint("b")))
            native_invoker = ShapeEndpointInvoker(
                transport=DirectEndpointTransport(credential_resolver=forbidden),
                native_model_host=host, native_model_auto=True, native_model_required=True,
                native_projection_bridge=NativeProjectionBridge(host, direct=True))
            legacy_invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden))
            legacy = LLMRuntime(EndpointResolver(repository=legacy_repo), legacy_settings, endpoint_invoker=legacy_invoker,
                                config=RuntimeConfig(runtime_root=tmp_path))
            native = LLMRuntime(EndpointResolver(repository=native_repo), native_settings, endpoint_invoker=native_invoker,
                                config=RuntimeConfig(runtime_root=tmp_path))
            try:
                with monkeypatch.context() as guard:
                    guard.setattr(native_invoker, "refresh_credentials", forbidden)
                    guard.setattr(native_invoker, "prepare_endpoints", forbidden)
                    guard.setattr(native_invoker, "clear_keepalive", forbidden)
                    guard.setattr(host, "retain_endpoints", forbidden)
                    # Candidate changes without a replay handoff: add a new
                    # endpoint, change a non-replay property and remove b.
                    for repo in (legacy_repo, native_repo):
                        repo.values = (endpoint("a", max_output_tokens=2048), endpoint("c"))
                    left, right = legacy.refresh_llm_endpoints(), native.refresh_llm_endpoints()
                    for key in left.keys() - {"credentials_refreshed"}:
                        assert left[key] == right[key], key
                    assert right["credentials_refreshed"]
                    assert legacy.cache_profile_generation == native.cache_profile_generation == 2
                    assert native.snapshot_turn_settings().thinking_levels == legacy.snapshot_turn_settings().thinking_levels
                    for repo in (legacy_repo, native_repo):
                        repo.values = (endpoint("a", model="different-model"), endpoint("c"))
                    for runtime in (legacy, native):
                        with pytest.raises(ValueError, match="Replay-affecting"):
                            runtime.refresh_llm_endpoints()
                        assert runtime.cache_profile_generation == 2
                        assert runtime.active_endpoint().model_id != "different-model"
                    from pal.llm.cache_policy import CacheProfileError
                    native_repo.values = (endpoint("a", capabilities_blob={"future_provider_extension": True}), endpoint("c"))
                    with pytest.raises(CacheProfileError, match="unsupported native endpoint capability"):
                        native.refresh_llm_endpoints()
                    assert native.cache_profile_generation == 2
                    assert native.active_endpoint().max_output_tokens == 2048
                # The selected native generation must match the admitted
                # catalogue, including the newly added endpoint.
                native.apply_model_selection("c", "high")
                assert native.active_endpoint_id == "c"
            finally:
                legacy.close()
                native.close()
    finally:
        host.close()
