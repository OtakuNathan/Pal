"""Native catalogue schema, binding observation and profile claim receipts."""
from __future__ import annotations

from dataclasses import dataclass
import json
from enum import IntEnum
from pathlib import Path
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.memory.native_swap_store import NativeMemorySwapStore
from pal.memory.native_swap_precommit import NativeSwapPrecommit
from pal.memory.native_generation_data import NativeGenerationData
from pal.memory.native_generation_lifecycle import NativeGenerationLifecycle
from pal.memory.native_generation_retention import NativeGenerationRetention
from pal.memory.native_revision_archive import NativeRevisionArchive
from pal.memory.native_generation_reindex import NativeGenerationReindex
from pal.memory.native_embedding_configuration import NativeEmbeddingConfiguration
from pal.memory.native_embedding_journal import NativeEmbeddingJournal
from pal.memory.native_embedding_resume import NativeEmbeddingResume
from pal.memory.native_fence import NativeMemoryFenceRecovery


class CatalogueStage(IntEnum):
    COMPLETE = 0
    ROOT = 1
    DIRECTORY = 2
    OPEN = 3
    JOURNAL = 4
    TRANSACTION = 5
    SCHEMA = 6
    HEAD = 7
    COMMIT = 8
    CLEANUP = 9


class CatalogueExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


@dataclass(frozen=True, slots=True)
class CatalogueReceipt:
    stage: CatalogueStage
    system: int
    sqlite: int
    cleanup: int
    extent: CatalogueExtent
    wal: bool
    head: str | None


class NativeMemoryCatalogueError(RuntimeError):
    def __init__(self, receipt: CatalogueReceipt) -> None:
        self.receipt = receipt
        super().__init__(f"native memory catalogue refused at {receipt.stage.name.lower()} "
                         f"(system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"extent={receipt.extent.name.lower()}, wal={receipt.wal})")


class CatalogueQuery(IntEnum):
    HEAD = 0
    FROZEN = 1
    RETIRED = 2
    PUBLISHED = 3
    PROVIDER = 4
    PROFILE = 5
    INDEXING = 6


class MetadataStage(IntEnum):
    COMPLETE = 0
    INPUT = 1
    OPEN = 2
    BEGIN = 3
    READ = 4
    PROFILE = 5
    WRITE = 6
    VERIFY = 7
    COMMIT = 8
    CLEANUP = 9


Profile = dict[str, str | None]
_MetadataWire = tuple[int, int, int, int, int, bool, bool, str, str, Profile]


@dataclass(frozen=True, slots=True)
class MetadataReceipt:
    stage: MetadataStage
    system: int
    sqlite: int
    cleanup: int
    extent: CatalogueExtent
    present: bool
    flag: bool
    generation: str
    provider: str
    profile: Profile


class NativeCatalogueMetadataError(RuntimeError):
    def __init__(self, receipt: MetadataReceipt) -> None:
        self.receipt = receipt
        super().__init__(f"native memory catalogue metadata refused at {receipt.stage.name.lower()} "
                         f"(system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"extent={receipt.extent.name.lower()})")


def _metadata(raw: _MetadataWire) -> MetadataReceipt:
    stage, system, sqlite, cleanup, extent, present, flag, generation, provider, profile = raw
    receipt = MetadataReceipt(MetadataStage(stage), system, sqlite, cleanup, CatalogueExtent(extent),
                              present, flag, generation, provider, profile)
    if (receipt.stage is not MetadataStage.COMPLETE or system or sqlite or cleanup
            or receipt.extent is CatalogueExtent.UNKNOWN):
        raise NativeCatalogueMetadataError(receipt)
    return receipt


class _Module(Protocol):
    MEMORY_CATALOGUE_INIT_ENABLED: int
    MEMORY_CATALOGUE_METADATA_ENABLED: int
    def query_memory_catalogue(self, root: str, kind: int, generation: str) -> _MetadataWire: ...
    def claim_memory_generation_profile(self, root: str, generation: str, provider: str, profile: str) -> _MetadataWire: ...
    def initialize_memory_catalogue(self, root: str) -> tuple[int, int, int, int, int, bool, str | None]: ...


class NativeMemoryCatalogueInitialization:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        self._initialize = bind_native_factory(
            lambda: ((declared.MEMORY_CATALOGUE_INIT_ENABLED,), declared.initialize_memory_catalogue),
            (1,), "native memory catalogue initialization contract unavailable")
        metadata_diagnostic = "native memory catalogue metadata contract unavailable"
        self._query = bind_native_factory(
            lambda: ((declared.MEMORY_CATALOGUE_METADATA_ENABLED,), declared.query_memory_catalogue),
            (1,), metadata_diagnostic)
        self._claim = bind_native_factory(
            lambda: ((declared.MEMORY_CATALOGUE_METADATA_ENABLED,), declared.claim_memory_generation_profile),
            (1,), metadata_diagnostic)
        self.swap_store = NativeMemorySwapStore(module)
        self.precommit = NativeSwapPrecommit(module)
        self.data_owner = NativeGenerationData(module)
        self.lifecycle = NativeGenerationLifecycle(module)
        self.retention = NativeGenerationRetention(module)
        self.archive = NativeRevisionArchive(module)
        self.reindex = NativeGenerationReindex(module)
        self.embedding_configuration = NativeEmbeddingConfiguration(module)
        self.embedding_journal = NativeEmbeddingJournal(module)
        self.embedding_resume = NativeEmbeddingResume(module)
        self.recovery = NativeMemoryFenceRecovery(module)

    def initialize(self, root: Path) -> CatalogueReceipt:
        stage, system, sqlite, cleanup, extent, wal, head = self._initialize(str(root.resolve()))
        receipt = CatalogueReceipt(CatalogueStage(stage), system, sqlite, cleanup, CatalogueExtent(extent), wal, head)
        if (receipt.stage is not CatalogueStage.COMPLETE or system or sqlite or cleanup
                or receipt.extent is not CatalogueExtent.COMMITTED or not wal or head == ""):
            raise NativeMemoryCatalogueError(receipt)
        return receipt

    def query(self, root: Path, kind: CatalogueQuery, generation: str = "") -> MetadataReceipt:
        receipt = _metadata(self._query(str(root.resolve()), int(kind), generation))
        if receipt.extent is not CatalogueExtent.NOT_APPLIED:
            raise NativeCatalogueMetadataError(receipt)
        return receipt

    def committed_binding(self, root: Path) -> tuple[str, str]:
        receipt = self.query(root, CatalogueQuery.HEAD)
        if not receipt.present:
            raise RuntimeError("memory storage has not been initialized or migrated")
        if not receipt.generation or not receipt.provider:
            raise NativeCatalogueMetadataError(receipt)
        return receipt.generation, receipt.provider

    def claim_profile(self, root: Path, generation: str, provider: str, profile: Profile) -> MetadataReceipt:
        # Preserve the existing authored JSON wire representation at the
        # converter boundary. Native validates, compares, writes, and decodes it.
        receipt = _metadata(self._claim(str(root.resolve()), generation, provider, json.dumps(profile, sort_keys=True)))
        if receipt.extent is CatalogueExtent.COMMITTED and not receipt.present:
            raise NativeCatalogueMetadataError(receipt)
        return receipt
