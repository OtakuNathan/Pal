"""SQLiteVec's provider-specific indexing facet for the offline Native owner."""
from __future__ import annotations

from collections.abc import Callable
import json
from typing import Protocol, cast

from pal.core.runtime_config import RuntimeConfig

from pal.memory.embedding import EmbeddingProviderPort, OllamaEmbeddingProvider, OllamaFallbackEmbeddingProvider
from pal.memory.native_embedding_resume import Action, Reply, Request
from pal.memory.repository import MemoryDurableRepository
from pal.memory.service import MemoryService
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin


class _IdentityProvider(EmbeddingProviderPort, Protocol):
    model_revision: str | None
    text_processing_version: str


class EmbeddingIndexFacet:
    """An exact candidate repository, never the migration journal or head."""

    def __init__(self, storage: MemoryStorage, build_provider: Callable[[RuntimeConfig], EmbeddingProviderPort]) -> None:
        self._storage = storage
        self._build = build_provider
        self._repo: MemoryDurableRepository | None = None
        self._provider: SQLiteVecL3Plugin | None = None

    def __call__(self, request: Request) -> Reply:
        try:
            operation, generation, _patch, digest, document, text, remote_only, rebuild, batch, configuration = request
            action = Action(operation)
            if action is Action.CLOSE:
                self.close()
                return True, "", "", "", 0
            if action in (Action.DESCRIBE, Action.OPEN):
                if self._repo is not None:
                    raise RuntimeError("Embedding facet already owns a candidate")
                if configuration is None:
                    raise RuntimeError("Embedding facet requires a typed provider configuration")
                model, revision, processing, local, remotes, keep_alive, remote_timeout, local_timeout, cooldown = configuration
                embedder = self._build(RuntimeConfig(
                    runtime_root=self._storage.root.parent, embedding_ollama_model_name=model, embedding_model_revision=revision,
                    embedding_text_processing_version=processing, embedding_ollama_local_base_url=local,
                    embedding_ollama_remote_base_urls=remotes, embedding_ollama_keep_alive=keep_alive,
                    embedding_ollama_remote_timeout_seconds=remote_timeout, embedding_ollama_local_timeout_seconds=local_timeout,
                    embedding_ollama_fallback_cooldown_seconds=cooldown,
                ))
                if remote_only:
                    if not isinstance(embedder, OllamaFallbackEmbeddingProvider):
                        raise RuntimeError("Remote-only embedding requires a configured remote Ollama endpoint")
                    embedder.restrict_to_remote()
                if action is Action.DESCRIBE:
                    identity = cast(_IdentityProvider, embedder)
                    profile = {"provider_id": identity.provider_id, "model_name": identity.model_name,
                               "model_revision": identity.model_revision, "text_processing_version": identity.text_processing_version,
                               "configuration_fingerprint": identity.configuration_fingerprint}
                    return True, "", json.dumps(profile), "", 0
                self._repo = self._storage.open(generation)
                providers = embedder.providers if isinstance(embedder, OllamaFallbackEmbeddingProvider) else (embedder,)
                ollama = tuple(provider for provider in providers if isinstance(provider, OllamaEmbeddingProvider))
                if ollama:
                    digest = digest or ollama[0].model_digest()
                    for endpoint in ollama:
                        endpoint.expected_model_digest = digest
                elif digest:
                    raise RuntimeError("Pinned embedding model unavailable")
                self._provider = SQLiteVecL3Plugin(service=MemoryService(), repository=self._repo, embedding_provider=embedder)
                return True, "", json.dumps(self._provider.migration_identity), digest, 0
            repo, provider = self._repo, self._provider
            if repo is None or provider is None:
                raise RuntimeError("Embedding facet has no candidate")
            if action is Action.PREPARE:
                if rebuild:
                    provider.prepare_generation(repo)
                missing = [ref for (ref,) in repo.database.execute_sql("SELECT document_id FROM memory_document_projection")
                           if repo.get_embedding(ref + ":primary") is None]
                if missing:
                    provider.prepare_generation(repo, missing)
                return True, "", "", "", 0
            if action is Action.REFRESH:
                result = provider.refresh_indexes(limit=batch, retry_failed=True)
                count = result.get("refreshed", 0)
                if type(count) is not int or count < 0:
                    raise RuntimeError("Invalid embedding refresh count")
                return True, str(result.get("last_embedding_error") or ""), "", "", count
            if action is Action.RETRIEVAL:
                if document not in provider._vector_candidates(text, limit=batch):
                    raise RuntimeError("Representative vector retrieval failed")
                return True, "", "", "", 0
            raise RuntimeError("Unsupported embedding facet operation")
        except Exception as exc:
            return False, str(exc), "", "", 0

    def close(self) -> None:
        repo = self._repo
        if repo is not None:
            repo.close()
        self._provider = None
        self._repo = None
