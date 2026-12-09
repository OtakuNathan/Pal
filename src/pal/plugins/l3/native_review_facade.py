"""Scoped SQLite L3 review effects for the independent native Resident.

The C++ Review coordinator owns authorization, review transactions and
settlement. This provider-only facade owns the already published
repository generation and its physical receipt/commit operations. It
never constructs MemoryService, L1/L2 or a Python turn runtime.
"""
from __future__ import annotations

from dataclasses import asdict, dataclass
import json
from pathlib import Path
import stat
from typing import Any
import logging

from pal.memory.contracts import L2Entry, L3BatchCommitRequest, L3CommitRequest, L3MutationResult
from pal.memory.embedding import build_ollama_embedding_provider_from_config
from pal.memory.review_presentation import _batch_failure_notice
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.sqlite_vec import ForgottenReviewSource, SQLiteVecL3Plugin

ReviewFacet = tuple[int, str, str, str, str, tuple[str, ...]]
ReviewReceipt = tuple[int, str, str, str, str, str]

EmbeddingValues = tuple[str, str, str, str, str, tuple[str, ...], float, float, float]


@dataclass(frozen=True, slots=True)
class _EmbeddingConfiguration:
    embedding_ollama_model_name: str
    embedding_model_revision: str
    embedding_text_processing_version: str
    embedding_ollama_keep_alive: str
    embedding_ollama_local_base_url: str
    embedding_ollama_remote_base_urls: tuple[str, ...]
    embedding_ollama_local_timeout_seconds: float
    embedding_ollama_remote_timeout_seconds: float
    embedding_ollama_fallback_cooldown_seconds: float


class _ProjectionWithoutL2:
    """The Native resident deliberately has no L2 projection owner."""

    def project_mutation(self, result: L3MutationResult) -> None:
        # The provider has committed the durable L3 document. No L2 is
        # mounted in this graph, so there is no L2 publication effect.
        _ = result

    def remove_projected_entries(self, entry_ids: list[str]) -> None:
        raise RuntimeError("review-only provider does not admit removal")

    def project_l3_entries(self, entries: list[L2Entry], *, touch: bool, top_of_mind: bool = True) -> None:
        raise RuntimeError("review-only provider does not admit recall projection")

    def record_l3_recall(self, entries: list[L2Entry], hits: list[dict[str, Any]]) -> None:
        raise RuntimeError("review-only provider does not admit recall")


def _reply(code: int, *, digest: str = "", refs: str = "", result: str = "",
           status: str = "", diagnostic: str = "") -> ReviewReceipt:
    return code, digest, refs, result, status, diagnostic


def review_facet(root: str, generation: str, request: ReviewFacet, embedding_values: EmbeddingValues) -> ReviewReceipt:
    kind, provider_id, batch, _source, requests, refs = request
    if provider_id != "sqlite_vec_l3" or not batch:
        return _reply(3, diagnostic="Memory review provider unavailable.")
    # Source-dependent proposals require an actual producer-owned
    # validation port. The SQLite provider cannot infer that authority.
    if kind == 1:
        return _reply(2, diagnostic="Memory proposal source verification unavailable.")
    if kind not in (0, 2):
        return _reply(2, diagnostic="Invalid memory review provider operation.")
    storage = MemoryStorage(Path(root))
    try:
        if storage.committed_binding() != (generation, provider_id):
            return _reply(3, diagnostic="Memory review provider generation changed.")
        generation_path = storage.path(generation)
        # This scoped plugin does not provision missing committed storage.
        # The common resident already owns the private runtime root lease.
        try:
            if (not stat.S_ISREG(generation_path.lstat().st_mode)
                    or not stat.S_ISREG((generation_path.parent / "readers.lock").lstat().st_mode)
                    or not stat.S_ISDIR(generation_path.parent.lstat().st_mode)
                    or not stat.S_ISDIR(generation_path.parent.parent.lstat().st_mode)
                    or not stat.S_ISDIR(storage.root.lstat().st_mode)):
                return _reply(3, diagnostic="Memory review committed storage unavailable.")
        except FileNotFoundError:
            return _reply(3, diagnostic="Memory review committed storage unavailable.")
        if kind == 0:
            # Reconciliation runs under the native review transaction.
            # Do not create schema, claim an embedding space or wait for
            # another write transaction merely to observe a receipt.
            repository = storage.open(generation, read_only=True)
            try:
                receipt = repository.read_batch_receipt(batch)
                if receipt is None:
                    return _reply(1)
                return _reply(0, digest=receipt.request_hash, refs=receipt.results_json)
            finally:
                repository.close()
        embedding = build_ollama_embedding_provider_from_config(_EmbeddingConfiguration(*embedding_values))
        if embedding is None:
            return _reply(3, diagnostic="Memory review provider embedding configuration unavailable.")
        repository = storage.open(generation)
        provider = None
        try:
            # Same provider implementation as the legacy plugin; the
            # narrower facade cannot perform unrelated memory operations.
            provider = SQLiteVecL3Plugin(
                service=_ProjectionWithoutL2(),
                repository=repository, embedding_provider=embedding, use_default_embedding=False,
            )
            if storage.committed_binding() != (generation, provider_id):
                return _reply(3, diagnostic="Memory review provider generation changed.")
            items = tuple(L3CommitRequest(**item) for item in json.loads(requests))
            try:
                result = provider.commit_review_batch(L3BatchCommitRequest(batch, items), refs)
            except ForgottenReviewSource:
                return _reply(2, diagnostic="The proposal references forgotten content; review its source again.")
            payload = asdict(result)
            return _reply(
                0, refs=json.dumps([item.document_id for item in result.results], ensure_ascii=False),
                result=json.dumps(payload, ensure_ascii=False), status=result.status,
                diagnostic="" if result.status == "ok" else _batch_failure_notice(payload),
            )
        finally:
            if provider is not None:
                provider.close()
            else:
                repository.close()
    except Exception as error:
        # Provider details belong in its local logs; the native coordinator
        # retains the approval and reconciles exact durable receipts.
        logging.getLogger(__name__).error("Native memory review provider outcome unconfirmed: %s", type(error).__name__)
        return _reply(3, diagnostic="Memory review provider outcome unconfirmed; inspect or reopen the batch.")


def refresh_facet(root: str, generation: str, request: tuple[str | None, int, bool],
                  embedding_values: EmbeddingValues) -> tuple[int, str, str, str]:
    """One detached physical effect under the native resident's exact root lease."""
    provider_id, limit, retry_failed = request
    if (provider_id != "sqlite_vec_l3" or type(limit) is not int
            or not 1 <= limit <= 10000 or type(retry_failed) is not bool):
        return 1, "", "", "Invalid memory index refresh arguments"
    storage = MemoryStorage(Path(root))
    try:
        if storage.committed_binding() != (generation, provider_id):
            return 1, provider_id, "", "Memory index refresh provider generation changed."
        path = storage.path(generation)
        if (not stat.S_ISREG(path.lstat().st_mode)
                or not stat.S_ISREG((path.parent / "readers.lock").lstat().st_mode)
                or not stat.S_ISDIR(path.parent.lstat().st_mode)
                or not stat.S_ISDIR(path.parent.parent.lstat().st_mode)
                or not stat.S_ISDIR(storage.root.lstat().st_mode)):
            return 1, provider_id, "", "Memory index refresh committed storage unavailable."
        embedding = build_ollama_embedding_provider_from_config(_EmbeddingConfiguration(*embedding_values))
        if embedding is None:
            return 1, provider_id, "", "Memory index refresh embedding configuration unavailable."
        repository = storage.open(generation)
        provider = None
        try:
            provider = SQLiteVecL3Plugin(service=_ProjectionWithoutL2(), repository=repository,
                                         embedding_provider=embedding, use_default_embedding=False)
            if storage.committed_binding() != (generation, provider_id):
                return 2, provider_id, "", "Memory index refresh provider generation changed during opening."
            result = provider.refresh_indexes(limit=limit, retry_failed=retry_failed)
            return 0, provider_id, json.dumps(result, ensure_ascii=False, allow_nan=False), ""
        finally:
            if provider is not None:
                provider.close()
            else:
                repository.close()
    except Exception as error:
        logging.getLogger(__name__).error("Native memory index refresh outcome unconfirmed: %s", type(error).__name__)
        return 2, provider_id, "", "Memory index refresh outcome unconfirmed; inspect provider before retrying."


def swap_index_facet(root: str, generation: str, request: tuple[str | None, int, bool],
                     embedding_values: EmbeddingValues) -> tuple[int, str, str, str]:
    """Only committed-provider physical facts; zero limit is read-only describe.

    Native owns launch/claim, job progress, cancellation and terminal commit.
    This private Portal symbol never changes a migration row or selects a
    generation. It cannot be invoked through the human refresh limit parser.
    """
    provider_id, limit, retry_failed = request
    if (provider_id != "sqlite_vec_l3" or type(limit) is not int or not 0 <= limit <= 32
            or retry_failed is not True):
        return 1, "", "", "Invalid memory swap index facet arguments"
    storage = MemoryStorage(Path(root))
    try:
        if storage.committed_binding() != (generation, provider_id):
            return 1, provider_id, "", "Memory swap index generation changed."
        path = storage.path(generation)
        if (not stat.S_ISREG(path.lstat().st_mode)
                or not stat.S_ISREG((path.parent / "readers.lock").lstat().st_mode)
                or not stat.S_ISDIR(path.parent.lstat().st_mode)
                or not stat.S_ISDIR(path.parent.parent.lstat().st_mode)
                or not stat.S_ISDIR(storage.root.lstat().st_mode)):
            return 1, provider_id, "", "Memory swap index committed storage unavailable."
        embedding = build_ollama_embedding_provider_from_config(_EmbeddingConfiguration(*embedding_values))
        if embedding is None:
            return 1, provider_id, "", "Memory swap index embedding configuration unavailable."
        # A describe cannot claim a space, provision storage, advance the
        # journal or ask the embedding service to generate vectors.
        repo = storage.open(generation, read_only=True)
        observer = None
        try:
            observer = SQLiteVecL3Plugin(service=_ProjectionWithoutL2(), repository=repo,
                                         embedding_provider=embedding, use_default_embedding=False, read_only=True)
            identity = observer.migration_identity
            if storage.committed_binding() != (generation, provider_id) or storage.generation_profile(generation) != identity:
                return 1, provider_id, "", "Memory swap index provider identity differs from the committed profile."
            if limit == 0:
                return 0, provider_id, json.dumps({"profile": identity}, ensure_ascii=False), ""
        finally:
            if observer is not None:
                observer.close()
            else:
                repo.close()
        repository = storage.open(generation)
        worker = None
        try:
            worker = SQLiteVecL3Plugin(service=_ProjectionWithoutL2(), repository=repository,
                                       embedding_provider=embedding, use_default_embedding=False)
            if (storage.committed_binding() != (generation, provider_id)
                    or worker.migration_identity != identity or storage.generation_profile(generation) != identity):
                return 2, provider_id, "", "Memory swap index provider binding changed during opening."
            result = worker.index_generation(generation, limit=limit)
            report = {"profile": identity, "pending": result["pending"], "refreshed": result.get("refreshed", 0),
                      "error": result.get("last_embedding_error", ""), "read_only": result.get("read_only", False)}
            return 0, provider_id, json.dumps(report, ensure_ascii=False, allow_nan=False), ""
        finally:
            if worker is not None:
                worker.close()
            else:
                repository.close()
    except Exception as error:
        logging.getLogger(__name__).error("Native memory swap index physical outcome unconfirmed: %s", type(error).__name__)
        return 2, provider_id, "", "Memory swap index physical outcome unconfirmed; inspect before resuming."
