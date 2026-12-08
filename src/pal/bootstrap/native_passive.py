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
from pal.checklist.native_service import NativeChecklistService, native_checklist_factory
from pal.control.configuration_registry import ConfigurationRoster
from pal.core.native_module_lifecycle import NativeLifecycleDirectory
from pal.core.native_module_publication import NativeModulePublications
from pal.core.native_module_roster import NativeModuleRegistry
from pal.core.native_runtime_config import NativeRuntimeConfiguration
from pal.core.prompt_fragment_registry import NativePromptFragmentRegistry
from pal.identity.native_service import NativeIdentityService
from pal.memory.metadata_state import NativeMemoryMetadataState
from pal.memory.native_proposals import NativeMemoryCandidateNormalizer
from pal.memory.native_providers import NativeL3PluginRegistry
from pal.memory.native_review_store import NativeReviewStoreFactory
from pal.memory.native_review_state import NativeReviewStatePolicy
from pal.shared.native_ports import NativePortRegistry


@dataclass(frozen=True, slots=True)
class NativePassiveOwners:
    configuration: NativeRuntimeConfiguration
    identity: NativeIdentityService
    ports: NativePortRegistry
    configuration_operations: ConfigurationRoster
    modules: NativeModuleRegistry
    publications: NativeModulePublications
    lifecycles: NativeLifecycleDirectory
    prompt_fragments: NativePromptFragmentRegistry
    hubs: NativeHubDirectory
    hub_buffer_factory: Callable[[], NativeDeliveryBuffer]
    user_route: NativeUserRoute
    memory_metadata: NativeMemoryMetadataState
    memory_candidates: NativeMemoryCandidateNormalizer
    memory_providers: NativeL3PluginRegistry
    memory_review_store_factory: NativeReviewStoreFactory
    memory_review_policy: NativeReviewStatePolicy
    checklist_factory: Callable[[], NativeChecklistService]

    @classmethod
    def bind(cls, module: object, root: Path, database: Path) -> NativePassiveOwners:
        # Admit all in-memory owners and factories before opening the
        # existing identity repository. Failure cannot start a provider
        # or reach configuration/storage migration.
        ports = NativePortRegistry(module)
        configuration_operations = ConfigurationRoster(NativePortRegistry(module))
        modules = NativeModuleRegistry(module)
        publications = NativeModulePublications(module)
        lifecycles = NativeLifecycleDirectory(module)
        prompt_fragments = NativePromptFragmentRegistry(module)
        hubs = NativeHubDirectory(module)
        buffer_factory = native_delivery_buffer_factory(module)
        memory_metadata = NativeMemoryMetadataState(module)
        memory_candidates = NativeMemoryCandidateNormalizer(module)
        memory_providers = NativeL3PluginRegistry(module)
        memory_review_store_factory = NativeReviewStoreFactory(module)
        memory_review_policy = NativeReviewStatePolicy(module)
        checklist_factory = native_checklist_factory(module)
        configuration = NativeRuntimeConfiguration(module, str(root / "config.toml"))
        user_route = NativeUserRoute(module, str(root))
        identity = NativeIdentityService(module, database)
        return cls(configuration, identity, ports, configuration_operations, modules, publications, lifecycles,
                   prompt_fragments, hubs, buffer_factory, user_route, memory_metadata,
                   memory_candidates, memory_providers, memory_review_store_factory, memory_review_policy, checklist_factory)
