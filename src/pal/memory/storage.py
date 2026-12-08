"""Generation-owned SQLite storage and the atomic publication catalog.

The catalog is the only authority for current and workflow pins. Candidate
databases are durable before their paths can be published here.
"""
from __future__ import annotations

import json
import os
import shutil
import sqlite3
import fcntl
from functools import wraps
from contextlib import ExitStack, closing, contextmanager
from importlib.resources import files
from collections.abc import Iterator
from datetime import datetime, timedelta, timezone
from pathlib import Path
from uuid import uuid4
from typing import BinaryIO

from pal.foundation import utc_now
from pal.foundation.sqlite_database import OwnedSqliteDatabase
from pal.memory.repository import MemoryDurableRepository
from pal.memory.embedding_space import read_space, verify_space
from pal.memory.native_catalogue import CatalogueQuery, NativeMemoryCatalogueInitialization
from pal.memory.native_generation import NativeMemoryGeneration


CATALOG_SCHEMA = (
    files("pal.memory").joinpath("catalogue_schema.sql").read_text(encoding="utf-8")
    + files("pal.memory").joinpath("catalogue_binding_backfill.sql").read_text(encoding="utf-8")
)


def serialized_initialization(method):
    @wraps(method)
    def invoke(self, *args, **kwargs):
        self.root.mkdir(parents=True, exist_ok=True)
        with (self.root / "initialize.lock").open("a+b") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            return method(self, *args, **kwargs)
    return invoke


class MemoryStorage:
    def __init__(self, runtime_root: Path, *, read_only=False,
                 catalogue_initializer: NativeMemoryCatalogueInitialization | None = None,
                 generation_owner: NativeMemoryGeneration | None = None):
        self.root = Path(runtime_root) / "memory"
        self.catalog_path = self.root / "archive.sqlite3"
        self.read_only = read_only
        self.catalogue_initializer = catalogue_initializer
        self.generation_owner = generation_owner
        self.deletion_source: MemoryStorage | None = None

    def initialize(self) -> str | None:
        if self.catalogue_initializer is not None:
            if self.read_only:
                raise PermissionError("memory catalog is read-only")
            return self.catalogue_initializer.initialize(self.root.parent).head
        self.root.mkdir(parents=True, exist_ok=True)
        with self.connection() as connection:
            connection.execute("PRAGMA journal_mode=WAL")
            connection.executescript(CATALOG_SCHEMA)
            row = connection.execute("SELECT generation_id FROM memory_head WHERE singleton=1").fetchone()
            return str(row[0]) if row else None

    @contextmanager
    def connection(self, *, write: bool = False) -> Iterator[sqlite3.Connection]:
        if write and self.read_only:
            raise PermissionError("memory catalog is read-only")
        connection = sqlite3.connect(f"file:{self.catalog_path}?mode=ro" if self.read_only else self.catalog_path,
                                     uri=self.read_only, timeout=30)
        connection.row_factory = sqlite3.Row
        connection.execute("PRAGMA foreign_keys=ON")
        try:
            if write:
                connection.execute("BEGIN IMMEDIATE")
            yield connection
            connection.commit()
        except BaseException:
            connection.rollback()
            raise
        finally:
            connection.close()

    def current(self) -> str:
        if self.catalogue_initializer is not None:
            return self.catalogue_initializer.committed_binding(self.root.parent)[0]
        with self.connection() as connection:
            row = connection.execute("SELECT generation_id FROM memory_head WHERE singleton=1").fetchone()
            if row is None:
                raise RuntimeError("memory storage has not been initialized or migrated")
            return str(row[0])

    def is_frozen(self, generation_id: str) -> bool:
        if self.catalogue_initializer is not None:
            return self.catalogue_initializer.query(self.root.parent, CatalogueQuery.FROZEN, generation_id).flag
        with self.connection() as connection:
            row = connection.execute("SELECT value FROM memory_settings WHERE key='frozen_generation'").fetchone()
        return bool(row and row[0] == generation_id)

    def is_retired(self, generation_id: str) -> bool:
        if self.catalogue_initializer is not None:
            return self.catalogue_initializer.query(self.root.parent, CatalogueQuery.RETIRED, generation_id).flag
        with self.connection() as connection:
            row = connection.execute("SELECT retired_at FROM generations WHERE generation_id=?", (generation_id,)).fetchone()
        return bool(row and row[0])

    def is_published(self, generation_id: str) -> bool:
        if self.catalogue_initializer is not None:
            return self.catalogue_initializer.query(self.root.parent, CatalogueQuery.PUBLISHED, generation_id).flag
        with self.connection() as connection:
            row = connection.execute("SELECT published_at FROM generations WHERE generation_id=?", (generation_id,)).fetchone()
        return bool(row and row[0])

    def committed_binding(self) -> tuple[str, str]:
        """One catalog snapshot, never a provider from a different head."""
        if self.catalogue_initializer is not None:
            return self.catalogue_initializer.committed_binding(self.root.parent)
        with self.connection() as connection:
            row = connection.execute(
                "SELECT h.generation_id,COALESCE(b.provider_id,'sqlite_vec_l3') "
                "FROM memory_head h LEFT JOIN generation_bindings b ON b.generation_id=h.generation_id "
                "WHERE h.singleton=1"
            ).fetchone()
        if row is None:
            raise RuntimeError("memory storage has not been initialized or migrated")
        return str(row[0]), str(row[1])

    def active_provider_id(self) -> str:
        return self.committed_binding()[1]

    def provider_for_generation(self, generation_id: str) -> str:
        if self.catalogue_initializer is not None:
            receipt = self.catalogue_initializer.query(self.root.parent, CatalogueQuery.PROVIDER, generation_id)
            return receipt.provider if receipt.present else "sqlite_vec_l3"
        with self.connection() as connection:
            row = connection.execute("SELECT provider_id FROM generation_bindings WHERE generation_id=?", (generation_id,)).fetchone()
        return str(row[0]) if row else "sqlite_vec_l3"

    def generation_profile(self, generation_id: str) -> dict[str, str | None]:
        if self.catalogue_initializer is not None:
            return self.catalogue_initializer.query(self.root.parent, CatalogueQuery.PROFILE, generation_id).profile
        with self.connection() as connection:
            row = connection.execute("SELECT profile_json FROM generation_bindings WHERE generation_id=?", (generation_id,)).fetchone()
        return json.loads(row[0]) if row else {}

    def claim_generation_profile(self, generation_id: str, provider_id: str,
                                 profile: dict[str, str | None]) -> dict[str, str | None] | None:
        """Record a proven local space once; private candidates stay unpublished."""
        if self.catalogue_initializer is not None:
            if self.read_only:
                raise PermissionError("memory catalog is read-only")
            receipt = self.catalogue_initializer.claim_profile(self.root.parent, generation_id, provider_id, profile)
            return receipt.profile if receipt.present else None
        with self.connection(write=True) as connection:
            row = connection.execute("SELECT provider_id,profile_json FROM generation_bindings WHERE generation_id=?", (generation_id,)).fetchone()
            if row is None:
                return None
            if row[0] != provider_id:
                return json.loads(row[1])
            if row[1] == "{}":
                connection.execute("UPDATE generation_bindings SET profile_json=? WHERE generation_id=?",
                                   (json.dumps(profile, sort_keys=True), generation_id))
                return dict(profile)
            return json.loads(row[1])

    @staticmethod
    def inherit_binding(connection, source_generation: str, generation_id: str) -> None:
        row = connection.execute("SELECT provider_id,profile_json FROM generation_bindings WHERE generation_id=?", (source_generation,)).fetchone()
        connection.execute("INSERT INTO generation_bindings VALUES (?,?,?)", (
            generation_id, row[0] if row else "sqlite_vec_l3", row[1] if row else "{}"))

    def indexing_pending(self, generation_id: str) -> bool:
        if self.catalogue_initializer is not None:
            return self.catalogue_initializer.query(self.root.parent, CatalogueQuery.INDEXING, generation_id).flag
        with self.connection() as connection:
            if not connection.execute("SELECT 1 FROM sqlite_master WHERE name='memory_swap_jobs'").fetchone():
                return False
            return connection.execute("SELECT 1 FROM memory_swap_jobs WHERE candidate_generation=? AND phase IN ('committed','indexing') AND NOT COALESCE(json_extract(state_json,'$.indexes_ready'),0)",
                                      (generation_id,)).fetchone() is not None

    def set_frozen(self, generation_id, frozen):
        with self.connection(write=True) as connection:
            if frozen:
                connection.execute("INSERT OR REPLACE INTO memory_settings VALUES ('frozen_generation',?)", (generation_id,))
            else:
                connection.execute("DELETE FROM memory_settings WHERE key='frozen_generation' AND value=?", (generation_id,))

    def writer_lock(self, generation_id: str) -> BinaryIO:
        handle = (self.path(generation_id).parent / "writer.lock").open("a+b")
        fcntl.flock(handle, fcntl.LOCK_EX)
        return handle

    def recover_abandoned_fence(self):
        if self.catalogue_initializer is not None:
            self.catalogue_initializer.recovery.recover(self.root.parent)
            return
        with self.connection() as connection:
            row = connection.execute("SELECT value FROM memory_settings WHERE key='frozen_generation'").fetchone()
        generation = str(row[0]) if row else self.current()
        with (self.path(generation).parent / "writer.lock").open("a+b") as handle:
            try:
                fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError as exc:
                raise RuntimeError("memory maintenance is still owned by a running process") from exc
            if not self.is_retired(generation):
                with closing(sqlite3.connect(self.path(generation))) as database, database:
                    if database.execute("SELECT 1 FROM sqlite_master WHERE name='memory_generation_guard'").fetchone():
                        database.execute("UPDATE memory_generation_guard SET writable=1 WHERE singleton=1")
            self.set_frozen(generation, False)

    def path(self, generation_id: str) -> Path:
        if not generation_id or any(char not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-" for char in generation_id):
            raise ValueError("invalid memory generation id")
        return self.root / "generations" / generation_id / "memory.sqlite3"

    def open(self, generation_id: str | None = None, *, read_only=False) -> MemoryDurableRepository:
        generation_id = generation_id or self.current()
        path = self.path(generation_id)
        if read_only and not path.is_file():
            raise FileNotFoundError(path)
        if not read_only:
            path.parent.mkdir(parents=True, exist_ok=True)
        db = OwnedSqliteDatabase(
            f"file:{path}?mode=ro" if read_only else str(path),
            uri=read_only,
            pragmas={"foreign_keys": 1, "query_only": 1} if read_only else {"foreign_keys": 1, "journal_mode": "wal"},
        )
        repo = MemoryDurableRepository(db, read_only=read_only)
        repo.generation_id = generation_id
        repo.catalog = self
        try:
            repo.connection_lease = (path.parent / "readers.lock").open("rb" if read_only else "a+b")
            fcntl.flock(repo.connection_lease, fcntl.LOCK_SH)
            if not read_only:
                if self.is_frozen(generation_id) or self.is_retired(generation_id):
                    raise PermissionError("cannot reopen a frozen or retired generation for writing")
                repo.ensure_schema()
        except BaseException:
            repo.close()
            raise
        return repo

    @serialized_initialization
    def create_initial(self) -> str:
        head = self.initialize()
        if head is not None:
            return head
        generation = "initial"
        repo = self.open(generation)
        if self.generation_owner is not None:
            repo.close()
            return self.generation_owner.publish_initial(self.root.parent, generation)
        try:
            self.seal(repo)
        finally:
            repo.close()
        with self.connection(write=True) as connection:
            connection.execute("INSERT OR IGNORE INTO generations VALUES (?,?,?,NULL,0)", (generation, utc_now(), utc_now()))
            connection.execute("INSERT OR IGNORE INTO memory_head VALUES (1,?)", (generation,))
            connection.execute("INSERT OR IGNORE INTO generation_bindings VALUES (?, 'sqlite_vec_l3', '{}')", (generation,))
        return self.current()

    @serialized_initialization
    def migrate(self, legacy_path: Path) -> str:
        """Offline, restartable migration; the legacy database is never rebound."""
        head = self.initialize()
        if head is not None:
            return head
        generation = "migrated"
        destination = self.open(generation)
        if self.generation_owner is not None:
            destination.close()
            self.generation_owner.import_legacy(self.root.parent, legacy_path)
            with closing(self.open(generation)) as destination:
                destination.rebuild_fts_indexes()
            return self.generation_owner.publish_initial(self.root.parent, generation, legacy_path)
        source = sqlite3.connect(f"file:{Path(legacy_path)}?mode=ro", uri=True)
        try:
            with destination.database.atomic():
                source_space = read_space(source)
                models = (destination.Fact, destination.Case, destination.Topic)
                if source_space is not None:
                    models += (destination.Embedding, destination.Vector)
                else:
                    # Unknown vector provenance cannot be imported as the new
                    # runtime's space. Canonical content remains authoritative.
                    destination.Vector.delete().execute()
                    destination.Embedding.delete().execute()
                    destination.database.execute_sql("DELETE FROM memory_embedding_space")
                for model in models:
                    table = model._meta.table_name
                    exists = source.execute("SELECT 1 FROM sqlite_master WHERE name=?", (table,)).fetchone()
                    if not exists:
                        continue
                    old_columns = [row[1] for row in source.execute(f'PRAGMA table_info("{table}")')]
                    columns = [name for name in old_columns if name in model._meta.columns]
                    quoted = ",".join(f'"{name}"' for name in columns)
                    rows = source.execute(f'SELECT {quoted} FROM "{table}"').fetchall()
                    # Peewee defaults are applied by model.create, not by raw
                    # INSERT. Supply newly introduced columns during migration.
                    missing = [(name, field.default) for name, field in model._meta.columns.items()
                               if name not in columns and field.default is not None]
                    if missing:
                        columns.extend(name for name, _ in missing)
                        rows = [(*row, *(default() if callable(default) else default for _, default in missing)) for row in rows]
                        quoted = ",".join(f'"{name}"' for name in columns)
                    destination.database.execute_sql(f'DELETE FROM "{table}"')
                    if rows:
                        destination.database.connection().executemany(
                            f'INSERT INTO "{table}" ({quoted}) VALUES ({",".join("?" for _ in columns)})', rows,
                        )
                    count = destination.database.execute_sql(f'SELECT count(*) FROM "{table}"').fetchone()[0]
                    if count != len(rows):
                        raise RuntimeError(f"memory migration count mismatch: {table}")
                    copied = destination.database.execute_sql(f'SELECT {quoted} FROM "{table}"').fetchall()
                    if sorted(map(repr, copied)) != sorted(map(repr, rows)):
                        raise RuntimeError(f"memory migration content mismatch: {table}")
                for table in ("memory_mutations", "memory_revisions", "memory_batch_receipts"):
                    if source.execute("SELECT 1 FROM sqlite_master WHERE name=?", (table,)).fetchone():
                        rows = source.execute(f'SELECT * FROM "{table}"').fetchall()
                        destination.database.execute_sql(f'DELETE FROM "{table}"')
                        if rows:
                            destination.database.connection().executemany(
                                f'INSERT INTO "{table}" VALUES ({",".join("?" for _ in rows[0])})', rows)
                if source_space is not None:
                    destination.database.execute_sql("INSERT OR REPLACE INTO memory_embedding_space VALUES (1,?,?)",
                        (json.dumps(source_space.profile, sort_keys=True), source_space.dimension))
                    if source.execute("SELECT 1 FROM sqlite_master WHERE name='memory_embedding_configuration'").fetchone():
                        for row in source.execute("SELECT * FROM memory_embedding_configuration"):
                            destination.database.execute_sql("INSERT OR REPLACE INTO memory_embedding_configuration VALUES (?,?)", row)
            destination.rebuild_fts_indexes()
            self.seal(destination)
        finally:
            source.close()
            destination.close()
        with self.connection(write=True) as connection:
            connection.execute("INSERT OR IGNORE INTO generations VALUES (?,?,?,NULL,0)", (generation, utc_now(), utc_now()))
            connection.execute("INSERT INTO memory_head VALUES (1,?)", (generation,))
            connection.execute("INSERT OR IGNORE INTO generation_bindings VALUES (?, 'sqlite_vec_l3', '{}')", (generation,))
            connection.execute("INSERT OR REPLACE INTO memory_settings VALUES ('migration_source',?)", (str(legacy_path),))
        return generation

    def native_repository_identity(self, repo: MemoryDurableRepository, expected: str | None = None) -> str:
        if (repo.catalog is None or repo.catalog.catalog_path.resolve() != self.catalog_path.resolve()
                or not repo.generation_id or (expected is not None and repo.generation_id != expected)
                or repo.database.in_transaction()):
            raise RuntimeError("Native generation operation requires the exact committed repository identity")
        return repo.generation_id

    def snapshot(self, source: MemoryDurableRepository, destination: Path) -> None:
        if self.catalogue_initializer is not None:
            identity = self.native_repository_identity(source)
            generation = destination.parent.name
            if destination == self.path(generation):
                self.catalogue_initializer.data_owner.snapshot(self.root.parent, identity, generation)
            elif destination.name == "source.sqlite3":
                # Dreaming's same-run recapture and offline dry-run export
                # use a private database, not a registered generation.
                destination.parent.mkdir(parents=True, exist_ok=True)
                self.catalogue_initializer.data_owner.workspace_snapshot(self.root.parent, identity, destination)
            else:
                raise RuntimeError("Native snapshot requires a generation or private source.sqlite3 destination")
            return
        destination.parent.mkdir(parents=True, exist_ok=True)
        # A backup yields one consistent committed view, including WAL data.
        with source.write_lock:
            target = sqlite3.connect(destination)
            try:
                source.database.connection().backup(target)
            finally:
                target.close()

    def candidate(self, source: MemoryDurableRepository) -> MemoryDurableRepository:
        generation = f"gen_{uuid4().hex}"
        if self.catalogue_initializer is not None:
            if self.read_only:
                raise PermissionError("memory catalog is read-only")
            identity = self.native_repository_identity(source)
            self.catalogue_initializer.data_owner.snapshot(self.root.parent, identity, generation, reserve=True)
            return self.open(generation)
        # Reserve ownership before writing files so interrupted construction
        # remains visible to retention/collection instead of orphaning a copy.
        with self.connection(write=True) as connection:
            connection.execute("INSERT INTO generations VALUES (?,?,NULL,NULL,0)", (generation, utc_now()))
        self.snapshot(source, self.path(generation))
        with closing(sqlite3.connect(self.path(generation))) as database, database:
            database.execute("UPDATE memory_generation_guard SET writable=1 WHERE singleton=1")
        repo = self.open(generation)
        return repo

    @staticmethod
    def seal(repo: MemoryDurableRepository) -> None:
        if repo.catalog is not None and repo.catalog.catalogue_initializer is not None:
            catalog = repo.catalog
            identity = catalog.native_repository_identity(repo)
            if repo.owns_write_fence:
                raise RuntimeError("cannot seal an owned write fence")
            # A fresh native connection holds exclusive candidate reader
            # and writer leases through the verification/durability receipt.
            repo.close()
            catalog.catalogue_initializer.lifecycle.seal(catalog.root.parent, identity)
            return
        if repo.catalog is not None:
            with repo.catalog.connection() as connection:
                head = connection.execute("SELECT generation_id FROM memory_head WHERE singleton=1").fetchone()
            if head is None or head[0] != repo.generation_id:
                repo.database.execute_sql("DELETE FROM memory_change_log")
        path = Path(repo.database.database)
        # Validate committed bytes with a fresh reader. A worker connection's
        # FTS5 cache can retain counts from before another connection's writes.
        with closing(sqlite3.connect(path, timeout=30)) as checker:
            verify_space(checker)
            integrity = [row[0] for row in checker.execute("PRAGMA integrity_check").fetchall()]
        if integrity != ["ok"]:
            raise RuntimeError(f"memory database integrity check failed: {'; '.join(integrity)}")
        checkpoint = repo.database.execute_sql("PRAGMA wal_checkpoint(TRUNCATE)").fetchone()
        if checkpoint is None or checkpoint[0] != 0 or checkpoint[1] != checkpoint[2]:
            raise RuntimeError("memory database checkpoint did not complete")
        repo.close()
        with path.open("rb") as handle:
            os.fsync(handle.fileno())
        for directory in (path.parent, path.parent.parent):
            descriptor = os.open(directory, os.O_RDONLY)
            try:
                os.fsync(descriptor)
            finally:
                os.close(descriptor)

    def pin(self, workflow_id: str, *, managed: bool = False) -> str:
        if not workflow_id:
            raise ValueError("workflow identity is required for a generation pin")
        if self.catalogue_initializer is not None:
            if self.read_only:
                raise PermissionError("memory catalog is read-only")
            return self.catalogue_initializer.retention.pin(self.root.parent, workflow_id, managed=managed)
        with self.connection(write=True) as connection:
            if managed:
                connection.execute("INSERT OR IGNORE INTO workflow_memory_owners VALUES (?)", (workflow_id,))
            existing = connection.execute("SELECT generation_id,released FROM workflow_pins WHERE workflow_id=?", (workflow_id,)).fetchone()
            if existing:
                if existing[1]:
                    raise RuntimeError("released workflow cannot reacquire its memory generation")
                return str(existing[0])
            generation = connection.execute("SELECT generation_id FROM memory_head WHERE singleton=1").fetchone()[0]
            connection.execute("INSERT INTO workflow_pins VALUES (?,?,0,?)", (workflow_id, generation, utc_now()))
            return str(generation)

    def release(self, workflow_id: str) -> None:
        """Caller must have permanently retired the workflow and its readers."""
        if self.catalogue_initializer is not None:
            if self.read_only:
                raise PermissionError("memory catalog is read-only")
            self.catalogue_initializer.retention.release(self.root.parent, workflow_id)
            return
        with self.connection(write=True) as connection:
            connection.execute("UPDATE workflow_pins SET released=1 WHERE workflow_id=?", (workflow_id,))

    def pinned(self, workflow_id: str) -> str:
        if self.catalogue_initializer is not None:
            return self.catalogue_initializer.retention.pinned(self.root.parent, workflow_id)
        with self.connection() as connection:
            row = connection.execute("SELECT generation_id FROM workflow_pins WHERE workflow_id=? AND released=0", (workflow_id,)).fetchone()
        if row is None:
            raise RuntimeError("logical workflow has no live memory generation pin")
        return str(row[0])

    @contextmanager
    def worker_read_lease(self, workflow_id: str):
        """Keep WAL sidecars available to a recursively read-only worker.

        Host-only, query-only handles materialize and retain the catalog and
        pinned generation sidecars. No read transaction is held: worker reads
        must still observe live catalog changes. The generation reader lock
        outlives its SQLite handle so collection cannot race handle cleanup.
        """
        if self.read_only:
            raise PermissionError("worker memory read leases require host storage")
        if self.catalogue_initializer is not None:
            token = self.catalogue_initializer.retention.lease(self.root.parent, workflow_id)
            try:
                yield
            finally:
                token.release()
            return
        with ExitStack() as resources:
            def retain(path):
                connection = resources.enter_context(closing(sqlite3.connect(
                    path.resolve().as_uri() + "?mode=rw", uri=True, timeout=30,
                )))
                with closing(connection.execute("PRAGMA query_only=ON")):
                    pass
                return connection

            catalog = retain(self.catalog_path)
            with closing(catalog.execute(
                "SELECT generation_id FROM workflow_pins WHERE workflow_id=? AND released=0",
                (workflow_id,),
            )) as cursor:
                row = cursor.fetchone()
            if row is None:
                raise RuntimeError("logical workflow has no live memory generation pin")
            path = self.path(str(row[0]))
            reader = resources.enter_context((path.parent / "readers.lock").open("rb"))
            fcntl.flock(reader, fcntl.LOCK_SH)
            generation = retain(path)
            with closing(generation.execute("SELECT 1 FROM sqlite_schema LIMIT 1")) as cursor:
                cursor.fetchall()
            yield

    def deleted_refs(self) -> set[str]:
        if self.catalogue_initializer is not None:
            refs = self.catalogue_initializer.archive.deleted_refs(self.root.parent)
        else:
            with self.connection() as connection:
                refs = {str(row[0]) for row in connection.execute("SELECT document_id FROM deleted_memories")}
        if self.deletion_source is not None:
            refs.update(self.deletion_source.deleted_refs())
        return refs

    def inherit_deletions(self, source) -> None:
        if self.catalogue_initializer is not None:
            if self.read_only:
                raise PermissionError("memory catalog is read-only")
            self.catalogue_initializer.archive.inherit(self.root.parent, source.deleted_refs())
            return
        with self.connection(write=True) as connection:
            for ref in source.deleted_refs():
                connection.execute("INSERT OR IGNORE INTO deleted_memories VALUES (?,?)", (ref, utc_now()))

    def is_deleted(self, ref: str) -> bool:
        if self.catalogue_initializer is not None:
            deleted = self.catalogue_initializer.archive.is_deleted(self.root.parent, ref)
        else:
            with self.connection() as connection:
                deleted = connection.execute("SELECT 1 FROM deleted_memories WHERE document_id=?", (ref,)).fetchone() is not None
        return deleted or bool(self.deletion_source is not None and self.deletion_source.is_deleted(ref))

    @staticmethod
    def _archive_rows(connection, rows) -> None:
        from pal.shared.text_search import jieba_fts_text
        for row in rows:
            if connection.execute("SELECT 1 FROM deleted_memories WHERE document_id=?", (row[0],)).fetchone():
                continue
            inserted = connection.execute("INSERT OR IGNORE INTO archive_records VALUES (?,?,?,?,?,?)", (*tuple(row[:5]), utc_now())).rowcount
            if inserted:
                doc = json.loads(row[2])
                text = "\n".join(str(doc.get(key) or "") for key in ("title", "summary", "search_text", "rendered"))
                connection.execute("INSERT INTO archive_fts VALUES (?,?)", (row[0], jieba_fts_text(text)))

    def flush_revisions(self, repo: MemoryDurableRepository) -> None:
        """Project revision history without changing the source generation.

        Dreaming keeps its source write-fenced until maintenance finishes. The
        catalog's document identity makes archive and FTS insertion idempotent;
        a source ``archived=0`` is only a historical hint, not proof that its
        catalog projection is absent. Publication follows the same rule.
        """
        if self.catalogue_initializer is not None:
            if self.read_only:
                raise PermissionError("memory catalog is read-only")
            self.catalogue_initializer.archive.flush(self.root.parent, self.native_repository_identity(repo))
            return
        rows = repo.database.execute_sql("SELECT document_id,revision,document_json,successors_json,reason FROM memory_revisions WHERE archived=0").fetchall()
        with self.connection(write=True) as connection:
            self._archive_rows(connection, rows)

    def publish_reindexed(self, repo: MemoryDurableRepository, *, source_generation: str, profile: dict[str, str | None]) -> None:
        """Publish a verified embedding-only candidate under the offline CLI lease.

        Content and reference checks belong to embedding_migration before this
        call; the durable catalog compare-and-swap preserves existing pins.
        """
        generation = repo.generation_id
        if generation == source_generation:
            raise ValueError("Embedding publication requires a distinct candidate")
        if self.catalogue_initializer is not None:
            if self.read_only or repo.read_only:
                raise PermissionError("memory generation is read-only")
            identity = self.native_repository_identity(repo)
            if repo.owns_write_fence:
                raise RuntimeError("cannot publish an owned write fence")
            repo.close()
            self.catalogue_initializer.reindex.publish(self.root.parent, source_generation, identity, profile)
            return
        space = read_space(repo.database.connection())
        if space is None or space.profile != profile:
            raise RuntimeError("Embedding publication profile differs from the candidate database")
        self.seal(repo)
        with self.connection(write=True) as connection:
            head = connection.execute("SELECT generation_id FROM memory_head WHERE singleton=1").fetchone()[0]
            if head != source_generation:
                raise RuntimeError("Memory publication source changed")
            candidate = connection.execute("SELECT published_at FROM generations WHERE generation_id=?", (generation,)).fetchone()
            if candidate is None or candidate[0] is not None:
                raise RuntimeError("Embedding candidate is absent or already published")
            now = utc_now()
            connection.execute("UPDATE generations SET published_at=? WHERE generation_id=?", (now, generation))
            connection.execute("UPDATE generations SET retired_at=? WHERE generation_id=?", (now, source_generation))
            connection.execute("UPDATE memory_head SET generation_id=? WHERE singleton=1", (generation,))
            self.inherit_binding(connection, source_generation, generation)
            connection.execute("UPDATE generation_bindings SET profile_json=? WHERE generation_id=?", (json.dumps(profile, sort_keys=True), generation))

    def history(self, ref: str, *, repo=None) -> list[dict]:
        if self.catalogue_initializer is not None:
            identity = self.native_repository_identity(repo) if repo is not None else ""
            external = self.deletion_source.deleted_refs() if self.deletion_source is not None else set()
            return self.catalogue_initializer.archive.history(self.root.parent, identity, ref, external)
        if self.is_deleted(ref):
            return []
        with self.connection() as connection:
            rows = connection.execute("SELECT * FROM archive_records").fetchall()
        rows = self._with_pending(rows, repo)
        return [self._historical(row) for row in rows if not self.is_deleted(row["document_id"])
                and (row["document_id"] == ref or ref in json.loads(row["successors_json"]))]

    @staticmethod
    def _with_pending(rows, repo):
        rows = {row["document_id"]: dict(row) for row in rows}
        if repo is not None:
            for ref, body, successors, reason in repo.database.execute_sql(
                "SELECT document_id,document_json,successors_json,reason FROM memory_revisions"
            ).fetchall():
                rows.setdefault(ref, {"document_id": ref, "document_json": body,
                                      "successors_json": successors, "reason": reason})
        return list(rows.values())

    @staticmethod
    def _historical(row) -> dict:
        document = json.loads(row["document_json"])
        document.pop("original_index", None)
        return {"document": document, "historical": True,
                "successors": json.loads(row["successors_json"]), "reason": row["reason"]}

    def search_archive(self, query: str, *, limit=8, repo=None) -> list[dict]:
        if self.catalogue_initializer is not None:
            identity = self.native_repository_identity(repo) if repo is not None else ""
            external = self.deletion_source.deleted_refs() if self.deletion_source is not None else set()
            return self.catalogue_initializer.archive.search(self.root.parent, identity, query, limit, external)
        from pal.shared.text_search import compile_jieba_fts_queries, jieba_search_terms
        hits = {}
        with self.connection() as connection:
            for text, _ in compile_jieba_fts_queries(query):
                for row in connection.execute("SELECT a.* FROM archive_fts f JOIN archive_records a ON a.document_id=f.document_id WHERE archive_fts MATCH ? ORDER BY bm25(archive_fts) LIMIT ?", (text, limit)):
                    if not self.is_deleted(row["document_id"]):
                        hits[row["document_id"]] = self._historical(row)
                if len(hits) >= limit:
                    break
        terms = set(jieba_search_terms(query))
        for row in self._with_pending([], repo):
            if self.is_deleted(row["document_id"]):
                continue
            item = self._historical(row)
            doc = item["document"]
            text = "\n".join(str(doc.get(key) or "") for key in ("title", "summary", "search_text", "rendered"))
            if terms.intersection(jieba_search_terms(text)):
                hits.setdefault(row["document_id"], item)
        return list(hits.values())[:limit]

    def forget(self, repo: MemoryDurableRepository, ref: str) -> set[str]:
        # Only replacement ancestry, never topics or generic related links.
        if self.catalogue_initializer is not None:
            if self.read_only:
                raise PermissionError("memory catalog is read-only")
            return self.catalogue_initializer.archive.forget(self.root.parent, self.native_repository_identity(repo), ref)
        pending = repo.database.execute_sql("SELECT document_id,successors_json FROM memory_revisions").fetchall()
        with self.connection(write=True) as connection:
            links = [*pending, *connection.execute("SELECT document_id,successors_json FROM archive_records").fetchall()]
            refs = {ref}
            while True:
                expanded = set(refs)
                for old, successors in links:
                    family = {old, *json.loads(successors)}
                    if refs & family:
                        expanded.update(family)
                if expanded == refs:
                    break
                refs = expanded
            for value in refs:
                connection.execute("INSERT OR IGNORE INTO deleted_memories VALUES (?,?)", (value, utc_now()))
                connection.execute("DELETE FROM archive_records WHERE document_id=?", (value,))
                connection.execute("DELETE FROM archive_fts WHERE document_id=?", (value,))
                connection.execute("DELETE FROM dreaming_neighbors WHERE document_id=?", (value,))
                connection.execute("DELETE FROM dreaming_pairs WHERE left_ref=? OR right_ref=?", (value, value))
            for row in connection.execute("SELECT fingerprint,refs_json FROM dreaming_batches").fetchall():
                if refs.intersection(json.loads(row[1])):
                    connection.execute("DELETE FROM dreaming_batches WHERE fingerprint=?", (row[0],))
            if connection.execute("SELECT 1 FROM sqlite_master WHERE name='memory_reviews'").fetchone():
                for batch_id, raw in connection.execute("SELECT batch_id,state_json FROM memory_reviews").fetchall():
                    review = json.loads(raw)
                    if refs.intersection(review.get("source", {}).get("memory_refs", [])):
                        review.update(status="completed", drafts=[], authorization="", source={},
                            result={"invalidated": True}, error="", revision=review["revision"] + 1)
                        connection.execute("UPDATE memory_reviews SET state_json=? WHERE batch_id=?",
                            (json.dumps(review, ensure_ascii=False), batch_id))
            # LLM notes may quote originals without machine-readable references.
            # Preserve aggregate diagnostics, not potentially forgotten prose.
            safe_keys = {"outcome", "processed_groups", "merged_groups", "input_records", "groups",
                         "endpoints", "config_fingerprint", "usage", "generation_id"}
            for run_id, body in connection.execute("SELECT run_id,report_json FROM dreaming_runs").fetchall():
                report = {key: value for key, value in json.loads(body).items() if key in safe_keys}
                report["details_removed_after_forgetting"] = True
                connection.execute("UPDATE dreaming_runs SET report_json=? WHERE run_id=?", (json.dumps(report), run_id))
        return refs

    def purge_forgotten(self, repo, refs) -> None:
        # Tombstones commit first. A crash during cleanup cannot resurrect a
        # record, including in a candidate whose processing was interrupted.
        with repo.write_transaction():
            for ref in refs:
                repo.delete_document(ref, physical=True)
        for directory in (self.root / "runs", self.root / "dry_runs"):
            if directory.exists():
                shutil.rmtree(directory)

    def collect(self, *, now=None, retention_days=7) -> list[str]:
        now = now or datetime.now(timezone.utc)
        if self.catalogue_initializer is not None:
            if self.read_only:
                raise PermissionError("memory catalog is read-only")
            if now.utcoffset() is None:
                raise ValueError("memory generation retention requires an aware timestamp")
            cutoff = now.astimezone(timezone.utc) - timedelta(days=retention_days)
            delta = cutoff - datetime(1970, 1, 1, tzinfo=timezone.utc)
            micros = (delta.days * 86400 + delta.seconds) * 1000000 + delta.microseconds
            return self.catalogue_initializer.retention.collect(self.root.parent, micros)
        collected = []
        with self.connection(write=True) as connection:
            migrating = set()
            if connection.execute("SELECT 1 FROM sqlite_master WHERE name='memory_swap_jobs'").fetchone():
                for row in connection.execute("SELECT source_generation,candidate_generation FROM memory_swap_jobs WHERE phase NOT IN ('complete','superseded')"):
                    migrating.update(row)
            head = connection.execute("SELECT generation_id FROM memory_head").fetchone()[0]
            published = connection.execute("SELECT * FROM generations WHERE published_at IS NOT NULL ORDER BY published_at DESC").fetchall()
            private = connection.execute("SELECT * FROM generations WHERE published_at IS NULL").fetchall()
            # Always retain current and the immediately preceding published version.
            for row in [*published[2:], *private]:
                generation = row["generation_id"]
                if generation == head or generation in migrating or row["collected"]:
                    continue
                retired_at = row["retired_at"] or (row["created_at"] if row["published_at"] is None else None)
                if retired_at is None or datetime.fromisoformat(retired_at) + timedelta(days=retention_days) > now:
                    continue
                if connection.execute("SELECT 1 FROM workflow_pins WHERE generation_id=? AND released=0", (generation,)).fetchone():
                    continue
                if not self.path(generation).parent.exists():
                    connection.execute("UPDATE generations SET collected=1 WHERE generation_id=?", (generation,))
                    collected.append(generation)
                    continue
                lease = (self.path(generation).parent / "readers.lock").open("a+b")
                try:
                    try:
                        fcntl.flock(lease, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    except BlockingIOError:
                        continue
                    shutil.rmtree(self.path(generation).parent)
                finally:
                    lease.close()
                connection.execute("UPDATE generations SET collected=1 WHERE generation_id=?", (generation,))
                collected.append(generation)
        return collected
