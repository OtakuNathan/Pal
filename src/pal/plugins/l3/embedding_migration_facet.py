"""SQLiteVec's provider-specific indexing facet for the offline Native owner."""
from __future__ import annotations

from collections.abc import Callable
import json

from pal.memory.embedding import EmbeddingProviderPort, OllamaEmbeddingProvider, OllamaFallbackEmbeddingProvider
from pal.memory.native_embedding_resume import Action, Reply, Request
from pal.memory.repository import MemoryDurableRepository
from pal.memory.service import MemoryService
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin


class EmbeddingIndexFacet:
    """An exact candidate repository, never the migration journal or head."""

    def __init__(self, storage: MemoryStorage, build_provider: Callable[[dict[str, str | list[str]]], EmbeddingProviderPort]) -> None:
        self._storage = storage
        self._build = build_provider
        self._repo: MemoryDurableRepository | None = None
        self._provider: SQLiteVecL3Plugin | None = None

    def __call__(self, request: Request) -> Reply:
        try:
            operation, generation, patch, digest, document, text, remote_only, rebuild, batch = request
            action = Action(operation)
            if action is Action.CLOSE:
                self.close()
                return True, "", "", "", 0
            if action is Action.OPEN:
                if self._repo is not None:
                    raise RuntimeError("Embedding facet already owns a candidate")
                self._repo = self._storage.open(generation)
                embedder = self._build(json.loads(patch))
                if remote_only:
                    if not isinstance(embedder, OllamaFallbackEmbeddingProvider):
                        raise RuntimeError("Remote-only embedding requires a configured remote Ollama endpoint")
                    embedder.restrict_to_remote()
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
