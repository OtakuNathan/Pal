"""Native offline generation publication receipts, including fence settlement."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
import json
from pathlib import Path
from typing import Protocol, cast

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory
from pal.memory.native_fence import FenceExtent
from pal.memory.native_generation import GenerationExtent
from pal.memory.native_generation_lifecycle import ActiveFenceReceipt, ActiveFenceStage


class Stage(IntEnum):
    COMPLETE = 0
    INPUT = 1
    FENCE = 2
    LEASE = 3
    OPEN = 4
    BEGIN = 5
    VERIFY = 6
    SEAL = 7
    WRITE = 8
    COMMIT = 9
    RELEASE = 10
    CLEANUP = 11


@dataclass(frozen=True, slots=True)
class Receipt:
    stage: Stage
    system: int
    sqlite: int
    cleanup: int
    candidate: GenerationExtent
    catalogue: GenerationExtent
    acquired: ActiveFenceReceipt | None
    released: ActiveFenceReceipt | None
    generation: str
    table: str


class NativeGenerationReindexError(RuntimeError):
    def __init__(self, receipt: Receipt) -> None:
        self.receipt = receipt
        super().__init__(f"native embedding generation publication refused at {receipt.stage.name.lower()} "
                         f"(system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"candidate={receipt.candidate.name.lower()}, catalogue={receipt.catalogue.name.lower()}, "
                         f"acquire={receipt.acquired}, release={receipt.released}, table={receipt.table})")


_FenceWire = tuple[int, int, int, int, int, int, int, int, bool, str]
_Wire = tuple[int, int, int, int, int, int, _FenceWire | None, _FenceWire | None, str, str]


class _Module(Protocol):
    MEMORY_GENERATION_REINDEX_ENABLED: int
    def publish_reindexed_generation(self, root: str, source: str, candidate: str, profile: str, stamp: str) -> _Wire: ...


def _fence(raw: _FenceWire | None) -> ActiveFenceReceipt | None:
    if raw is None:
        return None
    stage, system, code, cleanup, compensation, guard, catalogue, restored, held, identity = raw
    return ActiveFenceReceipt(ActiveFenceStage(stage), system, code, cleanup, compensation, FenceExtent(guard),
                              FenceExtent(catalogue), FenceExtent(restored), held, identity)


def _complete(receipt: ActiveFenceReceipt | None, source: str, *, held: bool) -> bool:
    return (receipt is not None and receipt.stage is ActiveFenceStage.COMPLETE
            and not (receipt.system or receipt.sqlite or receipt.cleanup or receipt.compensation_error)
            and receipt.generation == source and receipt.held is held
            and receipt.catalogue is FenceExtent.COMMITTED and receipt.restored is FenceExtent.NOT_APPLIED
            and receipt.guard is (FenceExtent.COMMITTED if held else FenceExtent.NOT_APPLIED))


class NativeGenerationReindex:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        self._publish = bind_native_factory(
            lambda: ((declared.MEMORY_GENERATION_REINDEX_ENABLED,), declared.publish_reindexed_generation),
            (1,), "native memory generation reindex contract unavailable")

    def publish(self, root: Path, source: str, candidate: str, profile: dict[str, str | None]) -> Receipt:
        stage, system, code, cleanup, sealed, published, acquired, released, identity, table = self._publish(
            str(root.resolve()), source, candidate, json.dumps(profile, sort_keys=True), utc_now())
        receipt = Receipt(Stage(stage), system, code, cleanup, GenerationExtent(sealed), GenerationExtent(published),
                          _fence(acquired), _fence(released), identity, table)
        if (receipt.stage is not Stage.COMPLETE or system or code or cleanup or table or identity != candidate
                or receipt.candidate is not GenerationExtent.COMMITTED or receipt.catalogue is not GenerationExtent.COMMITTED
                or not _complete(receipt.acquired, source, held=True)
                or not _complete(receipt.released, source, held=False)):
            raise NativeGenerationReindexError(receipt)
        return receipt
