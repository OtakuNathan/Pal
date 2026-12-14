from typing import TYPE_CHECKING, Any

from pal.channel.contracts import (
    ChannelAdapter,
    ChannelEnvelope,
    ChannelMessage,
    ChannelMessageReceipt,
    ChannelNormalizer,
    ChannelRuntimePort,
    EndpointConfig,
    QueuedAttachment,
    QueuedReply,
    QueuedStatus,
    ResponseHandle,
)
from pal.channel.factory import (
    ChannelEndpointFactory,
    ChannelEndpointFactoryRegistry,
    SocketChannelEndpointFactory,
    build_default_factory_registry,
)
from pal.foundation.artifact import ArtifactIngestor, StoredArtifact
from pal.foundation.attachment import AttachmentSpec
from pal.channel.channel_endpoint_queue_base import ChannelEndpointBase, ChannelEndpointQueueBase
from pal.channel.models import ChannelEndpointModel
from pal.channel.lifecycle import (
    EndpointHubAction,
    EndpointHubInvariantError,
    EndpointHubSnapshot,
    EndpointHubState,
    reduce_endpoint_hub,
    validate_endpoint_hub_snapshot,
)
from pal.channel.repository import ChannelEndpointRepository

if TYPE_CHECKING:
    from pal.channel.source import ChannelEventSource
    from pal.channel.runtime import ChannelAdapterRegistry, ChannelEndpointRegistry, ChannelRuntime
    from pal.channel.provider_manager import (
        ChannelProviderBuildContext,
        ChannelEndpointProviderManager,
        ChannelProvider,
        ChannelProviderContext,
        FactoryChannelProvider,
        RuntimeChannelProviderManifest,
        build_default_channel_provider_manager,
        channel_endpoint_data_root,
    )
    from pal.channel.capabilities import ChannelIntrospectionProvider, ChannelSnapshot, inspect_channel, register_with_core

__all__ = [
    "ChannelAdapter",
    "ChannelAdapterRegistry",
    "ChannelEndpointBase",
    "ChannelEndpointFactory",
    "ChannelEndpointFactoryRegistry",
    "ChannelEndpointModel",
    "EndpointHubAction",
    "EndpointHubInvariantError",
    "EndpointHubSnapshot",
    "EndpointHubState",
    "ChannelEndpointProviderManager",
    "ChannelProvider",
    "ChannelProviderContext",
    "ChannelEndpointQueueBase",
    "ChannelEndpointRegistry",
    "ChannelEndpointRepository",
    "ChannelProviderBuildContext",
    "ChannelEnvelope",
    "ChannelMessage",
    "ChannelMessageReceipt",
    "ChannelEventSource",
    "ChannelIntrospectionProvider",
    "ChannelNormalizer",
    "ChannelRuntime",
    "ChannelRuntimePort",
    "ChannelSnapshot",
    "EndpointConfig",
    "FactoryChannelProvider",
    "ArtifactIngestor",
    "AttachmentSpec",
    "QueuedAttachment",
    "QueuedReply",
    "QueuedStatus",
    "ResponseHandle",
    "RuntimeChannelProviderManifest",
    "SocketChannelEndpointFactory",
    "StoredArtifact",
    "build_default_factory_registry",
    "build_default_channel_provider_manager",
    "channel_endpoint_data_root",
    "inspect_channel",
    "register_with_core",
    "reduce_endpoint_hub",
    "validate_endpoint_hub_snapshot",
]


def __getattr__(name: str) -> Any:
    """Resolve host services only when the public facade is used."""
    if name == "ChannelEventSource":
        from pal.channel.source import ChannelEventSource

        return ChannelEventSource
    if name in {
        "ChannelAdapterRegistry",
        "ChannelEndpointRegistry",
        "ChannelRuntime",
    }:
        from pal.channel.runtime import (
            ChannelAdapterRegistry,
            ChannelEndpointRegistry,
            ChannelRuntime,
        )

        return {
            "ChannelAdapterRegistry": ChannelAdapterRegistry,
            "ChannelEndpointRegistry": ChannelEndpointRegistry,
            "ChannelRuntime": ChannelRuntime,
        }[name]
    if name in {
        "ChannelProviderBuildContext",
        "ChannelEndpointProviderManager",
        "ChannelProvider",
        "ChannelProviderContext",
        "FactoryChannelProvider",
        "RuntimeChannelProviderManifest",
        "build_default_channel_provider_manager",
        "channel_endpoint_data_root",
    }:
        from pal.channel.provider_manager import (
            ChannelProviderBuildContext,
            ChannelEndpointProviderManager,
            ChannelProvider,
            ChannelProviderContext,
            FactoryChannelProvider,
            RuntimeChannelProviderManifest,
            build_default_channel_provider_manager,
            channel_endpoint_data_root,
        )

        return {
            "ChannelProviderBuildContext": ChannelProviderBuildContext,
            "ChannelEndpointProviderManager": ChannelEndpointProviderManager,
            "ChannelProvider": ChannelProvider,
            "ChannelProviderContext": ChannelProviderContext,
            "FactoryChannelProvider": FactoryChannelProvider,
            "RuntimeChannelProviderManifest": RuntimeChannelProviderManifest,
            "build_default_channel_provider_manager": build_default_channel_provider_manager,
            "channel_endpoint_data_root": channel_endpoint_data_root,
        }[name]
    if name in {
        "ChannelIntrospectionProvider",
        "ChannelSnapshot",
        "inspect_channel",
        "register_with_core",
    }:
        from pal.channel.capabilities import (
            ChannelIntrospectionProvider,
            ChannelSnapshot,
            inspect_channel,
            register_with_core,
        )

        return {
            "ChannelIntrospectionProvider": ChannelIntrospectionProvider,
            "ChannelSnapshot": ChannelSnapshot,
            "inspect_channel": inspect_channel,
            "register_with_core": register_with_core,
        }[name]
    raise AttributeError(name)
