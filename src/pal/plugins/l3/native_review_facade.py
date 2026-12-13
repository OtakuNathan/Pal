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

from pal.memory.contracts import L2Entry, L3BatchCommitRequest, L3CommitRequest, L3CorrectRequest, L3MutationResult, L3RecallView, MemoryQuery
from pal.memory.embedding import build_ollama_embedding_provider_from_config
from pal.memory.native_proposals import encode_json_value
from pal.memory.rendering import batch_failure_notice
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


class _ReadWithoutL2:
    """C++ projects the returned hits. This resident has no L2 heat or entries."""

    def project_l3_entries(self, entries: list[L2Entry], *, touch: bool, top_of_mind: bool = True) -> None:
        _ = entries, touch, top_of_mind

    def record_l3_recall(self, entries: list[L2Entry], hits: list[dict[str, Any]]) -> None:
        _ = entries, hits

    def project_mutation(self, result: L3MutationResult) -> None:
        raise RuntimeError("recall-only provider cannot publish mutations")

    def remove_projected_entries(self, entry_ids: list[str]) -> None:
        raise RuntimeError("recall-only provider cannot remove entries")


def _reply(code: int, *, digest: str = "", refs: str = "", result: str = "",
           status: str = "", diagnostic: str = "") -> ReviewReceipt:
    return code, digest, refs, result, status, diagnostic


def _published_files(storage: MemoryStorage, generation: str) -> bool:
    path = storage.path(generation)
    return (
        stat.S_ISREG(path.lstat().st_mode)
        and stat.S_ISREG((path.parent / "readers.lock").lstat().st_mode)
        and stat.S_ISDIR(path.parent.lstat().st_mode)
        and stat.S_ISDIR(path.parent.parent.lstat().st_mode)
        and stat.S_ISDIR(storage.root.lstat().st_mode)
    )


RecallQuery = tuple[str, str, str, str, str, str, tuple[str, ...], tuple[str, ...], str | None, int]
RecallReply = tuple[bool, str, str, str, str]


def vector_probe_facet(root: str, generation: str, text: str, limit: int,
                       embedding_values: EmbeddingValues) -> tuple[bool, bool, str, str, str]:
    """Return detached vector evidence for one published read-only generation."""
    provider_id = "sqlite_vec_l3"
    refused = (False, False, "", "", "Memory vector binding unavailable")
    if not generation or not 1 <= limit <= 40:
        return refused
    try:
        storage = MemoryStorage(Path(root), read_only=True)
        binding = (generation, provider_id)
        if storage.committed_binding() != binding or not _published_files(storage, generation):
            return refused
        embedding = build_ollama_embedding_provider_from_config(_EmbeddingConfiguration(*embedding_values))
        repository = storage.open(generation, read_only=True)
        provider = None
        try:
            if repository.generation_id != generation or storage.committed_binding() != binding:
                return refused
            provider = SQLiteVecL3Plugin(
                service=_ReadWithoutL2(), repository=repository, provider_id=provider_id,
                embedding_provider=embedding, use_default_embedding=False, read_only=True,
            )
            available = provider._vector_reads and not provider._indexing
            if not available:
                health = {"healthy": False, "detail": "generation index is rebuilding or its embedding identity differs"}
            else:
                health = provider._embedding_health() if text else {"healthy": True}
            scores = provider._vector_candidates(text, limit=limit) if available else {}
            reason = str(provider.last_embedding_error or health.get("last_error") or "").strip()
        finally:
            if provider is None:
                repository.close()
            else:
                provider.close()
        if storage.committed_binding() != binding:
            return refused
        return True, available, encode_json_value(scores), encode_json_value(health), reason
    except Exception as error:
        logging.getLogger(__name__).error("Memory vector probe failed (%s)", type(error).__name__)
        return refused


def recall_facet(root: str, generation: str, request: RecallQuery, embedding_values: EmbeddingValues,
                 *, _expected_provider: str = "sqlite_vec_l3") -> RecallReply:
    """Execute a prepared query on exactly the published read-only generation."""
    provider_id, ref, level, task, view, scope, queries, topics, kind, limit = request
    refused = (False, provider_id, "", "", "Memory recall binding unavailable")
    if not generation or provider_id != _expected_provider:
        return refused
    try:
        storage = MemoryStorage(Path(root), read_only=True)
        binding = (generation, provider_id)
        if storage.committed_binding() != binding or not _published_files(storage, generation):
            return refused
        query = MemoryQuery(
            mem_ref=ref or None, level=level, task_id=task or None, view=L3RecallView(view),
            scope=scope or None, queries=list(queries), topic_scope=list(topics), kind=kind, limit=limit,
        )
        embedding = build_ollama_embedding_provider_from_config(_EmbeddingConfiguration(*embedding_values))
        repository = storage.open(generation, read_only=True)
        provider = None
        try:
            if repository.generation_id != generation or storage.committed_binding() != binding:
                return refused
            provider = SQLiteVecL3Plugin(
                service=_ReadWithoutL2(), repository=repository, provider_id=provider_id,
                embedding_provider=embedding, use_default_embedding=False, read_only=True,
            )
            result = provider.recall(query)
            hits = encode_json_value(result.hits)
            metadata = encode_json_value(result.metadata)
        finally:
            if provider is None:
                repository.close()
            else:
                provider.close()
        if storage.committed_binding() != binding:
            return refused
        return True, provider_id, hits, metadata, ""
    except Exception as error:
        logging.getLogger(__name__).error("Native memory recall refused (%s)", type(error).__name__)
        return False, provider_id, "", "", "Memory recall could not be confirmed"


class _MutationWithoutL2(_ProjectionWithoutL2):
    def remove_projected_entries(self, entry_ids: list[str]) -> None:
        # Replacement and erasure retire durable entries. No L2 is mounted.
        _ = entry_ids


# The C++ owner prepares the DTO and owns tombstones. Physical erasure is
# allowed only for already committed tombstones in this exact generation.
MutationRequest = tuple[int, str, str]
MutationReply = tuple[int, str, str, str, str, str]


def mutation_facet(root: str, generation: str, request: MutationRequest, embedding_values: EmbeddingValues,
                   *, _expected_provider: str = "sqlite_vec_l3") -> MutationReply:
    kind, provider_id, body = request
    refused = (1, provider_id, "", "", "", "")
    if not generation or provider_id != _expected_provider or type(kind) is not int or kind not in (0, 1, 2, 3):
        return refused
    extent = 1  # not started
    try:
        observer = MemoryStorage(Path(root), read_only=True)
        binding = (generation, provider_id)
        if (not stat.S_ISREG(observer.catalog_path.lstat().st_mode)
                or observer.committed_binding() != binding or not _published_files(observer, generation)):
            return refused
        storage = MemoryStorage(Path(root))
        values = json.loads(body)
        if kind in (0, 1):
            prepared = L3CommitRequest(**values) if kind == 0 else L3CorrectRequest(**values)
            if not prepared.mutation_id:
                return refused
        elif kind == 2:
            if not isinstance(values, str) or not values:
                return refused
        elif (not isinstance(values, list) or not values
              or any(not isinstance(ref, str) or not ref or not observer.is_deleted(ref) for ref in values)):
            return refused
        embedding = build_ollama_embedding_provider_from_config(_EmbeddingConfiguration(*embedding_values))
        if embedding is None:
            return refused
        repository = storage.open(generation)
        provider = None
        try:
            provider = SQLiteVecL3Plugin(
                service=_MutationWithoutL2(), repository=repository, provider_id=provider_id,
                embedding_provider=embedding, use_default_embedding=False,
            )
            if (provider.read_only or not repository.writable or repository.generation_id != generation
                    or storage.committed_binding() != binding):
                return refused
            if kind == 2:
                return (0, provider_id, "ready", values, "{}", "{}")
            extent = 2  # entered provider, outcome unconfirmed
            if kind == 3:
                storage.purge_forgotten(repository, set(values))
                result = L3MutationResult(status="ok", document_id="", metadata={"deleted": True})
            elif isinstance(prepared, L3CommitRequest):
                result = provider.commit(prepared)
            else:
                result = provider.correct(prepared)
            if result.status == "ok":
                extent = 3  # durable success, even if serialization or close fails
            reply = (0, provider_id, str(result.status), result.document_id,
                     encode_json_value(result.hit), encode_json_value(result.metadata))
        finally:
            if provider is not None:
                provider.close()
            else:
                repository.close()
        if storage.committed_binding() != binding:
            return extent, provider_id, "", "", "", ""
        return reply
    except Exception as error:
        logging.getLogger(__name__).error("Native memory mutation receipt unavailable (%s)", type(error).__name__)
        return extent, provider_id, "", "", "", ""


def review_binding_facet(root: str, provider_id: str, generation: str, *, _expected_provider: str = "sqlite_vec_l3") -> tuple[int, str, str, str, bool, str]:
    """Read-only proof of the actual repository mounted by this facet.

    This does not provision a database, claim an embedding identity, or
    imply that a later embedding request is healthy.
    """
    refused = (1, provider_id, generation, "", False, "Physical Memory repository binding unavailable")
    if provider_id != _expected_provider:
        return refused
    storage = MemoryStorage(Path(root), read_only=True)
    try:
        if not generation:
            # An unselected factory owns only its declared capability.
            # It must not open or provision the selected provider's store.
            if storage.committed_binding()[1] == provider_id:
                return refused
            return 0, provider_id, "", "", False, ""
        if storage.committed_binding() != (generation, provider_id):
            return refused
        if not _published_files(storage, generation):
            return refused
        repository = storage.open(generation, read_only=True)
        try:
            repository.database.execute_sql("SELECT 1 FROM memory_facts LIMIT 0").fetchall()
            repository.database.execute_sql("SELECT 1 FROM memory_cases LIMIT 0").fetchall()
            repository.database.execute_sql("SELECT 1 FROM memory_batch_receipts LIMIT 0").fetchall()
            actual = repository.generation_id
        finally:
            repository.close()
        if actual != generation or storage.committed_binding() != (generation, provider_id):
            return refused
        return 0, provider_id, generation, actual, True, ""
    except Exception as error:
        logging.getLogger(__name__).error("Native Memory binding observation refused: %s", type(error).__name__)
        return 2, provider_id, generation, "", False, "Physical Memory binding observation unconfirmed"


def review_facet(root: str, generation: str, request: ReviewFacet, embedding_values: EmbeddingValues, *, _expected_provider: str = "sqlite_vec_l3") -> ReviewReceipt:
    kind, provider_id, batch, _source, requests, refs = request
    if provider_id != _expected_provider or not batch:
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
                repository=repository, provider_id=provider_id, embedding_provider=embedding, use_default_embedding=False,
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
                diagnostic="" if result.status == "ok" else batch_failure_notice(payload),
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
                  embedding_values: EmbeddingValues, *, _expected_provider: str = "sqlite_vec_l3") -> tuple[int, str, str, str]:
    """One detached physical effect under the native resident's exact root lease."""
    provider_id, limit, retry_failed = request
    if (provider_id != _expected_provider or type(limit) is not int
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
                                         provider_id=provider_id, embedding_provider=embedding, use_default_embedding=False)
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
                     embedding_values: EmbeddingValues, *, _expected_provider: str = "sqlite_vec_l3") -> tuple[int, str, str, str]:
    """Only committed-provider physical facts; zero limit is read-only describe.

    Native owns launch/claim, job progress, cancellation and terminal commit.
    This private Portal symbol never changes a migration row or selects a
    generation. It cannot be invoked through the human refresh limit parser.
    """
    provider_id, limit, retry_failed = request
    if (provider_id != _expected_provider or type(limit) is not int or not 0 <= limit <= 32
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
                                         provider_id=provider_id, embedding_provider=embedding, use_default_embedding=False, read_only=True)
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
                                       provider_id=provider_id, embedding_provider=embedding, use_default_embedding=False)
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


def swap_generation_facet(root: str, provider_id: str, source_provider: str, source: str, request: tuple[int, str, str],
                          embedding_values: EmbeddingValues, *, _expected_provider: str = "sqlite_vec_l3") -> tuple[int, str, str, str, str, str]:
    """A detached physical provider operation, not a job coordinator.

    The C++ owner owns journal admission, copying, cursors, fence and
    publication. This facet cannot allocate, publish or select a head.
    """
    from pal.memory.native_revision_archive import _revision, _lexical_text
    from pal.shared.text_search import jieba_fts_text

    kind, candidate, payload = request
    def result(code: int, generation: str = "", profile: str = "", data: str = "",
               diagnostic: str = "") -> tuple[int, str, str, str, str, str]:
        return code, provider_id, generation, profile, data, diagnostic

    def valid_generation(value: str) -> bool:
        return bool(value and len(value) <= 255 and all(c.isascii() and (c.isalnum() or c in "_-") for c in value))

    if (provider_id != _expected_provider or type(kind) is not int or kind not in range(5)
            or not isinstance(source_provider, str) or not source_provider or not valid_generation(source)
            or (kind == 0 and candidate != "") or (kind != 0 and (not valid_generation(candidate) or candidate == source))):
        return result(1, diagnostic="Invalid physical generation request.")
    if kind == 3:
        # The native archive snapshot supplies all five durable fields.
        # Return only the detached lexical contribution for those rows.
        try:
            if MemoryStorage(Path(root), read_only=True).committed_binding() != (source, source_provider):
                return result(1, diagnostic="Physical generation head changed.")
            rows = json.loads(payload)
            if not isinstance(rows, list) or any(not isinstance(row, str) for row in rows):
                return result(1, diagnostic="Invalid lexical snapshot.")
            output = []
            for raw in rows:
                row = _revision(raw)
                text = _lexical_text(row)
                output.append([*row, jieba_fts_text(text) if text is not None else None])
            return result(0, candidate, data=json.dumps(output, ensure_ascii=False, allow_nan=False))
        except Exception as error:
            logging.getLogger(__name__).error("Native generation lexical contribution failed: %s", type(error).__name__)
            return result(2, diagnostic="Physical lexical contribution unavailable.")

    if kind in (0, 1, 4) and payload != "":
        return result(1, diagnostic="Unexpected physical generation payload.")
    storage = MemoryStorage(Path(root))
    repo = None
    provider = None
    candidate_repo = None
    try:
        expected_head = candidate if kind == 4 else source
        if storage.committed_binding() != (expected_head, provider_id if kind == 4 else source_provider):
            return result(1, diagnostic="Physical generation head changed.")
        # Opening is scoped and cannot provision a missing generation.
        for generation_id in (expected_head,) if kind in (0, 4) else (source, candidate):
            path = storage.path(generation_id)
            if (not stat.S_ISREG(path.lstat().st_mode)
                    or not stat.S_ISREG((path.parent / "readers.lock").lstat().st_mode)
                    or not stat.S_ISDIR(path.parent.lstat().st_mode)
                    or not stat.S_ISDIR(path.parent.parent.lstat().st_mode)
                    or not stat.S_ISDIR(storage.root.lstat().st_mode)):
                return result(1, diagnostic="Physical generation storage unavailable.")
        embedding = build_ollama_embedding_provider_from_config(_EmbeddingConfiguration(*embedding_values))
        if embedding is None:
            return result(1, diagnostic="Physical embedding configuration unavailable.")
        repo = storage.open(expected_head, read_only=kind != 4)
        provider = SQLiteVecL3Plugin(service=_ProjectionWithoutL2(), repository=repo,
                                     provider_id=provider_id, embedding_provider=embedding, use_default_embedding=False, read_only=kind != 4)
        identity = provider.migration_identity
        profile = json.dumps(identity, ensure_ascii=False, allow_nan=False)
        if kind == 0:
            return result(0, source, profile)
        if kind == 4:
            if (storage.committed_binding() != (candidate, provider_id)
                    or storage.generation_profile(candidate) != identity or not provider.generation_is_bound(candidate)):
                return result(1, diagnostic="Physical generation binding differs from committed identity.")
            return result(0, candidate, profile)
        if storage.is_published(candidate):
            return result(1, diagnostic="Candidate is not private.")
        documents = None if kind == 1 else json.loads(payload)
        if kind == 2 and (not isinstance(documents, list) or any(not isinstance(doc, str) or not doc for doc in documents)):
            return result(1, diagnostic="Invalid physical replay documents.")
        candidate_repo = storage.open(candidate)
        provider.prepare_generation(candidate_repo, documents)
        if storage.committed_binding() != (source, source_provider) or storage.is_published(candidate):
            return result(2, diagnostic="Generation changed during physical preparation.")
        return result(0, candidate, profile)
    except Exception as error:
        logging.getLogger(__name__).error("Native generation physical outcome unconfirmed: %s", type(error).__name__)
        return result(2, diagnostic="Physical generation operation unconfirmed; inspect before resuming.")
    finally:
        if candidate_repo is not None:
            candidate_repo.close()
        if provider is not None:
            provider.close()
        elif repo is not None:
            repo.close()


def open_dreaming_preview(storage: MemoryStorage) -> SQLiteVecL3Plugin:
    """Open the private dry-run copy without attaching an L2 or a live writer."""
    if storage.read_only or storage.root.parent.parent.name != "dry_runs" or storage.deletion_source is None:
        raise ValueError("Dreaming requires a private preview workspace")
    repo = storage.open()
    try:
        return SQLiteVecL3Plugin(service=_ProjectionWithoutL2(), repository=repo)
    except BaseException:
        repo.close()
        raise


def open_dreaming_candidate(storage: MemoryStorage, source: str, values: EmbeddingValues) -> SQLiteVecL3Plugin:
    """Borrow only a published reader. The returned provider owns a new private copy."""
    binding = (source, "sqlite_vec_l3")
    if storage.read_only or storage.committed_binding() != binding or not _published_files(storage, source):
        raise RuntimeError("Dreaming source binding unavailable")
    embedding = build_ollama_embedding_provider_from_config(_EmbeddingConfiguration(*values))
    reader = storage.open(source, read_only=True)
    try:
        repo = storage.candidate(reader)
    finally:
        reader.close()
    try:
        if storage.committed_binding() != binding or storage.is_published(repo.generation_id):
            raise RuntimeError("Dreaming candidate binding changed")
        return SQLiteVecL3Plugin(service=_ProjectionWithoutL2(), repository=repo,
                                 embedding_provider=embedding, use_default_embedding=False)
    except BaseException:
        repo.close()
        raise
