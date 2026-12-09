from __future__ import annotations

import hashlib
import json
import math
import os
import sqlite3
import threading
from contextlib import contextmanager
from dataclasses import dataclass
from datetime import datetime
from typing import Any, BinaryIO

from peewee import Value

from pal.foundation import utc_now
from pal.memory.models import (
    MemoryCaseModel,
    MemoryEmbeddingModel,
    MemoryEmbeddingVecModel,
    MemoryFactModel,
    MemoryTopicModel,
    memory_model_set,
)
from pal.memory.schema import ensure_memory_schema, ensure_sqlite_vec_loaded
from pal.memory.embedding_space import read_space, require_vector
from pal.memory.native_generation_lifecycle import NativeGenerationFenceToken
from pal.memory.native_swap_precommit import PrecommitReceipt
from pal.memory.native_swap_publication import PublicationReceipt

from pal.memory.contracts import L3BatchReceipt, L3ProviderPort, L3ProviderResolver
from pal.memory.swap_state import binding_ready
from pal.shared.text_search import compile_jieba_fts_queries, jieba_fts_text, normalize_search_text


class L3ProviderSelector:
    def __init__(self, resolver: L3ProviderResolver, active_provider_id: str = "null_l3"):
        self.resolver = resolver
        self._active_provider_id = active_provider_id

    @property
    def active_provider_id(self) -> str:
        return self._active_provider_id

    def _adopt(self, provider_id: str) -> None:
        """Memory installs a startup binding or a committed catalog identity."""
        self._active_provider_id = provider_id

    def adopt_default(self, provider_id: str) -> None:
        if self.active_provider_id == "null_l3" and provider_id != "null_l3":
            self._adopt(provider_id)

    def is_committed(self, provider_id: str, generation_id: str, *,
                     catalog_provider: str, catalog_generation: str) -> bool:
        return catalog_generation == generation_id and catalog_provider == provider_id

    def is_bound(self, provider_id: str, generation_id: str, *,
                 repository_generation: str, backend_ready: bool) -> bool:
        return binding_ready(repository_generation == generation_id, backend_ready,
                             self.active_provider_id == provider_id)

    def resolve(self) -> L3ProviderPort:
        return self.resolver(self.active_provider_id)


class MemoryDurableRepository:
    def __init__(self, database=None, *, read_only: bool = False) -> None:
        self.database = database if database is not None else MemoryFactModel._meta.database
        self.read_only = read_only
        self.Fact, self.Case, self.Topic, self.Embedding, self.Vector = memory_model_set(self.database)
        self.generation_id = ""
        self.catalog = None
        self.excluded_refs: set[str] = set()
        self.write_lock = threading.RLock()
        self._frozen = False
        self._frozen_writer = None
        self._native_fence: NativeGenerationFenceToken | None = None
        self.connection_lease: BinaryIO | None = None

    @property
    def frozen(self) -> bool:
        return self._frozen or bool(self.catalog is not None and self.catalog.is_frozen(self.generation_id))

    @property
    def writable(self) -> bool:
        return not (self.read_only or self.frozen or
                    (self.catalog is not None and self.catalog.is_retired(self.generation_id)))

    @contextmanager
    def write_transaction(self):
        with self.write_lock:
            if self.read_only or self.frozen:
                raise PermissionError("memory generation is read-only or frozen")
            lease = self.catalog.writer_lock(self.generation_id) if self.catalog is not None and not self.database.in_transaction() else None
            try:
                if self.frozen:
                    raise PermissionError("memory generation was frozen while waiting for a writer")
                if self.catalog is not None and self.catalog.is_retired(self.generation_id):
                    raise PermissionError("retired memory generation cannot accept writes")
                with self.database.atomic():
                    yield
            finally:
                if lease is not None:
                    lease.close()

    def freeze(self) -> None:
        with self.write_lock:
            if self._frozen:
                return
            if self.catalog is not None and self.catalog.catalogue_initializer is not None:
                identity = self.catalog.native_repository_identity(self)
                self._native_fence = self.catalog.catalogue_initializer.lifecycle.acquire(self.catalog.root.parent, identity)
                self._frozen = True
                return
            if self.catalog is not None:
                self._frozen_writer = self.catalog.writer_lock(self.generation_id)
                try:
                    with self.database.atomic():
                        self.database.execute_sql("UPDATE memory_generation_guard SET writable=0 WHERE singleton=1")
                    self.catalog.set_frozen(self.generation_id, True)
                except BaseException:
                    try:
                        with self.database.atomic():
                            self.database.execute_sql("UPDATE memory_generation_guard SET writable=1 WHERE singleton=1")
                    finally:
                        self._frozen_writer.close()
                        self._frozen_writer = None
                    raise
            self._frozen = True

    def thaw(self) -> None:
        with self.write_lock:
            if self.catalog is not None and self.catalog.catalogue_initializer is not None:
                token = self._native_fence
                if token is None:
                    raise RuntimeError("native memory thaw requires its exact writer lease")
                try:
                    token.release()
                finally:
                    self._native_fence = None
                    self._frozen = False
                return
            try:
                if self.catalog is not None:
                    if not self.catalog.is_retired(self.generation_id):
                        with self.database.atomic():
                            self.database.execute_sql("UPDATE memory_generation_guard SET writable=1 WHERE singleton=1")
                    self.catalog.set_frozen(self.generation_id, False)
            finally:
                self._frozen = False
                if self._frozen_writer is not None:
                    self._frozen_writer.close()
                    self._frozen_writer = None

    def verify_native_swap(self, job_id: str, candidate: str) -> PrecommitReceipt:
        with self.write_lock:
            if not self._frozen or self._native_fence is None:
                raise RuntimeError("Memory verification requires the exact native source write fence")
            return self._native_fence.verify_swap(job_id, candidate)

    def publish_native_swap(self, job_id: str, candidate: str, rows: str) -> PublicationReceipt:
        with self.write_lock:
            if not self._frozen or self._native_fence is None:
                raise RuntimeError("Memory publication requires the exact native source write fence")
            return self._native_fence.publish_swap(job_id, candidate, rows)

    @property
    def owns_write_fence(self) -> bool:
        return self._frozen and (self._native_fence is not None or self._frozen_writer is not None)

    def close(self) -> None:
        self.database.close_all()
        if self.connection_lease is not None:
            self.connection_lease.close()
            self.connection_lease = None

    def ensure_schema(self) -> None:
        if self.read_only or os.environ.get("PAL_DATABASE_READ_ONLY") == "1":
            return
        self.database.create_tables([self.Fact, self.Case, self.Topic, self.Embedding, self.Vector], safe=True)
        ensure_memory_schema(self.database)
        self.ensure_fts_indexes_synced()

    def read_batch_receipt(self, batch_id: str) -> L3BatchReceipt | None:
        row = self.database.execute_sql(
            "SELECT request_hash,results_json FROM memory_batch_receipts WHERE batch_id=?", (batch_id,)
        ).fetchone()
        return L3BatchReceipt(row[0], row[1]) if row is not None else None

    def upsert_fact(self, *, fact_id: str, payload: dict[str, Any]) -> MemoryFactModel:
        now = utc_now()
        instance = self.Fact.get_or_none(self.Fact.fact_id == fact_id)
        if instance is None:
            return self.Fact.create(
                fact_id=fact_id,
                created_at=now,
                updated_at=now,
                **payload,
            )
        for key, value in payload.items():
            setattr(instance, key, value)
        instance.updated_at = now
        instance.save()
        return instance

    def upsert_case(self, *, case_id: str, payload: dict[str, Any]) -> MemoryCaseModel:
        now = utc_now()
        instance = self.Case.get_or_none(self.Case.case_id == case_id)
        if instance is None:
            return self.Case.create(
                case_id=case_id,
                created_at=now,
                updated_at=now,
                **payload,
            )
        for key, value in payload.items():
            setattr(instance, key, value)
        instance.updated_at = now
        instance.save()
        return instance

    def get_fact(self, fact_id: str) -> MemoryFactModel | None:
        return self.Fact.get_or_none(self.Fact.fact_id == fact_id)

    def get_case(self, case_id: str) -> MemoryCaseModel | None:
        return self.Case.get_or_none(self.Case.case_id == case_id)

    def get_document(self, document_id: str, *, include_retired: bool = False) -> dict[str, Any] | None:
        if document_id in self.excluded_refs or (self.catalog is not None and self.catalog.is_deleted(document_id)):
            return None
        kind, _, raw_id = document_id.partition(":")
        if kind == "fact":
            fact = self.get_fact(raw_id)
            if fact is None or (not include_retired and fact.lifecycle != "active"):
                return None
            return {
                "document_id": document_id,
                "document_kind": "fact",
                "scope": fact.scope,
                "task_id": fact.task_id,
                "title": fact.title or "",
                "summary": fact.summary,
                "search_text": fact.search_text,
                "rendered": fact.summary,
                "payload": dict(fact.payload_blob or {}),
                "canonical_key": fact.canonical_key,
                "dedupe_fingerprint": fact.dedupe_fingerprint,
                "use_count": fact.use_count,
                "last_used_at": fact.last_used_at,
                "created_at": fact.created_at,
                "updated_at": fact.updated_at,
                "content_revision": fact.content_revision,
                "topics": self.list_document_topics(document_id),
                "generation_id": self.generation_id,
            }
        if kind == "case":
            case = self.get_case(raw_id)
            if case is None or (not include_retired and case.lifecycle != "active"):
                return None
            return {
                "document_id": document_id,
                "document_kind": "case",
                "scope": case.scope,
                "task_id": case.task_id,
                "title": case.title or "",
                "summary": case.summary,
                "search_text": case.search_text,
                "rendered": "\n".join(
                    part
                    for part in (
                        case.summary,
                        f"Situation: {case.situation_text}" if case.situation_text else "",
                        f"Task: {case.task_text}" if case.task_text else "",
                        f"Action: {case.action_text}" if case.action_text else "",
                        f"Result: {case.result_text}" if case.result_text else "",
                    )
                    if part
                ),
                "payload": {
                    **dict(case.payload_blob or {}),
                    "situation_text": case.situation_text,
                    "task_text": case.task_text,
                    "action_text": case.action_text,
                    "result_text": case.result_text,
                },
                "dedupe_fingerprint": case.dedupe_fingerprint,
                "use_count": case.use_count,
                "last_used_at": case.last_used_at,
                "created_at": case.created_at,
                "updated_at": case.updated_at,
                "canonical_key": case.canonical_key,
                "content_revision": case.content_revision,
                "topics": self.list_document_topics(document_id),
                "generation_id": self.generation_id,
            }
        return None

    def list_projection_rows(self) -> list[dict[str, Any]]:
        db = self.Fact._meta.database
        cursor = db.execute_sql(
            """
            SELECT
                document_id,
                document_kind,
                scope,
                task_id,
                title,
                summary,
                search_text,
                rendered,
                use_count,
                last_used_at,
                created_at,
                updated_at
            FROM memory_document_projection
            ORDER BY document_id
            """
        )
        columns = [column[0] for column in cursor.description]
        return [dict(zip(columns, row)) for row in cursor.fetchall()]

    def ensure_fts_indexes_synced(self) -> None:
        projection_count = self._count_projection_rows()
        if self._count_fts_rows("memories_fts") == projection_count:
            return
        self.rebuild_fts_indexes()

    def rebuild_fts_indexes(self) -> None:
        db = self.Fact._meta.database
        with db.atomic():
            db.execute_sql("DELETE FROM memories_fts")
            for row in self.list_projection_rows():
                self._insert_fts_row("memories_fts", row)
            db.execute_sql("INSERT INTO memories_fts(memories_fts) VALUES ('optimize')")

    def _count_projection_rows(self) -> int:
        db = self.Fact._meta.database
        cursor = db.execute_sql("SELECT COUNT(*) FROM memory_document_projection")
        row = cursor.fetchone()
        return int(row[0]) if row else 0

    def _count_fts_rows(self, table_name: str) -> int:
        db = self.Fact._meta.database
        cursor = db.execute_sql(f"SELECT COUNT(*) FROM {table_name}")
        row = cursor.fetchone()
        return int(row[0]) if row else 0

    def sync_fts_row(self, document_id: str) -> None:
        row = self.get_document(document_id)
        db = self.Fact._meta.database
        db.execute_sql("DELETE FROM memories_fts WHERE document_id = ?", (document_id,))
        if row is None:
            return
        self._insert_fts_row("memories_fts", row)

    def delete_document(self, document_id: str, *, physical=False) -> dict[str, Any] | None:
        normalized = str(document_id or "").strip()
        if not normalized:
            return None
        existing = self.get_document(normalized)
        if existing is None and not physical:
            return None
        kind, _, raw_id = normalized.partition(":")
        db = self.Fact._meta.database
        embedding_ids = [
            str(row.embedding_id)
            for row in self.Embedding.select(self.Embedding.embedding_id).where(
                self.Embedding.document_id == normalized
            )
        ]
        vector_rowids = [rowid for embedding_id in embedding_ids if (rowid := self._get_vector_rowid(embedding_id)) is not None]
        with db.atomic():
            db.execute_sql("DELETE FROM memory_revisions WHERE document_id = ?", (normalized,))
            db.execute_sql("DELETE FROM memories_fts WHERE document_id = ?", (normalized,))
            self.Topic.delete().where(self.Topic.document_id == normalized).execute()
            if vector_rowids:
                self._delete_vec_index_rows(vector_rowids)
            if embedding_ids:
                self.Vector.delete().where(self.Vector.embedding_id.in_(embedding_ids)).execute()
            self.Embedding.delete().where(self.Embedding.document_id == normalized).execute()
            if kind == "fact":
                self.Fact.delete().where(self.Fact.fact_id == raw_id).execute()
            elif kind == "case":
                self.Case.delete().where(self.Case.case_id == raw_id).execute()
            else:
                return None
        return existing or {"document_id": normalized}

    def _delete_vec_index_rows(self, rowids: list[int]) -> None:
        if not rowids:
            return
        db = self.Vector._meta.database
        cursor = db.execute_sql("SELECT name FROM sqlite_master WHERE type='table' "
                                "AND name GLOB 'memory_vec_idx_*' AND sql LIKE '%USING vec0%'")
        table_names = [str(row[0]) for row in cursor.fetchall()]
        if table_names:
            status = ensure_sqlite_vec_loaded(self.database)
            if not status.available:
                raise RuntimeError(f"Cannot maintain existing memory vector indexes: {status.detail}")
        for table_name in table_names:
            for rowid in rowids:
                db.execute_sql(f"DELETE FROM {table_name} WHERE rowid = ?", (int(rowid),))

    def retire_document_embeddings(self, document_id: str) -> None:
        """Withdraw search entries while retaining vectors for revision history."""
        with self.write_transaction():
            rowids = [int(row[0]) for row in self.database.execute_sql(
                "SELECT rowid FROM memory_embedding_vec WHERE embedding_id IN "
                "(SELECT embedding_id FROM memory_embeddings WHERE document_id=?)", (document_id,))]
            self._delete_vec_index_rows(rowids)
            self.Embedding.update(index_status="stale").where(self.Embedding.document_id == document_id).execute()

    def _insert_fts_row(self, table_name: str, row: dict[str, Any]) -> None:
        db = self.Fact._meta.database
        db.execute_sql(
            f"INSERT INTO {table_name}(document_id, title, summary, search_text) VALUES (?, ?, ?, ?)",
            (
                str(row.get("document_id") or ""),
                jieba_fts_text(row.get("title")),
                jieba_fts_text(row.get("summary")),
                jieba_fts_text(row.get("search_text")),
            ),
        )

    def replace_topics(self, document_id: str, topics: list[str]) -> None:
        self.Topic.delete().where(self.Topic.document_id == document_id).execute()
        if not topics:
            return
        now = utc_now()
        seen: set[str] = set()
        for topic in topics:
            normalized = normalize_topic(topic)
            if not normalized or normalized in seen:
                continue
            seen.add(normalized)
            self.Topic.create(
                topic_id=f"{document_id}:{normalized}",
                document_id=document_id,
                topic=str(topic).strip(),
                normalized_topic=normalized,
                created_at=now,
            )

    def list_document_topics(self, document_id: str) -> list[str]:
        query = (
            self.Topic.select()
            .where(self.Topic.document_id == document_id)
            .order_by(self.Topic.normalized_topic, self.Topic.topic_id)
        )
        return [str(row.topic).strip() for row in query if str(row.topic or "").strip()]

    def queue_embedding(
        self,
        *,
        document_id: str,
        source_text: str,
        space_profile: dict[str, str | None],
        provider_id: str,
        model_name: str,
        embedding_kind: str = "primary",
        index_status: str = "pending",
        last_error: str | None = None,
        model_revision: str | None = None,
        text_processing_version: str = "search_text_v1",
    ) -> MemoryEmbeddingModel:
        space = read_space(self.database.connection())
        metadata_profile = dict(provider_id=provider_id, model_name=model_name, model_revision=model_revision,
                                text_processing_version=text_processing_version)
        if (space is None or space.profile != space_profile
                or any(space.profile[key] != value for key, value in metadata_profile.items())):
            raise RuntimeError("Embedding metadata requires this generation's declared space")
        embedding_id = f"{document_id}:{embedding_kind}"
        source_text_hash = hashlib.sha256(source_text.encode("utf-8")).hexdigest()
        now = utc_now()
        instance = self.Embedding.get_or_none(self.Embedding.embedding_id == embedding_id)
        if instance is None:
            return self.Embedding.create(
                embedding_id=embedding_id,
                document_id=document_id,
                embedding_kind=embedding_kind,
                provider_id=provider_id,
                model_name=model_name,
                model_revision=model_revision,
                text_processing_version=text_processing_version,
                source_text_hash=source_text_hash,
                embedding_norm=None,
                index_status=index_status,
                last_error=last_error,
                created_at=now,
                updated_at=now,
            )
        instance.document_id = document_id
        instance.embedding_kind = embedding_kind
        instance.provider_id = provider_id
        instance.model_name = model_name
        instance.model_revision = model_revision
        instance.text_processing_version = text_processing_version
        instance.source_text_hash = source_text_hash
        instance.index_status = index_status
        instance.last_error = last_error
        instance.updated_at = now
        instance.save()
        return instance

    def _active_embedding_condition(self):
        return (self.Embedding.document_id.in_(self.Fact.select(Value("fact:").concat(self.Fact.fact_id)).where(self.Fact.lifecycle == "active"))
                | self.Embedding.document_id.in_(self.Case.select(Value("case:").concat(self.Case.case_id)).where(self.Case.lifecycle == "active")))

    def list_pending_embeddings(self, *, limit: int) -> list[MemoryEmbeddingModel]:
        query = (
            self.Embedding.select()
            .where(self.Embedding.index_status.in_(("pending", "stale")), self._active_embedding_condition())
            .order_by(self.Embedding.updated_at, self.Embedding.embedding_id)
            .limit(limit)
        )
        return list(query)

    def list_retryable_embeddings(self, *, limit: int, retry_failed: bool = False) -> list[MemoryEmbeddingModel]:
        statuses = ["pending", "stale"]
        if retry_failed:
            statuses.append("failed")
        query = (
            self.Embedding.select()
            .where(self.Embedding.index_status.in_(tuple(statuses)), self._active_embedding_condition())
            .order_by(self.Embedding.updated_at, self.Embedding.embedding_id)
            .limit(limit)
        )
        return list(query)

    def list_failed_embeddings(self, *, limit: int = 5) -> list[dict[str, Any]]:
        rows = (
            self.Embedding.select()
            .where(self.Embedding.index_status == "failed", self._active_embedding_condition())
            .order_by(self.Embedding.updated_at.desc(), self.Embedding.embedding_id.desc())
            .limit(limit)
        )
        return [
            {
                "embedding_id": row.embedding_id,
                "document_id": row.document_id,
                "embedding_kind": row.embedding_kind,
                "provider_id": str(getattr(row, "provider_id", "") or ""),
                "model_name": row.model_name,
                "last_error": row.last_error,
                "updated_at": row.updated_at,
            }
            for row in rows
        ]

    def get_embedding(self, embedding_id: str) -> MemoryEmbeddingModel | None:
        return self.Embedding.get_or_none(self.Embedding.embedding_id == embedding_id)

    def get_vector_blob(self, embedding_id: str) -> bytes | None:
        vector = self.Vector.get_or_none(self.Vector.embedding_id == embedding_id)
        if vector is None:
            return None
        return bytes(vector.vector_blob)

    def _get_vector_rowid(self, embedding_id: str) -> int | None:
        db = self.Vector._meta.database
        cursor = db.execute_sql(
            "SELECT rowid FROM memory_embedding_vec WHERE embedding_id = ?",
            (embedding_id,),
        )
        row = cursor.fetchone()
        if row is None:
            return None
        return int(row[0])

    def upsert_vector_blob(self, *, embedding_id: str, vector_blob: bytes, dimension: int,
                           profile: dict[str, str | None]) -> None:
        with self.write_transaction():
            require_vector(self.database.connection(), profile, dimension)
            now = utc_now()
            instance = self.Vector.get_or_none(self.Vector.embedding_id == embedding_id)
            if instance is None:
                self.Vector.create(
                    embedding_id=embedding_id,
                    vector_blob=vector_blob,
                    dimension=dimension,
                    updated_at=now,
                )
            else:
                instance.vector_blob = vector_blob
                instance.dimension = dimension
                instance.updated_at = now
                instance.save()
            metadata = self.get_embedding(embedding_id)
            if metadata is not None:
                self._sync_vec_index_row(
                    embedding_id=embedding_id,
                    provider_id=metadata.provider_id,
                    model_name=metadata.model_name,
                    dimension=dimension,
                    vector_blob=vector_blob,
                )

    def mark_embedding_ready(self, *, embedding_id: str, norm: float) -> None:
        instance = self.get_embedding(embedding_id)
        if instance is None:
            return
        instance.index_status = "ready"
        instance.embedding_norm = str(norm)
        instance.last_error = None
        instance.updated_at = utc_now()
        instance.save()

    def mark_embedding_failed(self, *, embedding_id: str, error_text: str) -> None:
        instance = self.get_embedding(embedding_id)
        if instance is None:
            return
        instance.index_status = "failed"
        instance.last_error = error_text
        instance.updated_at = utc_now()
        instance.save()

    def list_topic_candidates(self, topics: list[str], *, limit: int) -> dict[str, float]:
        normalized = [normalize_topic(topic) for topic in topics if normalize_topic(topic)]
        if not normalized:
            return {}
        query = (
            self.Topic.select(self.Topic.document_id)
            .where(self.Topic.normalized_topic.in_(normalized))
        )
        scores: dict[str, float] = {}
        for row in query:
            scores[row.document_id] = scores.get(row.document_id, 0.0) + 1.0
        ordered = sorted(scores.items(), key=lambda item: (-item[1], item[0]))[:limit]
        return dict(ordered)

    def list_fts_term_candidates(self, terms, *, limit: int) -> dict[str, float]:
        """One bounded lexical discovery query, for document-to-document work."""
        query = " OR ".join('"' + str(term).replace('"', '""') + '"' for term in terms if term)
        return self._run_fts_queries("memories_fts", [(query, 1.0)], limit=limit) if query else {}

    def collect_lexical_candidates(self, text: str, *, limit: int) -> tuple[dict[str, float], dict[str, int]]:
        normalized = _normalize_query_text(text)
        empty_sources = {"fts_jieba": 0, "like": 0}
        if not normalized:
            return {}, empty_sources

        query_limit = max(limit * 2, 12)
        compiled_queries = _compile_fts_queries(normalized)
        fts_scores = self._run_fts_queries("memories_fts", compiled_queries, limit=query_limit)
        like_scores: dict[str, float] = {}
        if len(normalized) < 3 or not fts_scores:
            like_scores = self._run_like_candidates(normalized, limit=query_limit)

        combined: dict[str, float] = {}
        for source_scores in (fts_scores, like_scores):
            for document_id, score in source_scores.items():
                combined[document_id] = max(combined.get(document_id, 0.0), score)

        ordered = sorted(combined.items(), key=lambda item: (-item[1], item[0]))[:limit]
        return dict(ordered), {
            "fts_jieba": len(fts_scores),
            "like": len(like_scores),
        }

    def _run_fts_queries(self, table_name: str, queries: list[tuple[str, float]], *, limit: int) -> dict[str, float]:
        if not queries:
            return {}
        db = self.Fact._meta.database
        scores: dict[str, float] = {}
        for query_text, query_weight in queries:
            try:
                cursor = db.execute_sql(
                    f"""
                    SELECT document_id, -bm25({table_name}) AS score
                    FROM {table_name}
                    WHERE {table_name} MATCH ?
                    ORDER BY bm25({table_name})
                    LIMIT ?
                    """,
                    (query_text, limit),
                )
            except sqlite3.OperationalError:
                continue
            for document_id, score in cursor.fetchall():
                normalized_document_id = str(document_id)
                scores[normalized_document_id] = max(scores.get(normalized_document_id, 0.0), float(score) * float(query_weight))
        return scores

    def _run_like_candidates(self, text: str, *, limit: int) -> dict[str, float]:
        normalized = _normalize_query_text(text)
        if not normalized:
            return {}
        lowered = normalized.lower()
        db = self.Fact._meta.database
        cursor = db.execute_sql(
            """
            SELECT
                document_id,
                CASE
                    WHEN instr(lower(title), ?) > 0 THEN 3.0 ELSE 0.0
                END
                + CASE
                    WHEN instr(lower(summary), ?) > 0 THEN 2.0 ELSE 0.0
                END
                + CASE
                    WHEN instr(lower(search_text), ?) > 0 THEN 1.0 ELSE 0.0
                END AS score
            FROM memory_document_projection
            WHERE instr(lower(title), ?) > 0
               OR instr(lower(summary), ?) > 0
               OR instr(lower(search_text), ?) > 0
            ORDER BY score DESC, document_id
            LIMIT ?
            """,
            (lowered, lowered, lowered, lowered, lowered, lowered, limit),
        )
        return {str(document_id): float(score) for document_id, score in cursor.fetchall() if float(score) > 0.0}

    def list_vector_rows(self, *, provider_id: str, model_name: str, model_revision=None, text_processing_version="search_text_v1") -> list[tuple[MemoryEmbeddingModel, bytes]]:
        rows: list[tuple[MemoryEmbeddingModel, bytes]] = []
        query = (
            self.Embedding.select()
            .where(
                (self.Embedding.index_status == "ready")
                & (self.Embedding.provider_id == str(provider_id))
                & (self.Embedding.model_name == str(model_name))
                & (self.Embedding.model_revision == model_revision)
                & (self.Embedding.text_processing_version == text_processing_version)
            )
            .order_by(self.Embedding.embedding_id)
        )
        for metadata in query:
            blob = self.get_vector_blob(metadata.embedding_id)
            if blob is None:
                continue
            rows.append((metadata, blob))
        return rows

    def query_vector_candidates_sqlite_vec(
        self,
        *,
        provider_id: str,
        model_name: str,
        query_vector: list[float],
        limit: int,
        model_revision: str | None = None,
        text_processing_version: str = "search_text_v1",
    ) -> dict[str, float] | None:
        if not query_vector:
            return {}
        sqlite_vec_status = ensure_sqlite_vec_loaded(self.database)
        if not sqlite_vec_status.available:
            return None
        dimension = len(query_vector)
        table_name = self.ensure_vec_index_synced(
            provider_id=provider_id,
            model_name=model_name,
            dimension=dimension,
        )
        if not table_name:
            return {}
        db = self.Embedding._meta.database
        query_payload = json.dumps([float(value) for value in query_vector], ensure_ascii=True, separators=(",", ":"))
        try:
            # Keep KNN separate from metadata joins. SQLite can otherwise
            # evaluate the virtual nearest-neighbor scan once per metadata row.
            matches = db.execute_sql(
                f"SELECT rowid,distance FROM {table_name} WHERE embedding MATCH ? ORDER BY distance LIMIT ?",
                (query_payload, limit),
            ).fetchall()
            if not matches:
                return {}
            distances = {int(rowid): float(distance) for rowid, distance in matches}
            cursor = db.execute_sql(
                f"""SELECT me.document_id,mev.rowid
                    FROM memory_embedding_vec mev JOIN memory_embeddings me ON me.embedding_id=mev.embedding_id
                    WHERE mev.rowid IN ({','.join('?' for _ in distances)})
                    AND me.index_status='ready' AND me.provider_id=? AND me.model_name=?
                    AND me.model_revision IS ? AND me.text_processing_version=?""",
                (*distances, str(provider_id), str(model_name), model_revision, text_processing_version),
            )
            resolved = [(document_id, distances[rowid]) for document_id, rowid in cursor.fetchall()]
        except sqlite3.OperationalError:
            return None
        scores: dict[str, float] = {}
        for document_id, distance in sorted(resolved, key=lambda item: (item[1], item[0])):
            normalized_document_id = str(document_id)
            distance_value = float(distance)
            score = 1.0 / (1.0 + max(distance_value, 0.0))
            scores[normalized_document_id] = max(scores.get(normalized_document_id, 0.0), score)
        return scores

    def ensure_vec_index_synced(self, *, provider_id: str, model_name: str, dimension: int) -> str | None:
        if dimension <= 0:
            return None
        sqlite_vec_status = ensure_sqlite_vec_loaded(self.database)
        if not sqlite_vec_status.available:
            return None
        table_name = self._vec_index_table_name(provider_id=provider_id, model_name=model_name, dimension=dimension)
        if self.read_only or self.frozen:
            exists = self.database.execute_sql("SELECT 1 FROM sqlite_master WHERE name=?", (table_name,)).fetchone()
            return table_name if exists else None
        with self.write_lock:
            if self.frozen:
                exists = self.database.execute_sql("SELECT 1 FROM sqlite_master WHERE name=?", (table_name,)).fetchone()
                return table_name if exists else None
            with self.write_transaction():
                self._ensure_vec_index_table(table_name=table_name, dimension=dimension)
                ready_count = self._count_ready_vector_group(
                    provider_id=provider_id,
                    model_name=model_name,
                    dimension=dimension,
                )
                if ready_count <= 0:
                    return table_name
                index_count = self._count_vec_index_rows(table_name)
                if index_count != ready_count:
                    self.rebuild_vec_index_group(
                        provider_id=provider_id,
                        model_name=model_name,
                        dimension=dimension,
                        table_name=table_name,
                    )
                return table_name

    def rebuild_vec_index_group(
        self,
        *,
        provider_id: str,
        model_name: str,
        dimension: int,
        table_name: str | None = None,
    ) -> str | None:
        sqlite_vec_status = ensure_sqlite_vec_loaded(self.database)
        if not sqlite_vec_status.available:
            return None
        resolved_table_name = table_name or self._vec_index_table_name(
            provider_id=provider_id,
            model_name=model_name,
            dimension=dimension,
        )
        self._ensure_vec_index_table(table_name=resolved_table_name, dimension=dimension)
        db = self.Vector._meta.database
        db.execute_sql(f"DELETE FROM {resolved_table_name}")
        for rowid, vector_blob in self._list_ready_vector_group_rows(
            provider_id=provider_id,
            model_name=model_name,
            dimension=dimension,
        ):
            db.execute_sql(
                f"INSERT INTO {resolved_table_name}(rowid, embedding) VALUES (?, ?)",
                (rowid, bytes(vector_blob).decode("utf-8")),
            )
        return resolved_table_name

    def _sync_vec_index_row(
        self,
        *,
        embedding_id: str,
        provider_id: str,
        model_name: str,
        dimension: int,
        vector_blob: bytes,
    ) -> None:
        sqlite_vec_status = ensure_sqlite_vec_loaded(self.database)
        if not sqlite_vec_status.available:
            existing = self.database.execute_sql("SELECT 1 FROM sqlite_master WHERE type='table' "
                "AND name GLOB 'memory_vec_idx_*' AND sql LIKE '%USING vec0%' LIMIT 1").fetchone()
            if existing:
                raise RuntimeError(f"Cannot maintain existing memory vector indexes: {sqlite_vec_status.detail}")
            return
        if dimension <= 0:
            return
        rowid = self._get_vector_rowid(embedding_id)
        if rowid is None:
            return
        table_name = self._vec_index_table_name(provider_id=provider_id, model_name=model_name, dimension=dimension)
        self._ensure_vec_index_table(table_name=table_name, dimension=dimension)
        db = self.Vector._meta.database
        db.execute_sql(f"DELETE FROM {table_name} WHERE rowid = ?", (rowid,))
        db.execute_sql(
            f"INSERT INTO {table_name}(rowid, embedding) VALUES (?, ?)",
            (rowid, bytes(vector_blob).decode("utf-8")),
        )

    def _ensure_vec_index_table(self, *, table_name: str, dimension: int) -> None:
        db = self.Vector._meta.database
        db.execute_sql(
            f"CREATE VIRTUAL TABLE IF NOT EXISTS {table_name} USING vec0(embedding float[{int(dimension)}])"
        )

    def _vec_index_table_name(self, *, provider_id: str, model_name: str, dimension: int) -> str:
        suffix = hashlib.sha1(
            f"{provider_id}\x1f{model_name}\x1f{dimension}".encode("utf-8"),
        ).hexdigest()[:16]
        return f"memory_vec_idx_{int(dimension)}_{suffix}"

    def _count_ready_vector_group(self, *, provider_id: str, model_name: str, dimension: int) -> int:
        db = self.Embedding._meta.database
        cursor = db.execute_sql(
            """
            SELECT COUNT(*)
            FROM memory_embeddings me
            JOIN memory_embedding_vec mev ON mev.embedding_id = me.embedding_id
            WHERE me.index_status = 'ready'
              AND me.provider_id = ?
              AND me.model_name = ?
              AND mev.dimension = ?
            """,
            (str(provider_id), str(model_name), int(dimension)),
        )
        row = cursor.fetchone()
        return int(row[0]) if row else 0

    def _count_vec_index_rows(self, table_name: str) -> int:
        db = self.Vector._meta.database
        try:
            cursor = db.execute_sql(f"SELECT COUNT(*) FROM {table_name}")
        except sqlite3.OperationalError:
            return 0
        row = cursor.fetchone()
        return int(row[0]) if row else 0

    def _list_ready_vector_group_rows(
        self,
        *,
        provider_id: str,
        model_name: str,
        dimension: int,
    ) -> list[tuple[int, bytes]]:
        db = self.Embedding._meta.database
        cursor = db.execute_sql(
            """
            SELECT mev.rowid, mev.vector_blob
            FROM memory_embeddings me
            JOIN memory_embedding_vec mev ON mev.embedding_id = me.embedding_id
            WHERE me.index_status = 'ready'
              AND me.provider_id = ?
              AND me.model_name = ?
              AND mev.dimension = ?
            ORDER BY me.embedding_id
            """,
            (str(provider_id), str(model_name), int(dimension)),
        )
        rows: list[tuple[int, bytes]] = []
        for rowid, vector_blob in cursor.fetchall():
            if vector_blob is None:
                continue
            rows.append((int(rowid), bytes(vector_blob)))
        return rows

    def bump_usage(self, document_ids: list[str]) -> None:
        if not self.writable:
            return
        with self.write_lock:
            if self.read_only or self.frozen:
                return
            with self.write_transaction():
                now = utc_now()
                for document_id in document_ids:
                    kind, _, raw_id = document_id.partition(":")
                    if kind == "fact":
                        fact = self.get_fact(raw_id)
                        if fact is None:
                            continue
                        fact.use_count += 1
                        fact.last_used_at = now
                        fact.save()
                    elif kind == "case":
                        case = self.get_case(raw_id)
                        if case is None:
                            continue
                        case.use_count += 1
                        case.last_used_at = now
                        case.save()

    def inventory(self) -> dict[str, Any]:
        ready_embeddings = self.Embedding.select().where(self.Embedding.index_status == "ready", self._active_embedding_condition()).count()
        pending_embeddings = self.Embedding.select().where(self.Embedding.index_status == "pending", self._active_embedding_condition()).count()
        stale_embeddings = self.Embedding.select().where(self.Embedding.index_status == "stale", self._active_embedding_condition()).count()
        failed_embeddings = self.Embedding.select().where(self.Embedding.index_status == "failed", self._active_embedding_condition()).count()
        return {
            "fact_count": self.Fact.select().where(self.Fact.lifecycle == "active").count(),
            "case_count": self.Case.select().where(self.Case.lifecycle == "active").count(),
            "topic_count": self.Topic.select().count(),
            "embedding_count": self.Embedding.select().count(),
            "ready_embeddings": ready_embeddings,
            "pending_embeddings": pending_embeddings,
            "stale_embeddings": stale_embeddings,
            "failed_embeddings": failed_embeddings,
            "retryable_embeddings": pending_embeddings + stale_embeddings + failed_embeddings,
            "recent_embedding_errors": self.list_failed_embeddings(limit=5),
        }


def normalize_topic(topic: str) -> str:
    return " ".join(str(topic or "").strip().lower().split())


def _normalize_query_text(text: str) -> str:
    return normalize_search_text(text)


def _compile_fts_queries(text: str) -> list[tuple[str, float]]:
    return compile_jieba_fts_queries(text)


def serialize_vector(vector: list[float]) -> bytes:
    return bytes(json.dumps([float(value) for value in vector]).encode("utf-8"))


def deserialize_vector(blob: bytes) -> list[float]:
    return [float(value) for value in json.loads(blob.decode("utf-8"))]


def cosine_similarity(left: list[float], right: list[float]) -> float:
    if not left or not right or len(left) != len(right):
        return 0.0
    numerator = sum(a * b for a, b in zip(left, right))
    left_norm = math.sqrt(sum(value * value for value in left))
    right_norm = math.sqrt(sum(value * value for value in right))
    if left_norm <= 0 or right_norm <= 0:
        return 0.0
    return numerator / (left_norm * right_norm)


def parse_iso_timestamp(value: str | None) -> datetime | None:
    if not value:
        return None
    try:
        return datetime.fromisoformat(value)
    except ValueError:
        return None
