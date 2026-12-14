"""Typed receipts for initial native generation import and publication."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from pathlib import Path
from typing import Protocol, cast

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory


class GenerationStage(IntEnum):
    COMPLETE = 0
    INPUT = 1
    SOURCE = 2
    CANDIDATE = 3
    LOCK = 4
    BEGIN = 5
    SCHEMA = 6
    COPY = 7
    VERIFY = 8
    IMPORT_COMMIT = 9
    SEAL = 10
    CHECKPOINT = 11
    DURABILITY = 12
    CATALOGUE = 13
    PUBLISH = 14
    PUBLISH_COMMIT = 15
    CLEANUP = 16


class GenerationExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


@dataclass(frozen=True, slots=True)
class GenerationReceipt:
    stage: GenerationStage
    system: int
    sqlite: int
    cleanup: int
    candidate: GenerationExtent
    catalogue: GenerationExtent
    generation: str
    table: str


class NativeMemoryGenerationError(RuntimeError):
    def __init__(self, receipt: GenerationReceipt) -> None:
        self.receipt = receipt
        super().__init__(f"native memory generation refused at {receipt.stage.name.lower()} "
                         f"(system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"candidate={receipt.candidate.name.lower()}, catalogue={receipt.catalogue.name.lower()}, "
                         f"table={receipt.table})")


_Wire = tuple[int, int, int, int, int, int, str, str]


class _Module(Protocol):
    MEMORY_GENERATION_IMPORT_ENABLED: int
    def import_memory_generation(self, root: str, legacy: str, stamp: str) -> _Wire: ...
    def publish_memory_generation(self, root: str, generation: str, stamp: str, legacy: str) -> _Wire: ...


def require_receipt(raw: _Wire, generation: str, catalogue: GenerationExtent) -> GenerationReceipt:
    stage, system, sqlite, cleanup, candidate, published, actual, table = raw
    receipt = GenerationReceipt(GenerationStage(stage), system, sqlite, cleanup, GenerationExtent(candidate),
                                GenerationExtent(published), actual, table)
    if (receipt.stage is not GenerationStage.COMPLETE or system or sqlite or cleanup or table
            or receipt.candidate is not GenerationExtent.COMMITTED or receipt.catalogue is not catalogue
            or actual != generation):
        raise NativeMemoryGenerationError(receipt)
    return receipt


class NativeMemoryGeneration:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        diagnostic = "native memory generation import contract unavailable"
        self._import = bind_native_factory(
            lambda: ((declared.MEMORY_GENERATION_IMPORT_ENABLED,), declared.import_memory_generation), (1,), diagnostic)
        self._publish = bind_native_factory(
            lambda: ((declared.MEMORY_GENERATION_IMPORT_ENABLED,), declared.publish_memory_generation), (1,), diagnostic)

    def import_legacy(self, root: Path, legacy: Path) -> GenerationReceipt:
        return require_receipt(self._import(str(root.resolve()), str(legacy.resolve()), utc_now()),
                        "migrated", GenerationExtent.NOT_APPLIED)

    def publish_initial(self, root: Path, generation: str, legacy: Path | None = None) -> str:
        return require_receipt(self._publish(str(root.resolve()), generation, utc_now(), str(legacy) if legacy is not None else ""),
                        generation, GenerationExtent.COMMITTED).generation
