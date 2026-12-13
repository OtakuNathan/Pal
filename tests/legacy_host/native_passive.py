"""Cold assembly of the mandatory passive native resident owners.

No provider, model generation, execution callback, or plugin operation is
started here. The returned value transfers the already admitted owner
instances into the existing composition, rather than constructing them
again after storage reconciliation.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

from pal.channel.native_buffer import NativeDeliveryBuffer, native_delivery_buffer_factory
from pal.channel.native_hub import NativeHubDirectory
from pal.channel.native_user_route import NativeUserRoute
from pal.artifact.native_repository import NativeArtifactRepositoryFactory
from pal.checklist.native_service import NativeChecklistService, native_checklist_factory
from pal.control.configuration_registry import ConfigurationRoster
from pal.control.native_lexer import NativeCommandLexer
from pal.control.native_scope import NativeControlScope
from pal.control.native_routes import NativeControlRoutes
from tests.legacy_host.native_module_lifecycle import NativeLifecycleDirectory
from tests.legacy_host.native_module_publication import NativeModulePublications
from tests.legacy_host.native_module_roster import NativeModuleRegistry
from pal.core.native_runtime_config import NativeRuntimeConfiguration
from pal.core.prompt_fragment_registry import NativePromptFragmentRegistry
from pal.identity.native_service import NativeIdentityService, native_identity_service_factory
from pal.memory.metadata_state import NativeMemoryMetadataState
from pal.memory.native_fence import NativeMemoryFenceRecovery
from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
from pal.memory.native_generation import NativeMemoryGeneration
from pal.memory.native_proposals import NativeMemoryCandidateNormalizer
from pal.memory.native_recall import NativeRecallPolicy
from pal.memory.native_providers import NativeL3PluginRegistry
from pal.memory.native_review_store import NativeReviewStoreFactory
from pal.memory.native_review_state import NativeReviewStatePolicy
from pal.shared.native_ports import NativePortRegistry
from pal.plugins.native_data import NativePluginDataFactory
from pal.channel.native_data import NativeChannelDataFactory


@dataclass(frozen=True, slots=True)
class NativePassiveOwners:
    configuration: NativeRuntimeConfiguration
    identity_factory: Callable[[Path], NativeIdentityService]
    ports: NativePortRegistry
    configuration_operations: ConfigurationRoster
    control_lexer: NativeCommandLexer
    control_scope: NativeControlScope
    control_routes: NativeControlRoutes
    modules: NativeModuleRegistry
    publications: NativeModulePublications
    lifecycles: NativeLifecycleDirectory
    prompt_fragments: NativePromptFragmentRegistry
    hubs: NativeHubDirectory
    hub_buffer_factory: Callable[[], NativeDeliveryBuffer]
    user_route: NativeUserRoute
    memory_metadata: NativeMemoryMetadataState
    memory_fence: NativeMemoryFenceRecovery
    memory_catalogue: NativeMemoryCatalogueInitialization
    memory_generation: NativeMemoryGeneration
    memory_candidates: NativeMemoryCandidateNormalizer
    memory_providers: NativeL3PluginRegistry
    memory_review_store_factory: NativeReviewStoreFactory
    memory_review_policy: NativeReviewStatePolicy
    memory_recall_policy: NativeRecallPolicy
    checklist_factory: Callable[[], NativeChecklistService]
    plugin_data_factory: NativePluginDataFactory
    channel_data_factory: NativeChannelDataFactory
    artifact_repository_factory: NativeArtifactRepositoryFactory

    @classmethod
    def bind(cls, module: object, root: Path) -> NativePassiveOwners:
        # All in-memory owners and detached storage factories are safe
        # before provisioning. Identity opens only after its DB exists.
        # Configuration is the immutable startup observation; UserRoute
        # captures the root without reading or publishing a route.
        ports = NativePortRegistry(module)
        configuration_operations = ConfigurationRoster(NativePortRegistry(module))
        control_lexer = NativeCommandLexer(module)
        control_scope = NativeControlScope(module)
        control_routes = NativeControlRoutes(module)
        modules = NativeModuleRegistry(module)
        publications = NativeModulePublications(module)
        lifecycles = NativeLifecycleDirectory(module)
        prompt_fragments = NativePromptFragmentRegistry(module)
        hubs = NativeHubDirectory(module)
        buffer_factory = native_delivery_buffer_factory(module)
        memory_metadata = NativeMemoryMetadataState(module)
        memory_catalogue = NativeMemoryCatalogueInitialization(module)
        memory_fence = memory_catalogue.recovery
        memory_generation = NativeMemoryGeneration(module)
        memory_candidates = NativeMemoryCandidateNormalizer(module)
        memory_providers = NativeL3PluginRegistry(module)
        memory_review_store_factory = NativeReviewStoreFactory(module)
        memory_review_policy = NativeReviewStatePolicy(module)
        memory_recall_policy = NativeRecallPolicy(module)
        checklist_factory = native_checklist_factory(module)
        plugin_data_factory = NativePluginDataFactory(module)
        channel_data_factory = NativeChannelDataFactory(module)
        artifact_repository_factory = NativeArtifactRepositoryFactory(module)
        configuration = NativeRuntimeConfiguration(module, str(root / "config.toml"))
        user_route = NativeUserRoute(module, str(root))
        identity_factory = native_identity_service_factory(module)
        return cls(configuration, identity_factory, ports, configuration_operations, control_lexer, control_scope, control_routes, modules, publications, lifecycles,
                   prompt_fragments, hubs, buffer_factory, user_route, memory_metadata, memory_fence, memory_catalogue, memory_generation,
                   memory_candidates, memory_providers, memory_review_store_factory, memory_review_policy, memory_recall_policy, checklist_factory, plugin_data_factory, channel_data_factory, artifact_repository_factory)
