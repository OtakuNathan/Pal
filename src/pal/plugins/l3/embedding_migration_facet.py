"""SQLiteVec's provider-specific indexing facet for the offline Native owner."""
from __future__ import annotations

from collections.abc import Callable
import json
from pathlib import Path
import stat
from typing import Any, Protocol, cast

from pal.core.runtime_config import RuntimeConfig
from pal.memory.contracts import L2Entry, L3MutationResult
from pal.memory.embedding import (
    EmbeddingProviderPort, OllamaEmbeddingProvider, OllamaFallbackEmbeddingProvider,
    build_ollama_embedding_provider_from_config,
)
from pal.memory.native_embedding_resume import Action, Reply, Request
from pal.memory.repository import MemoryDurableRepository
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin


class _IdentityProvider(EmbeddingProviderPort, Protocol):
    model_revision: str | None
    text_processing_version: str


class _OfflineProjection:
    """No conversation or L2 owner exists in an unpublished generation."""

    def project_mutation(self, result: L3MutationResult) -> None:
        raise RuntimeError("Embedding migration does not admit L3 mutation projection")

    def remove_projected_entries(self, entry_ids: list[str]) -> None:
        raise RuntimeError("Embedding migration does not admit L3 removal")

    def project_l3_entries(self, entries: list[L2Entry], *, touch: bool, top_of_mind: bool = True) -> None:
        raise RuntimeError("Embedding migration does not admit L2 projection")

    def record_l3_recall(self, entries: list[L2Entry], hits: list[dict[str, Any]]) -> None:
        raise RuntimeError("Embedding migration does not admit recall")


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
                path = self._storage.path(generation)
                if (not stat.S_ISREG(path.lstat().st_mode)
                        or not stat.S_ISREG((path.parent / "readers.lock").lstat().st_mode)
                        or not stat.S_ISDIR(path.parent.lstat().st_mode)
                        or not stat.S_ISDIR(path.parent.parent.lstat().st_mode)
                        or not stat.S_ISDIR(self._storage.root.lstat().st_mode)):
                    raise RuntimeError("Native embedding candidate storage is unavailable")
                self._repo = self._storage.open(generation)
                providers = embedder.providers if isinstance(embedder, OllamaFallbackEmbeddingProvider) else (embedder,)
                ollama = tuple(provider for provider in providers if isinstance(provider, OllamaEmbeddingProvider))
                if ollama:
                    digest = digest or ollama[0].model_digest()
                    for endpoint in ollama:
                        endpoint.expected_model_digest = digest
                elif digest:
                    raise RuntimeError("Pinned embedding model unavailable")
                self._provider = SQLiteVecL3Plugin(service=_OfflineProjection(), repository=self._repo, embedding_provider=embedder)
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
        provider, repo = self._provider, self._repo
        if provider is not None:
            provider.close()
        elif repo is not None:
            repo.close()
        self._provider = None
        self._repo = None

# These entries belong only to the optional physical language image. The
# native offline CLI holds the exclusive runtime-root lease throughout.
_native_facets: dict[str, EmbeddingIndexFacet] = {}


def open_embedding_facet(root: str) -> int:
    if root in _native_facets:
        return 1
    _native_facets[root] = EmbeddingIndexFacet(MemoryStorage(Path(root)), build_ollama_embedding_provider_from_config)
    return 0


def invoke_embedding_facet(root: str, request: Request) -> Reply:
    facet = _native_facets.get(root)
    if facet is None:
        return False, "Embedding provider facet is unavailable", "", "", 0
    return facet(request)


def close_embedding_facet(root: str) -> int:
    facet = _native_facets.get(root)
    if facet is None:
        return 0
    facet.close()
    del _native_facets[root]
    return 0
