"""Cold native catalogue schema publication and persisted-head observation."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from pathlib import Path
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory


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


class _Module(Protocol):
    MEMORY_CATALOGUE_INIT_ENABLED: int
    def initialize_memory_catalogue(self, root: str) -> tuple[int, int, int, int, int, bool, str | None]: ...


class NativeMemoryCatalogueInitialization:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        self._initialize = bind_native_factory(
            lambda: ((declared.MEMORY_CATALOGUE_INIT_ENABLED,), declared.initialize_memory_catalogue),
            (1,), "native memory catalogue initialization contract unavailable")

    def initialize(self, root: Path) -> CatalogueReceipt:
        stage, system, sqlite, cleanup, extent, wal, head = self._initialize(str(root.resolve()))
        receipt = CatalogueReceipt(CatalogueStage(stage), system, sqlite, cleanup, CatalogueExtent(extent), wal, head)
        if (receipt.stage is not CatalogueStage.COMPLETE or system or sqlite or cleanup
                or receipt.extent is not CatalogueExtent.COMMITTED or not wal or head == ""):
            raise NativeMemoryCatalogueError(receipt)
        return receipt
