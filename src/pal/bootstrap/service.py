from __future__ import annotations

from dataclasses import dataclass, field
import os
import logging
from dataclasses import asdict

from pal.core.native_backend import NativeDrainError
from pal.bootstrap.contracts import RuntimeComposerPort
from pal.channel import (
    ChannelRuntime,
    register_with_core as register_channel_with_core,
)
from pal.channel.provider_manager import ChannelEndpointProviderManager
from pal.control import ControlPlane, register_with_core as register_control_with_core
from pal.control.configuration import CoreConfigurationService
from pal.core.runtime import PalCore
from pal.core.native_host import NativeCoreHost
from pal.core.native_profile import NativeCompositionProfile, select_native_profile
from pal.core.capabilities import register_with_core as register_core_with_core, register_native_with_core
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
from pal.llm import (
    EndpointResolver,
    LLMEndpointRepository,
    LLMRuntime,
    LLMCredentialResolver,
    RuntimeSettingRepository,
    build_default_endpoint_invoker,
    register_with_core as register_llm_with_core,
)
from pal.llm.secret_store import EncryptedFileSecretStore
from pal.memory import L3ProviderSelector, MemoryService, register_with_core as register_memory_with_core
from pal.plugins.host import PluginHost
from pal.shared.text_search import warmup_jieba
from pal.wizard import PalRegistration, WizardService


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
        self.database.close()
        if drain_error is not None:
            raise drain_error


def compose_runtime(
    *,
    wizard: WizardService,
    registration: PalRegistration,
    database: PalV2Database,
    native_core: bool = False,
) -> StubRuntimeHandle:
    # Bootstrap only wires the in-process runtime graph. Any first-run
    # provisioning and database-file ownership live in wizard.
    warmup_jieba()

    from pal.memory.embedding_migration import require_completed_migration
    require_completed_migration(registration.runtime.runtime_root)
    from pal.core.native_backend import load_native_extension
    native_module = load_native_extension() if native_core else None
    native_hub_directory = None
    if native_module is not None:
        # Validate the required physical hub ownership contract before
        # creating the runtime graph or mutating its persistent state.
        from pal.channel.native_hub import NativeHubDirectory
        native_hub_directory = NativeHubDirectory(native_module)
    native_configuration = (NativeRuntimeConfiguration(native_module, str(registration.runtime.runtime_root / "config.toml"))
                            if native_module is not None else None)
    config = (RuntimeConfig(runtime_root=registration.runtime.runtime_root, **native_configuration.values())
              if native_configuration is not None else RuntimeConfig.load(registration.runtime.runtime_root))
    from pal.memory.storage import MemoryStorage
    memory_storage = MemoryStorage(registration.runtime.runtime_root)
    if memory_storage.catalog_path.exists():
        memory_storage.recover_abandoned_fence()
    # Reconcile the memory owner before optional plugins can launch workers.
    # In particular, Bunshin must never race the initial generation migration.
    memory_storage.migrate(registration.runtime.db_path)
    from pal.core.main_context import MainContext
    from pal.execution.backend import build_execution_runtime
    native_profile = select_native_profile(native_module, registration.runtime.runtime_root, os.environ)
    from pal.identity.native_service import NativeIdentityService
    identity_service: IdentityServicePort = (
        NativeIdentityService(native_module, registration.runtime.db_path)
        if native_module is not None else IdentityService(IdentityRepository())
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
    prompt_layout = None
    if native_profile.prompt_layout:
        from pal.core.native_prompt_layout import NativePromptLayout
        prompt_layout = NativePromptLayout(native_module)
    from pal.core.prompt_fragment_registry import NativePromptFragmentRegistry, PromptFragmentRegistry
    from pal.core.module_registry import ModuleRegistry
    from pal.core.native_module_roster import NativeModuleRegistry
    from pal.core.module_publication import ModulePublications
    from pal.core.native_module_publication import NativeModulePublications
    from pal.core.lifecycle_owner import ModuleLifecycleOwnerRegistry
    from pal.core.native_module_lifecycle import NativeLifecycleDirectory
    from pal.shared.native_ports import NativePortRegistry
    from pal.shared.ports import PortRegistry
    context = MainContext(execution_runtime=execution_runtime, prompt_layout=prompt_layout,
                          port_registry=NativePortRegistry(native_module) if native_core else PortRegistry(),
                          module_registry=NativeModuleRegistry(native_module) if native_core else ModuleRegistry(),
                          module_publications=NativeModulePublications(native_module) if native_core else ModulePublications(),
                          lifecycle_owner_registry=NativeLifecycleDirectory(native_module) if native_core else ModuleLifecycleOwnerRegistry(),
                          prompt_fragment_registry=(NativePromptFragmentRegistry(native_module) if native_core
                                                    else PromptFragmentRegistry()),
                          native_model_service=native_profile.model_required)
    native_direct_projection = native_profile.direct
    native_projection_requested = native_profile.projection
    native_model_requested = native_profile.model
    native_http_requested = native_profile.http
    native_ws_requested = native_profile.websocket
    native_payload_requested = native_profile.history_payload
    native_history_requested = native_profile.history_cut
    history_owner_factory = None
    turn_table_factory = None
    checkpoint_metadata = None
    if native_history_requested:
        from pal.core.native_backend import load_native_extension
        from pal.memory.history_owner import native_history_owner_factory
        native_module = load_native_extension()
        history_owner_factory = native_history_owner_factory(native_module)
        if native_payload_requested:
            if native_core and getattr(native_module, "HISTORY_CONVERSATION_STAMPS_ENABLED", 0) != 1:
                raise RuntimeError("native conversation stamp owner contract unavailable")
            from pal.memory.native_turn_storage import native_turn_table_factory
            from pal.memory.native_checkpoint_metadata import NativeMemoryCheckpointMetadata
            turn_table_factory = native_turn_table_factory(native_module)
            checkpoint_metadata = NativeMemoryCheckpointMetadata(native_module, retire_legacy_projection=native_core)
    if native_http_requested or native_ws_requested:
        from pal.core.native_backend import load_native_features
        features = load_native_features()
        if native_http_requested and not features.http:
            raise RuntimeError("PAL_NATIVE_HTTP_PILOT requires an HTTP-enabled native wheel")
        if native_ws_requested and not features.websocket:
            raise RuntimeError("PAL_NATIVE_WS_PILOT requires a WebSocket-enabled native wheel")
    core = NativeCoreHost(context=context, config=config) if native_core else PalCore(config=config, context=context)
    core.context.execution_runtime.configure_runtime_root(registration.runtime.runtime_root)
    hub_buffer_factory = None
    native_user_route = None
    if native_core:
        from pal.channel.native_buffer import native_delivery_buffer_factory
        from pal.channel.native_user_route import NativeUserRoute
        hub_buffer_factory = native_delivery_buffer_factory(native_module)
        native_user_route = NativeUserRoute(native_module, str(registration.runtime.runtime_root))
    channel_runtime = ChannelRuntime(
        user_route_path=registration.runtime.runtime_root / "channel" / "last_user_route.json",
        native_hub_directory=native_hub_directory,
        hub_buffer_factory=hub_buffer_factory,
        native_fallback_module=native_module if native_core else None,
        native_user_route=native_user_route,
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
        from pal.core.native_backend import load_native_extension
        from pal.llm.native_model_service import NativeModelHost
        native_model_host = NativeModelHost(load_native_extension())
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
    from pal.memory.metadata_state import NativeMemoryMetadataState, PortableMemoryMetadataState
    from pal.memory.providers import L3PluginRegistry
    from pal.memory.native_providers import NativeL3PluginRegistry
    from pal.memory.native_proposals import NativeMemoryCandidateNormalizer
    from pal.memory.proposals import normalize_memory_candidates
    from pal.memory.native_review_store import NativeReviewStoreFactory
    from pal.memory.review_store import PortableReviewStore
    from pal.memory.native_review_state import NativeReviewStatePolicy
    from pal.memory.review_state import PortableReviewStatePolicy
    memory_service = MemoryService(
        review_state_policy=NativeReviewStatePolicy(native_module) if native_core else PortableReviewStatePolicy(),
        review_store_factory=NativeReviewStoreFactory(native_module) if native_core else PortableReviewStore,
        memory_candidate_normalizer=NativeMemoryCandidateNormalizer(native_module) if native_core else normalize_memory_candidates,
        providers=NativeL3PluginRegistry(native_module) if native_core else L3PluginRegistry(),
        metadata_state=NativeMemoryMetadataState(native_module) if native_core else PortableMemoryMetadataState(),
        l1_store=InMemoryL1Store(L1TurnStore(table_factory=turn_table_factory)),
        l2_store=None if native_core else InMemoryL2Store(),
        review_storage=memory_storage,
        history_owner_factory=history_owner_factory,
    )
    runtime_settings_repository.ensure_defaults()
    plugin_services: dict[str, object] = {
        "memory_service": memory_service,
        "runtime_db_path": registration.runtime.db_path,
    }
    if native_core:
        from pal.checklist.native_service import native_checklist_factory
        plugin_services["checklist_state_factory"] = native_checklist_factory(native_module)
    plugin_host = PluginHost(
        context=core.context,
        runtime_root=registration.runtime.runtime_root,
        services=plugin_services,
    )
    if native_core:
        from pal.control.native_lexer import NativeCommandLexer
        from pal.control.native_routes import NativeControlRoutes, NativeCommandRegistry
        control_lexer = NativeCommandLexer(native_module)
        control_routes = NativeControlRoutes(native_module)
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
