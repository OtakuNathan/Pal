"""Private native route persistence, with the independent legacy codec as oracle."""
from __future__ import annotations

import json
import math
import threading

import pytest

from pal.channel import user_route
from pal.channel.native_user_route import NativeUserRoute, NativeUserRouteError
from pal.channel.runtime import ChannelRuntime
from pal.control.contracts import ControlRoute
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_route_legacy_roundtrip_and_detached_snapshot(native_module, tmp_path, monkeypatch):
    path = tmp_path / "channel" / "last_user_route.json"
    old = ControlRoute("端点", "fixture", {"wide": 10**200, "nested": ["🦆", None, True]}, "scope", "corr")
    user_route.save_user_route(path, old)
    owner = NativeUserRoute(native_module, str(tmp_path))
    runtime = ChannelRuntime(user_route_path=path, native_user_route=owner)

    def unexpected(*args, **kwargs):
        pytest.fail("legacy business owner entered on the native route")

    with monkeypatch.context() as m:
        m.setattr(user_route, "load_user_route", unexpected)
        m.setattr(user_route, "save_user_route", unexpected)
        assert runtime.last_user_route() == old
        detached = runtime.last_user_route()
        detached.reply_target["nested"].append("mutation")
        assert runtime.last_user_route() == old
        new = ControlRoute("other", "fixture", {"wide": -(10**180), "number": float("nan")})
        runtime.remember_user_route(new)
        assert runtime._last_user_route is None
        assert runtime.last_user_route().reply_target["wide"] == -(10**180)
    persisted = user_route.load_user_route(path)
    assert persisted.endpoint_id == "other"
    assert persisted.reply_target["wide"] == -(10**180)
    assert math.isnan(persisted.reply_target["number"])
    recovered = NativeUserRoute(native_module, str(tmp_path)).read()
    assert math.isnan(recovered.reply_target["number"])
    assert list(path.parent.iterdir()) == [path]


def test_native_route_missing_and_legacy_defaults(native_module, tmp_path):
    owner = NativeUserRoute(native_module, str(tmp_path))
    assert owner.read() is None
    assert not (tmp_path / "channel").exists()
    path = tmp_path / "channel" / "last_user_route.json"
    path.parent.mkdir()
    path.write_text('{"endpoint_id":"old","endpoint_id":"new","channel_kind":"fixture"}')
    assert owner.read() == user_route.load_user_route(path) == ControlRoute("new", "fixture")


def test_native_route_rejected_publication_preserves_snapshot(native_module, tmp_path):
    owner = NativeUserRoute(native_module, str(tmp_path))
    route = ControlRoute("endpoint", "fixture", {"reply": 1})
    owner.save(route)
    directory = tmp_path / "channel"
    backup = tmp_path / "channel-old"
    directory.rename(backup)
    directory.write_text("not a directory")
    with pytest.raises(NativeUserRouteError) as rejected:
        owner.save(ControlRoute("other", "fixture"))
    assert rejected.value.extent == 0
    assert owner.read() == route
    assert user_route.load_user_route(backup / "last_user_route.json") == route


def test_native_route_malformed_and_foreign_owner(native_module, tmp_path):
    path = tmp_path / "channel" / "last_user_route.json"
    path.parent.mkdir()
    path.write_text('{"endpoint_id":4}')
    owner = NativeUserRoute(native_module, str(tmp_path))
    with pytest.raises(NativeUserRouteError) as rejected:
        owner.read()
    assert rejected.value.extent == 0
    assert json.loads(path.read_text()) == {"endpoint_id": 4}
    valid = ControlRoute("e", "fixture")
    owner.save(valid)
    errors = []

    def foreign():
        try:
            owner.read()
        except NativeUserRouteError as exc:
            errors.append(exc)

    thread = threading.Thread(target=foreign)
    thread.start()
    thread.join()
    assert len(errors) == 1
    assert owner.read() == valid


def test_native_bootstrap_selects_durable_route_owner(native_module, tmp_path, monkeypatch):
    import asyncio

    from tests.legacy_host.service import compose_runtime
    from tests.legacy_host.native_passive import NativePassiveOwners
    from tests.legacy_host.native_history import NativeHistoryBindings
    from pal.llm.native_model_service import NativeModelDataContract, NativeModelHost
    from pal.llm.native_settings import NativeRuntimeSettingsRepository
    from pal.llm.native_endpoint_catalog import NativeLLMEndpointRepository
    from pal.llm.native_usage import NativeUsageLedger
    from tests.legacy_host.native_profile import _PILOTS
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)

    from tests.legacy_host import native_passive

    from pal.plugins.native_data import NativePluginData
    dependency_calls = []
    native_graph = NativePluginData.graph
    def observe_graph(self, query):
        dependency_calls.append(query[0])
        return native_graph(self, query)
    monkeypatch.setattr(NativePluginData, "graph", observe_graph)
    bundles = []
    identities = []
    bind = NativePassiveOwners.bind
    bind_identity = native_passive.native_identity_service_factory

    def capture_identity(module):
        factory = bind_identity(module)

        def build(database):
            identity = factory(database)
            identities.append(identity)
            return identity

        return build

    monkeypatch.setattr(native_passive, "native_identity_service_factory", capture_identity)

    def capture(module, root):
        bundle = bind(module, root)
        bundles.append(bundle)
        return bundle

    monkeypatch.setattr(NativePassiveOwners, "bind", staticmethod(capture))
    histories = []
    bind_history = NativeHistoryBindings.bind

    def capture_history(module, profile):
        history = bind_history(module, profile)
        histories.append(history)
        return history

    monkeypatch.setattr(NativeHistoryBindings, "bind", staticmethod(capture_history))
    model_contracts = []
    bind_model = NativeModelDataContract.bind
    host_contracts = []
    construct_host = NativeModelHost.__init__

    def capture_model(module, *, required=False):
        contract = bind_model(module, required=required)
        model_contracts.append(contract)
        return contract

    def capture_host(self, module, **kwargs):
        host_contracts.append(kwargs["data_contract"])
        construct_host(self, module, **kwargs)

    monkeypatch.setattr(NativeModelDataContract, "bind", staticmethod(capture_model))
    monkeypatch.setattr(NativeModelHost, "__init__", capture_host)

    def forbidden_plugin_storage(*args, **kwargs):
        pytest.fail("Native bootstrap entered the portable plugin data owner")

    from pal.plugins.repository import PluginBundleRepository
    from pal.plugins.settings import PluginSettings
    for method in ("__init__", "get", "list_all", "upsert_discovered", "set_config", "set_load_status"):
        monkeypatch.setattr(PluginBundleRepository, method, forbidden_plugin_storage)
    monkeypatch.setattr(PluginSettings, "__init__", forbidden_plugin_storage)
    monkeypatch.setattr(PluginSettings, "get", forbidden_plugin_storage)
    monkeypatch.setattr(PluginSettings, "set", forbidden_plugin_storage)

    async def run():
        wizard = WizardService()
        provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True)
        try:
            assert len(bundles) == 1
            bundle = bundles[0]
            runtime = handle.channel_runtime
            assert handle.native_configuration is bundle.configuration
            assert len(identities) == 1 and handle.identity_service is identities[0]
            assert runtime.native_hub_directory is bundle.hubs
            assert runtime.native_user_route is bundle.user_route
            assert handle.core.context.control_scope_resolver is bundle.control_scope
            assert runtime.ingress_compiler.scope_resolver is bundle.control_scope
            from pal.shared import EventKind
            from pal.control.handler import ControlEventHandler
            handlers = handle.core.context.event_handler_registry.handlers[EventKind.SLASH_COMMAND]
            assert any(isinstance(entry.handler, ControlEventHandler) and entry.handler.scope_resolver is bundle.control_scope
                       for entry in handlers)
            assert handle.memory_service.metadata_state is bundle.memory_metadata
            assert handle.memory_service.providers is bundle.memory_providers
            assert handle.memory_service.review_store_factory is bundle.memory_review_store_factory
            assert handle.memory_service.review_state_policy is bundle.memory_review_policy
            assert handle.memory_service.recall_policy is bundle.memory_recall_policy
            from pal.plugins.native_data import NativePluginBundleRepository, NativePluginSettings
            plugin_data = handle.plugin_host.native_data
            assert plugin_data is not None and not plugin_data.closed
            assert isinstance(handle.plugin_host.third_party_repository, NativePluginBundleRepository)
            assert isinstance(handle.plugin_host.settings, NativePluginSettings)
            assert handle.plugin_host.third_party_repository._data is plugin_data
            assert handle.plugin_host.settings._data is plugin_data
            assert 0 in dependency_calls and 2 in dependency_calls
            from pal.plugins.native_data import NativeRegistrationState
            from pal.core.registration_state import RegistrationPhase
            assert handle.plugin_host.generations
            membership = handle.plugin_host._membership
            assert membership is not None and handle.plugin_host.generations is membership.generations
            assert handle.plugin_host._pending_rollbacks is membership.rollbacks
            assert handle.plugin_host._generation_counter == 0
            assert handle.plugin_host._attachment is not None
            assert handle.plugin_host._attachment._owner.active() == 0
            assert handle.plugin_host._attaching == set()
            assert handle.plugin_host._batch is not None
            assert handle.plugin_host._batch._owner.active() == 0
            assert handle.plugin_host._management is not None and handle.plugin_host._management.active() == 0
            assert handle.plugin_host._retirement is not None and handle.plugin_host._retirement.active() == 0
            assert handle.plugin_host._scope_rollback is not None and handle.plugin_host._scope_rollback.active() == 0
            assert handle.plugin_host._publication is not None and handle.plugin_host._publication.active() == 0
            from pal.plugins.native_scope_cleanup import NativeScopeCleanup
            assert all(isinstance(item.scope.cleanup_stack, NativeScopeCleanup) for item in handle.plugin_host.generations.values())
            code, members = membership._owner.read()
            assert code == 0
            assert {name: number for name, kind, _, number, _ in members if kind == 1} == {
                name: item.number for name, item in handle.plugin_host.generations.items()}
            assert all(isinstance(item.scope.registration, NativeRegistrationState) and
                       item.scope.registration.phase is RegistrationPhase.ACTIVE
                       for item in handle.plugin_host.generations.values())
            from pal.plugins.native_cleanup import NativeGenerationCleanup
            assert all(isinstance(item.cleanup, NativeGenerationCleanup) and not item.cleanup_started
                       for item in handle.plugin_host.generations.values())
            assert len(histories) == 1
            history = histories[0]
            assert handle.memory_service.l1_store.turns is history.turns
            assert handle.memory_service.history_owner_factory is history.history_owner_factory
            assert handle.core.context.module_registry.require("memory").runtime_state_port.native_checkpoint_metadata is history.checkpoint_metadata
            assert len(model_contracts) == 1 and model_contracts[0].required
            assert len(host_contracts) == 1 and host_contracts[0] is model_contracts[0]
            settings = handle.llm_runtime.settings_repository
            catalogue = handle.llm_runtime.endpoint_resolver.repository
            usage = handle.llm_runtime.usage_ledger
            assert isinstance(settings, NativeRuntimeSettingsRepository)
            assert isinstance(catalogue, NativeLLMEndpointRepository)
            assert isinstance(usage, NativeUsageLedger)
            assert settings._host is catalogue._host
            assert usage.belongs_to(settings._host)
            assert handle.core.context.port_registry is bundle.ports
            assert handle.core.context.configuration_operations is bundle.configuration_operations
            assert handle.configuration_service.operations is bundle.configuration_operations
            configuration = bundle.configuration_operations
            binding = configuration["identity.inspect"]
            assert configuration["identity.inspect"] is binding
            assert binding[0] == "identity"
            assert "control.inspect" in configuration
            assert handle.core.context.module_registry is bundle.modules
            assert handle.core.context.module_publications is bundle.publications
            assert handle.core.context.lifecycle_owner_registry is bundle.lifecycles
            assert handle.core.context.prompt_fragment_registry is bundle.prompt_fragments
            assert isinstance(runtime.native_user_route, NativeUserRoute)
            from pal.channel.native_hub import NativeHubDirectory, NativeDirectoryLifecycle
            assert isinstance(runtime.native_hub_directory, NativeHubDirectory)
            recovery = runtime.get_endpoint_hub(runtime.recovery_endpoint_id)
            assert recovery is not None and isinstance(recovery.native_lifecycle, NativeDirectoryLifecycle)
            assert runtime.native_hub_directory.list()[1] == recovery.native_lifecycle.pin
            route = ControlRoute("endpoint", "fixture", {"nested": {"n": 10**80}})
            runtime.remember_user_route(route)
            assert runtime.last_user_route() == route
            assert runtime._last_user_route is None
            assert user_route.load_user_route(tmp_path / "runtime" / "channel" / "last_user_route.json") == route
        finally:
            await handle.stop_async()
        assert plugin_data.closed

    asyncio.run(run())
