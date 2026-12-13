"""Review-record persistence contract and independent portable implementation."""
from __future__ import annotations

import sqlite3
from threading import RLock
from contextlib import contextmanager
from dataclasses import dataclass
from typing import TYPE_CHECKING, ContextManager, Iterator, Protocol

if TYPE_CHECKING:
    from pal.memory.storage import MemoryStorage


SCHEMA = """CREATE TABLE IF NOT EXISTS memory_reviews (
 batch_id TEXT PRIMARY KEY, source_hash TEXT NOT NULL, state_json TEXT NOT NULL,
 updated_at TEXT NOT NULL
)"""


@dataclass(frozen=True, slots=True)
class ReviewRecord:
    batch_id: str
    source_hash: str
    state_json: str
    updated_at: str


class ReviewTransaction(Protocol):
    def read(self, batch_id: str) -> ReviewRecord | None: ...
    def list(self) -> tuple[ReviewRecord, ...]: ...
    def insert(self, row: ReviewRecord) -> None: ...
    def save(self, batch_id: str, state_json: str, updated_at: str) -> None: ...


class ReviewOperation(Protocol):
    def transaction(self) -> ContextManager[ReviewTransaction]: ...


class ReviewStore(Protocol):
    def operation(self) -> ContextManager[ReviewOperation]: ...
    def transaction(self) -> ContextManager[ReviewTransaction]: ...
    def close(self) -> None: ...


class ReviewStoreFactory(Protocol):
    def __call__(self, storage: MemoryStorage | None) -> ReviewStore: ...


class _PortableTransaction:
    def __init__(self, db: sqlite3.Connection) -> None:
        self.db = db

    def read(self, batch_id: str) -> ReviewRecord | None:
        row = self.db.execute(
            "SELECT batch_id,source_hash,state_json,updated_at FROM memory_reviews WHERE batch_id=?",
            (batch_id,)).fetchone()
        return ReviewRecord(*row) if row is not None else None

    def list(self) -> tuple[ReviewRecord, ...]:
        rows = self.db.execute(
            "SELECT batch_id,source_hash,state_json,updated_at FROM memory_reviews ORDER BY updated_at DESC").fetchall()
        return tuple(ReviewRecord(*row) for row in rows)

    def insert(self, row: ReviewRecord) -> None:
        self.db.execute("INSERT INTO memory_reviews VALUES (?,?,?,?)",
                        (row.batch_id, row.source_hash, row.state_json, row.updated_at))

    def save(self, batch_id: str, state_json: str, updated_at: str) -> None:
        self.db.execute("UPDATE memory_reviews SET state_json=?,updated_at=? WHERE batch_id=?",
                        (state_json, updated_at, batch_id))


class PortableReviewStore:
    def __init__(self, storage: MemoryStorage | None) -> None:
        self.storage = storage
        self._ephemeral = sqlite3.connect(":memory:", check_same_thread=False) if storage is None else None
        self._closed = False
        self._operation_lock = RLock()
        with self._connection() as db:
            db.execute(SCHEMA)

    @contextmanager
    def _connection(self) -> Iterator[sqlite3.Connection]:
        if self._closed:
            raise RuntimeError("memory review store is closed")
        if self.storage is not None:
            with self.storage.connection(write=True) as db:
                yield db
        else:
            if self._ephemeral is None:
                raise RuntimeError("memory review store is closed")
            with self._ephemeral as db:
                yield db

    @contextmanager
    def operation(self) -> Iterator[ReviewOperation]:
        with self._operation_lock:
            if self._closed:
                raise RuntimeError("memory review store is closed")
            operation = _PortableOperation(self)
            try:
                yield operation
            finally:
                operation.invalidate()

    @contextmanager
    def transaction(self) -> Iterator[ReviewTransaction]:
        with self.operation() as operation, operation.transaction() as transaction:
            yield transaction

    def close(self) -> None:
        with self._operation_lock:
            if self._ephemeral is not None:
                self._ephemeral.close()
                self._ephemeral = None
            self._closed = True


class _PortableOperation:
    def __init__(self, store: PortableReviewStore):
        self._store: PortableReviewStore | None = store

    def invalidate(self) -> None:
        self._store = None

    @contextmanager
    def transaction(self) -> Iterator[ReviewTransaction]:
        store = self._store
        if store is None:
            raise RuntimeError("memory review operation is closed")
        with store._connection() as db:
            yield _PortableTransaction(db)
