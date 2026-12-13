"""One native recovery transaction for an abandoned memory generation fence."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from pathlib import Path
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory


class FenceStage(IntEnum):
    COMPLETE = 0
    ROOT = 1
    CATALOGUE = 2
    CAPTURE = 3
    GENERATION = 4
    WRITER = 5
    STALE = 6
    GUARD = 7
    GUARD_COMMIT = 8
    CLEAR = 9
    CATALOGUE_COMMIT = 10
    CLEANUP = 11


class FenceExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


@dataclass(frozen=True, slots=True)
class FenceReceipt:
    stage: FenceStage
    system: int
    sqlite: int
    cleanup: int
    guard: FenceExtent
    catalogue: FenceExtent
    generation: str


class NativeMemoryFenceError(RuntimeError):
    def __init__(self, receipt: FenceReceipt) -> None:
        self.receipt = receipt
        super().__init__(f"memory fence recovery refused at {receipt.stage.name.lower()} "
                         f"(system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"guard={receipt.guard.name.lower()}, catalogue={receipt.catalogue.name.lower()})")


class _Module(Protocol):
    MEMORY_FENCE_RECOVERY_ENABLED: int
    def recover_memory_fence(self, root: str) -> tuple[int, int, int, int, int, int, str]: ...


class NativeMemoryFenceRecovery:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        self._recover = bind_native_factory(lambda: ((declared.MEMORY_FENCE_RECOVERY_ENABLED,), declared.recover_memory_fence),
                                            (1,), "native memory fence recovery contract unavailable")

    def recover(self, root: Path) -> FenceReceipt:
        stage, system, sqlite, cleanup, guard, catalogue, generation = self._recover(str(root.resolve()))
        receipt = FenceReceipt(FenceStage(stage), system, sqlite, cleanup, FenceExtent(guard), FenceExtent(catalogue), generation)
        if (receipt.stage is not FenceStage.COMPLETE or system or sqlite or cleanup
                or receipt.guard is FenceExtent.UNKNOWN or receipt.catalogue is FenceExtent.UNKNOWN or not generation):
            raise NativeMemoryFenceError(receipt)
        return receipt
