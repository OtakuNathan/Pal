"""Typed native generation snapshot/replay/proof receipts."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from pathlib import Path
from typing import Protocol, cast

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory


class DataOperation(IntEnum):
    CURSOR = 0
    DIGEST = 1
    SNAPSHOT = 2
    REPLAY = 3
    RESERVE_SNAPSHOT = 4
    WORKSPACE_SNAPSHOT = 5


class DataStage(IntEnum):
    COMPLETE = 0
    INPUT = 1
    CATALOGUE = 2
    GENERATION = 3
    LEASE = 4
    OPEN = 5
    BEGIN = 6
    SCHEMA = 7
    READ = 8
    BACKUP = 9
    GUARD = 10
    REPLAY = 11
    DIGEST = 12
    COMMIT = 13
    CLEANUP = 14


class DataExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


@dataclass(frozen=True, slots=True)
class DataReceipt:
    stage: DataStage
    system: int
    sqlite: int
    crypto: int
    cleanup: int
    candidate: DataExtent
    catalogue: DataExtent
    created: bool
    cursor: int
    digest: str
    table: str
    documents: tuple[str, ...]


class NativeGenerationDataError(RuntimeError):
    def __init__(self, receipt: DataReceipt) -> None:
        self.receipt = receipt
        super().__init__(f"native generation data refused at {receipt.stage.name.lower()} "
                         f"(system={receipt.system}, sqlite={receipt.sqlite}, crypto={receipt.crypto}, cleanup={receipt.cleanup}, "
                         f"candidate={receipt.candidate.name.lower()}, catalogue={receipt.catalogue.name.lower()}, "
                         f"created={receipt.created}, table={receipt.table})")


_Wire = tuple[int, int, int, int, int, int, int, bool, int, str, str, tuple[str, ...]]


class _Module(Protocol):
    MEMORY_GENERATION_DATA_ENABLED: int
    def memory_generation_data(self, root: str, op: int, source: str, candidate: str, after: int, stamp: str) -> _Wire: ...


class NativeGenerationData:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        self._call = bind_native_factory(
            lambda: ((declared.MEMORY_GENERATION_DATA_ENABLED,), declared.memory_generation_data),
            (1,), "native memory generation data contract unavailable")

    def perform(self, root: Path, operation: DataOperation, source: str, candidate: str = "", after: int = 0) -> DataReceipt:
        stage, system, sqlite, crypto, cleanup, applied, catalog, created, cursor, digest, table, documents = self._call(
            str(root.resolve()), int(operation), source, candidate, after, utc_now())
        receipt = DataReceipt(DataStage(stage), system, sqlite, crypto, cleanup, DataExtent(applied),
                              DataExtent(catalog), created, cursor, digest, table, documents)
        snapshot = operation in (DataOperation.SNAPSHOT, DataOperation.RESERVE_SNAPSHOT, DataOperation.WORKSPACE_SNAPSHOT)
        writing = snapshot or operation is DataOperation.REPLAY
        candidate_expected = DataExtent.COMMITTED if writing else DataExtent.NOT_APPLIED
        catalogue_expected = DataExtent.COMMITTED if operation is DataOperation.RESERVE_SNAPSHOT else DataExtent.NOT_APPLIED
        digest_valid = (len(digest) == 64 and all(ch in "0123456789abcdef" for ch in digest)
                        if operation is DataOperation.DIGEST else not digest)
        if (receipt.stage is not DataStage.COMPLETE or system or sqlite or crypto or cleanup or table
                or receipt.candidate is not candidate_expected or receipt.catalogue is not catalogue_expected
                or (operation is not DataOperation.WORKSPACE_SNAPSHOT and created != snapshot) or not digest_valid or (documents and operation is not DataOperation.REPLAY)):
            raise NativeGenerationDataError(receipt)
        return receipt

    def cursor(self, root: Path, source: str) -> int:
        return self.perform(root, DataOperation.CURSOR, source).cursor

    def proof(self, root: Path, source: str) -> DataReceipt:
        return self.perform(root, DataOperation.DIGEST, source)

    def snapshot(self, root: Path, source: str, candidate: str, *, reserve: bool = False) -> DataReceipt:
        return self.perform(root, DataOperation.RESERVE_SNAPSHOT if reserve else DataOperation.SNAPSHOT, source, candidate)

    def workspace_snapshot(self, root: Path, source: str, destination: Path) -> DataReceipt:
        return self.perform(root, DataOperation.WORKSPACE_SNAPSHOT, source, str(destination.parent.resolve() / destination.name))

    def replay(self, root: Path, source: str, candidate: str, after: int) -> DataReceipt:
        return self.perform(root, DataOperation.REPLAY, source, candidate, after)
