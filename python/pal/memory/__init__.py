from typing import TYPE_CHECKING

from pal.memory.contracts import (
    L1Store,
    L1MessageKind,
    L1TranscriptMessage,
    L2Entry,
    L2Store,
    L3CommitRequest,
    L3BatchCommitRequest,
    L3BatchCommitResult,
    L3CorrectRequest,
    L3DeleteRequest,
    L3MutationResult,
    L3ProviderPort,
    L3RecallResult,
    L3RecallView,
    L3RetireResult,
    L3ProviderResolver,
    MemoryCommitRequest,
    MemoryCommitResult,
    MemoryCompactResult,
    MemoryPack,
    MemoryPackRequest,
    MemoryQuery,
    MemoryServicePort,
)
from pal.memory.embedding import (
    DEFAULT_OLLAMA_BASE_URL,
    DEFAULT_OLLAMA_FALLBACK_COOLDOWN_SECONDS,
    DEFAULT_OLLAMA_KEEP_ALIVE,
    DEFAULT_OLLAMA_LOCAL_TIMEOUT_SECONDS,
    DEFAULT_OLLAMA_MODEL_NAME,
    DEFAULT_OLLAMA_PROVIDER_ID,
    DEFAULT_OLLAMA_REMOTE_TIMEOUT_SECONDS,
    EmbeddingProviderPort,
    EmbeddingRuntimePort,
    HashingEmbedder,
    InProcBGEEmbeddingProvider,
    OllamaEmbeddingProvider,
    OllamaFallbackEmbeddingProvider,
    SentenceTransformerBGEEmbedder,
    build_ollama_embedding_provider_from_config,
)
from pal.memory.models import MemoryCaseModel, MemoryEmbeddingModel, MemoryEmbeddingVecModel, MemoryFactModel, MemoryTopicModel
from pal.memory.repository import L3ProviderSelector, MemoryDurableRepository
from pal.memory.schema import ensure_memory_schema, ensure_sqlite_vec_loaded
from pal.memory.proposals import MemoryProposalBatch

if TYPE_CHECKING:
    from pal.memory.capabilities import MemoryIntrospectionProvider, MemorySnapshot, inspect_memory, register_with_core
    from pal.memory.service import MemoryService
    from pal.memory.review import MemoryReviewService

__all__ = [
    "DEFAULT_OLLAMA_BASE_URL",
    "DEFAULT_OLLAMA_FALLBACK_COOLDOWN_SECONDS",
    "DEFAULT_OLLAMA_KEEP_ALIVE",
    "DEFAULT_OLLAMA_LOCAL_TIMEOUT_SECONDS",
    "DEFAULT_OLLAMA_MODEL_NAME",
    "DEFAULT_OLLAMA_PROVIDER_ID",
    "DEFAULT_OLLAMA_REMOTE_TIMEOUT_SECONDS",
    "EmbeddingProviderPort",
    "EmbeddingRuntimePort",
    "HashingEmbedder",
    "InProcBGEEmbeddingProvider",
    "L1Store",
    "L1MessageKind",
    "L1TranscriptMessage",
    "L2Entry",
    "L2Store",
    "L3CommitRequest",
    "L3BatchCommitRequest",
    "L3BatchCommitResult",
    "L3CorrectRequest",
    "L3DeleteRequest",
    "L3MutationResult",
    "L3ProviderPort",
    "L3RecallResult",
    "L3RecallView",
    "L3RetireResult",
    "L3ProviderResolver",
    "L3ProviderSelector",
    "MemoryCaseModel",
    "MemoryDurableRepository",
    "MemoryIntrospectionProvider",
    "MemoryCommitRequest",
    "MemoryCommitResult",
    "MemoryCompactResult",
    "MemoryEmbeddingModel",
    "MemoryEmbeddingVecModel",
    "MemoryFactModel",
    "MemoryPack",
    "MemoryPackRequest",
    "MemoryQuery",
    "MemoryProposalBatch",
    "MemoryReviewService",
    "MemorySnapshot",
    "MemoryService",
    "MemoryServicePort",
    "MemoryTopicModel",
    "OllamaEmbeddingProvider",
    "OllamaFallbackEmbeddingProvider",
    "SentenceTransformerBGEEmbedder",
    "build_ollama_embedding_provider_from_config",
    "ensure_memory_schema",
    "ensure_sqlite_vec_loaded",
    "inspect_memory",
    "register_with_core",
]


def __getattr__(name: str):
    # Physical L3 providers share these contracts without constructing
    # the legacy orchestration graph at package import time.
    if name == "MemoryService":
        from pal.memory.service import MemoryService

        return MemoryService
    if name == "MemoryReviewService":
        from pal.memory.review import MemoryReviewService

        return MemoryReviewService
    if name in {"MemoryIntrospectionProvider", "MemorySnapshot", "inspect_memory", "register_with_core"}:
        from pal.memory.capabilities import MemoryIntrospectionProvider, MemorySnapshot, inspect_memory, register_with_core

        return {
            "MemoryIntrospectionProvider": MemoryIntrospectionProvider,
            "MemorySnapshot": MemorySnapshot,
            "inspect_memory": inspect_memory,
            "register_with_core": register_with_core,
        }[name]
    raise AttributeError(name)
