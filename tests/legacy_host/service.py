from __future__ import annotations

from dataclasses import dataclass, field
import logging
from dataclasses import asdict
from typing import TYPE_CHECKING

from pal.core.native_backend import NativeDrainError
from pal.bootstrap.contracts import RuntimeComposerPort
from pal.channel import (
    ChannelRuntime,
    register_with_core as register_channel_with_core,
)
from pal.channel.provider_manager import ChannelEndpointProviderManager
from pal.control import ControlPlane, register_with_core as register_control_with_core
from pal.control.configuration import CoreConfigurationService
from tests.legacy_host.runtime import PalCore
from tests.legacy_host.native_host import NativeCoreHost
from tests.legacy_host.native_profile import NativeCompositionProfile
from tests.legacy_host.capabilities import register_with_core as register_core_with_core
from tests.legacy_host.registration import register_native_with_core
from pal.core.runtime_config import RuntimeConfig
from pal.core.native_runtime_config import NativeRuntimeConfiguration
from pal.execution import register_with_core as register_execution_with_core
from pal.failure import FailureRuntime, register_with_core as register_failure_with_core
from pal.foundation import PalV2Database
from pal.identity import IdentityRepository, IdentityService, register_with_core as register_identity_with_core
from pal.identity.contracts import IdentityServicePort
from pal.llm.native_settings import NativeRuntimeSettingsRepository
from pal.llm.native_endpoint_catalog import NativeLLMEndpointRepository
from pal.llm.native_usage import NativeUsageLedger
from pal.llm.usage import LLMUsageLedger
from tests.legacy_host.llm_registration import register_with_core as register_llm_with_core
from pal.llm import (
    EndpointResolver,
    LLMEndpointRepository,
    LLMRuntime,
    LLMCredentialResolver,
    RuntimeSettingRepository,
    build_default_endpoint_invoker,
)
from pal.llm.secret_store import EncryptedFileSecretStore
from pal.memory import L3ProviderSelector, MemoryService, register_with_core as register_memory_with_core
from pal.plugins.host import PluginHost
from pal.plugins.repository import PluginBundleRepository
from pal.channel.native_data import NativeChannelEndpointRepository
from pal.control.routing import derive_control_scope_key
from pal.shared.text_search import warmup_jieba
from pal.wizard import PalRegistration, WizardService

if TYPE_CHECKING:
    from tests.legacy_host.native_persistence import NativePersistenceBindings
    from tests.legacy_host.native_startup import NativeStartupSelection


@dataclass
class StubRuntimeHandle:
    wizard: WizardService
    registration: PalRegistration
    database: PalV2Database
    core: PalCore | NativeCoreHost
    channel_runtime: ChannelRuntime
    channel_provider_manager: ChannelEndpointProviderManager
    identity_service: IdentityServicePort
    llm_runtime: LLMRuntime
    memory_service: MemoryService
    plugin_host: PluginHost
    control_plane: ControlPlane
    failure_runtime: FailureRuntime
    configuration_service: CoreConfigurationService | None = None
    native_profile: NativeCompositionProfile | None = None
    native_configuration: NativeRuntimeConfiguration | None = field(default=None, repr=False)
    native_persistence: NativePersistenceBindings | None = field(default=None, repr=False)
    _quiesced: bool = field(default=False, init=False, repr=False)

    def _optional_port(self, key: str):
        return self.core.context.port_registry.get(key)

    @property
    def proactive_manager(self):
        return self._optional_port("proactive:proactive_manager")

    @property
    def proactive_repository(self):
        manager = self.proactive_manager
        return getattr(manager, "repository", None)

    async def quiesce_async(self) -> None:
        if self._quiesced:
            return
        if self.configuration_service is not None:
            await self.configuration_service.stop_async()
        for handle in tuple(self.core.context.module_registry.modules.values()):
            if handle.quiesce_async is not None:
                await handle.quiesce_async()
        self._quiesced = True

    async def stop_async(self) -> None:
        await self.quiesce_async()
        self.channel_runtime.bind_shutdown_owner_loop()
        await self.plugin_host.shutdown_async()
        if self.plugin_host.shutdown_errors:
            raise RuntimeError("plugin shutdown incomplete: " + "; ".join(self.plugin_host.shutdown_errors))
        # Transports/providers can still use resident services and the database
        # while closing. An unfinished child keeps those dependencies alive.
        await self.channel_provider_manager.stop_async()
        if self.channel_provider_manager.shutdown_errors:
            raise RuntimeError("channel shutdown incomplete: " + "; ".join(self.channel_provider_manager.shutdown_errors))
        drain_error = None
        for module_id, handle in tuple(self.core.context.module_registry.modules.items()):
            if module_id == "channel":
                continue
            shutdown_async = handle.shutdown_async
            shutdown_sync = handle.shutdown_sync
            if callable(shutdown_async):
                try:
                    await shutdown_async()
                except NativeDrainError as error:
                    if module_id != "core":
                        raise
                    # Native ownership is released. Finish the remaining owners'
                    # shutdown on this thread and then report the recorded fault.
                    drain_error = error
                handle.shutdown_async = None
                handle.shutdown_sync = None
            elif callable(shutdown_sync):
                shutdown_sync()
                handle.shutdown_sync = None
        self.core.context.execution_runtime.lifecycle_gate.close()
        if self.plugin_host.native_data is not None:
            self.plugin_host.native_data.close()
        if isinstance(self.channel_provider_manager.repository, NativeChannelEndpointRepository):
            self.channel_provider_manager.repository.close()
        self.database.close()
        if drain_error is not None:
            raise drain_error


def compose_runtime(
    *,
    wizard: WizardService,
    registration: PalRegistration,
    database: PalV2Database,
    native_core: bool = False,
    _native_startup: NativeStartupSelection | None = None,
    _native_channel_data: NativeChannelEndpointRepository | None = None,
) -> StubRuntimeHandle:
    # Bootstrap only wires the in-process runtime graph. Any first-run
    # provisioning and database-file ownership live in wizard.
    warmup_jieba()

    from pal.memory.embedding_migration import require_completed_migration
    require_completed_migration(registration.runtime.runtime_root)
    if _native_startup is not None and (
            not native_core or _native_startup.root != registration.runtime.runtime_root.resolve()):
        raise RuntimeError("native startup selection belongs to another runtime")
    if native_core and _native_startup is None:
        from tests.legacy_host.native_startup import NativeStartupSelection
        _native_startup = NativeStartupSelection.select(registration.runtime.runtime_root)
    native_module = _native_startup.module if _native_startup is not None else None
    native_profile = _native_startup.profile if _native_startup is not None else NativeCompositionProfile()
    persistence_bindings = _native_startup.persistence if _native_startup is not None else None
    prompt_layout = _native_startup.prompt_layout if _native_startup is not None else None
    history_bindings = _native_startup.history if _native_startup is not None else None
    model_data_contract = _native_startup.model_data if _native_startup is not None else None
    passive = _native_startup.passive if _native_startup is not None else None
    if _native_channel_data is not None and (passive is None or _native_channel_data.closed
            or _native_channel_data.database_path != registration.runtime.db_path.resolve()):
        raise RuntimeError("native channel data owner does not match the selected runtime")
    channel_data = (_native_channel_data if _native_channel_data is not None else
                    passive.channel_data_factory(registration.runtime.db_path) if passive is not None else None)
    native_identity = passive.identity_factory(registration.runtime.db_path) if passive is not None else None
    native_configuration = passive.configuration if passive is not None else None
    config = (RuntimeConfig(runtime_root=registration.runtime.runtime_root, **native_configuration.values())
              if native_configuration is not None else RuntimeConfig.load(registration.runtime.runtime_root))
    from pal.memory.storage import MemoryStorage
    memory_storage = MemoryStorage(registration.runtime.runtime_root,
                                   catalogue_initializer=passive.memory_catalogue if passive is not None else None,
                                   generation_owner=passive.memory_generation if passive is not None else None)
    # Reconcile the memory owner before optional plugins can launch workers.
    # The native catalogue also distinguishes an interrupted first publication
    # (no head and no orphan fence) from a published generation to recover.
    if passive is not None:
        if memory_storage.initialize() is not None:
            passive.memory_fence.recover(registration.runtime.runtime_root)
        else:
            memory_storage.migrate(registration.runtime.db_path)
    else:
        if memory_storage.catalog_path.exists():
            memory_storage.recover_abandoned_fence()
        memory_storage.migrate(registration.runtime.db_path)
    from pal.core.main_context import MainContext
    from pal.execution.backend import build_execution_runtime
    identity_service: IdentityServicePort = (
        native_identity if native_identity is not None else IdentityService(IdentityRepository())
    )
    if native_core:
        logging.getLogger(__name__).info("native resident composition %s", asdict(native_profile))
    native_snapshot_requested = native_profile.snapshot
    native_logical_requested = native_profile.logical
    native_rank_requested = native_profile.rank
    native_catalog_requested = native_profile.catalog
    native_output_requested = native_profile.output
    native_result_requested = native_profile.result
    native_worker_requested = native_profile.worker
    native_registry_requested = native_profile.registry
    native_gate_requested = native_profile.gate
    native_execution_requested = native_profile.execution
    dispatch_factory = None
    if native_execution_requested:
        from pal.core.native_backend import load_native_extension
        from pal.execution.native_dispatch import native_dispatch_factory
        dispatch_factory = native_dispatch_factory(load_native_extension())
    from pal.execution.result_rules import PYTHON_RESULT_RULES, ResultRulesPort
    result_rules: ResultRulesPort = PYTHON_RESULT_RULES
    if native_result_requested:
        from pal.core.native_backend import load_native_extension
        from pal.execution.native_result_rules import native_result_rules
        result_rules = native_result_rules(load_native_extension(), output=native_output_requested)
    catalog_factory = None
    if native_catalog_requested:
        from pal.core.native_backend import load_native_extension
        from pal.execution.native_catalog import native_catalog_factory
        catalog_factory = native_catalog_factory(load_native_extension(), rank=native_rank_requested)
    if native_gate_requested:
        from pal.core.native_backend import load_native_extension
        from pal.foundation.native_lifecycle_gate import native_lifecycle_gate
        module = load_native_extension()
        gate = native_lifecycle_gate(module, registry=native_registry_requested, workers=native_worker_requested)
        try:
            if native_logical_requested:
                from pal.execution.native_logical_state import native_logical_state
                from pal.execution.result_snapshots import ResultSnapshotStore
                snapshot_factory = ResultSnapshotStore
                if native_snapshot_requested:
                    from pal.execution.native_result_snapshots import native_snapshot_factory
                    snapshot_factory = native_snapshot_factory(module, gate)
                execution_runtime = build_execution_runtime(dispatch_factory=dispatch_factory, result_rules=result_rules,
                    catalog_factory=catalog_factory, lifecycle_gate=gate, logical_state=native_logical_state(module, gate),
                    snapshot_store_factory=snapshot_factory)
            else:
                execution_runtime = build_execution_runtime(dispatch_factory=dispatch_factory, result_rules=result_rules,
                    catalog_factory=catalog_factory, lifecycle_gate=gate)
        except BaseException:
            gate.close()
            raise
    else:
        execution_runtime = build_execution_runtime(dispatch_factory=dispatch_factory, result_rules=result_rules, catalog_factory=catalog_factory)
    from pal.core.prompt_fragment_registry import PromptFragmentRegistry
    from pal.core.module_registry import ModuleRegistry
    from pal.core.module_publication import ModulePublications
    from pal.core.lifecycle_owner import ModuleLifecycleOwnerRegistry
    from pal.shared.ports import PortRegistry
    from pal.control.configuration_registry import ConfigurationRoster
    context = MainContext(execution_runtime=execution_runtime, prompt_layout=prompt_layout,
                          port_registry=passive.ports if passive is not None else PortRegistry(),
                          configuration_operations=passive.configuration_operations if passive is not None else ConfigurationRoster(),
                          module_registry=passive.modules if passive is not None else ModuleRegistry(),
                          module_publications=passive.publications if passive is not None else ModulePublications(),
                          lifecycle_owner_registry=passive.lifecycles if passive is not None else ModuleLifecycleOwnerRegistry(),
                          prompt_fragment_registry=passive.prompt_fragments if passive is not None else PromptFragmentRegistry(),
                          native_model_service=native_profile.model_required,
                          control_scope_resolver=passive.control_scope if passive is not None else derive_control_scope_key)
    native_direct_projection = native_profile.direct
    native_projection_requested = native_profile.projection
    native_model_requested = native_profile.model
    native_http_requested = native_profile.http
    native_ws_requested = native_profile.websocket
    history_owner_factory = history_bindings.history_owner_factory if history_bindings is not None else None
    checkpoint_metadata = history_bindings.checkpoint_metadata if history_bindings is not None else None
    if native_http_requested or native_ws_requested:
        from pal.core.native_backend import load_native_features
        features = load_native_features()
        if native_http_requested and not features.http:
            raise RuntimeError("PAL_NATIVE_HTTP_PILOT requires an HTTP-enabled native wheel")
        if native_ws_requested and not features.websocket:
            raise RuntimeError("PAL_NATIVE_WS_PILOT requires a WebSocket-enabled native wheel")
    core = NativeCoreHost(context=context, config=config) if native_core else PalCore(config=config, context=context)
    core.context.execution_runtime.configure_runtime_root(registration.runtime.runtime_root)
    channel_runtime = ChannelRuntime(
        user_route_path=registration.runtime.runtime_root / "channel" / "last_user_route.json",
        native_hub_directory=passive.hubs if passive is not None else None,
        hub_buffer_factory=passive.hub_buffer_factory if passive is not None else None,
        native_fallback_module=native_module if native_core else None,
        native_user_route=passive.user_route if passive is not None else None,
    )
    secrets_path = registration.runtime.runtime_root / "secrets.json"
    secret_store = EncryptedFileSecretStore(secrets_path=str(secrets_path))
    credential_resolver = LLMCredentialResolver(secret_store=secret_store)
    native_http = None
    native_ws = None
    if native_http_requested:
        from typing import cast
        from pal.foundation.native_http import NativeHttpTransport, NativeHttpSessionPort
        assert isinstance(core, NativeCoreHost)
        native_http = NativeHttpTransport(cast(NativeHttpSessionPort, core.bridge.transport))
        credential_resolver.http_port = native_http
    if native_ws_requested:
        from typing import cast
        from pal.foundation.native_websocket import NativeWebSocketTransport, WebSocketSessionPort
        assert isinstance(core, NativeCoreHost)
        native_ws = NativeWebSocketTransport(cast(WebSocketSessionPort, core.bridge.transport))
    native_model_host = None
    if native_model_requested:
        from pal.llm.native_model_service import NativeModelHost
        assert native_module is not None and model_data_contract is not None
        native_model_host = NativeModelHost(native_module, data_contract=model_data_contract)
        if native_model_host.supports_secret_store:
            native_model_host.configure_secrets(registration.runtime.runtime_root)
    if native_profile.model_required:
        assert native_model_host is not None
        runtime_settings_repository: RuntimeSettingRepository | NativeRuntimeSettingsRepository = (
            NativeRuntimeSettingsRepository(native_model_host, registration.runtime.db_path))
        llm_repository: LLMEndpointRepository | NativeLLMEndpointRepository = NativeLLMEndpointRepository(native_model_host)
        usage_ledger: LLMUsageLedger | NativeUsageLedger = NativeUsageLedger(native_model_host)
    else:
        runtime_settings_repository = RuntimeSettingRepository()
        llm_repository = LLMEndpointRepository()
        usage_ledger = LLMUsageLedger()
    llm_runtime = LLMRuntime(
        endpoint_resolver=EndpointResolver(repository=llm_repository),
        settings_repository=runtime_settings_repository,
        usage_ledger=usage_ledger,
        endpoint_invoker=build_default_endpoint_invoker(
            credentials=credential_resolver,
            runtime_root=registration.runtime.runtime_root,
            native_http=native_http,
            native_ws=native_ws,
            native_model_host=native_model_host, native_projection=native_projection_requested,
            native_direct_projection=native_direct_projection, native_model_auto=native_profile.model_auto,
            native_model_required=native_profile.model_required,
        ),
        config=config,
    )
    from pal.memory.service import InMemoryL1Store, InMemoryL2Store
    from pal.memory.turn_ir import L1TurnStore
    from pal.memory.metadata_state import PortableMemoryMetadataState
    from pal.memory.providers import L3PluginRegistry
    from pal.memory.proposals import normalize_memory_candidates
    from pal.memory.recall import PortableRecallPolicy
    from pal.memory.review_store import PortableReviewStore
    from pal.memory.review_state import PortableReviewStatePolicy
    memory_service = MemoryService(
        recall_policy=passive.memory_recall_policy if passive is not None else PortableRecallPolicy(),
        review_state_policy=passive.memory_review_policy if passive is not None else PortableReviewStatePolicy(),
        review_store_factory=passive.memory_review_store_factory if passive is not None else PortableReviewStore,
        memory_candidate_normalizer=passive.memory_candidates if passive is not None else normalize_memory_candidates,
        providers=passive.memory_providers if passive is not None else L3PluginRegistry(),
        metadata_state=passive.memory_metadata if passive is not None else PortableMemoryMetadataState(),
        l1_store=InMemoryL1Store(history_bindings.turns if history_bindings is not None else L1TurnStore()),
        l2_store=None if native_core else InMemoryL2Store(),
        review_storage=memory_storage,
        history_owner_factory=history_owner_factory,
    )
    runtime_settings_repository.ensure_defaults()
    plugin_services: dict[str, object] = {
        "memory_service": memory_service,
        "runtime_db_path": registration.runtime.db_path,
    }
    if passive is not None:
        plugin_services["checklist_state_factory"] = passive.checklist_factory
        plugin_services["artifact_repository_factory"] = passive.artifact_repository_factory
        plugin_services["memory_fence_recovery"] = passive.memory_fence
        plugin_services["memory_catalogue_initializer"] = passive.memory_catalogue
        plugin_services["memory_generation_owner"] = passive.memory_generation
    plugin_data = passive.plugin_data_factory(registration.runtime.db_path) if passive is not None else None
    plugin_host = PluginHost(
        context=core.context,
        runtime_root=registration.runtime.runtime_root,
        services=plugin_services,
        third_party_repository=plugin_data.repository if plugin_data is not None else PluginBundleRepository(),
        native_data=plugin_data,
    )
    if passive is not None:
        from pal.control.native_routes import NativeCommandRegistry
        control_lexer = passive.control_lexer
        control_routes = passive.control_routes
        control_plane = ControlPlane(registry=NativeCommandRegistry(control_routes, control_lexer),
                                     lexer=control_lexer)
        context.native_control_routes = control_routes
        context.control_action_registry.native_routes = control_routes
        context.install_command_router(control_plane)
        channel_runtime.control_candidate = control_lexer.candidate
    else:
        control_plane = ControlPlane()
    failure_runtime = FailureRuntime()
    if isinstance(core, NativeCoreHost):
        register_native_with_core(core)
    else:
        register_core_with_core(core)
    register_execution_with_core(core.context)
    register_channel_with_core(
        core.context,
        channel_runtime,
        runtime_root=registration.runtime.runtime_root,
        endpoint_repository=channel_data,
    )
    register_identity_with_core(core.context, identity_service)
    register_llm_with_core(core.context, llm_runtime)
    register_memory_with_core(core.context, memory_service, native_checkpoint_metadata=checkpoint_metadata)
    register_control_with_core(core.context, control_plane)
    register_failure_with_core(core, failure_runtime)
    plugin_host.publish_management_capabilities()
    plugin_host.bootstrap()
    channel_provider_manager = core.context.require_port("channel:provider_manager")
    channel_provider_manager.plugin_host = plugin_host
    channel_provider_manager.rescan_providers()

    for module_id in ("core", "execution", "channel", "identity", "llm", "memory", "control", "failure"):
        core.publish_module_capabilities(module_id)

    surface_constructor = None
    if native_profile.surface:
        from pal.execution.frozen_surface import native_surface_constructor
        surface_constructor = native_surface_constructor(native_module)
    core.context.execution_runtime.freeze_tool_surface(surface_constructor)

    return StubRuntimeHandle(
        wizard=wizard,
        registration=registration,
        database=database,
        core=core,
        channel_runtime=channel_runtime,
        channel_provider_manager=channel_provider_manager,
        identity_service=identity_service,
        llm_runtime=llm_runtime,
        memory_service=memory_service,
        plugin_host=plugin_host,
        control_plane=control_plane,
        failure_runtime=failure_runtime,
        configuration_service=CoreConfigurationService(
            registration.runtime.runtime_root, core.context.execution_runtime.lifecycle_gate,
            core.context.configuration_operations),
        native_profile=native_profile,
        native_configuration=native_configuration,
        native_persistence=persistence_bindings,
    )


@dataclass
class RuntimeComposer(RuntimeComposerPort):
    def compose_runtime(
        self,
        *,
        wizard: WizardService,
        registration: PalRegistration,
        database: PalV2Database,
    ) -> StubRuntimeHandle:
        return compose_runtime(
            wizard=wizard,
            registration=registration,
            database=database,
        )
