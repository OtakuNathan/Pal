"""Typed Native prepublication custody; no Python journal reducer."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from pathlib import Path
from typing import Protocol, cast

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory
from pal.memory.native_generation_data import DataReceipt, DataStage, DataExtent
from pal.memory.native_swap_store import SwapReceipt, SwapStage, SwapExtent


class PrecommitAction(IntEnum):
    CAPTURE = 0
    COPIED = 1
    REPLAY = 2
    VERIFY = 3


class PrecommitStage(IntEnum):
    COMPLETE = 0
    INPUT = 1
    ENTROPY = 2
    ADMISSION = 3
    SNAPSHOT = 4
    REPLAY = 5
    PROFILE = 6
    SOURCE_PROOF = 7
    CANDIDATE_PROOF = 8
    FENCE = 9
    SETTLEMENT = 10
    CLEANUP = 11


JournalWire = tuple[int, int, int, int, int, tuple[str, ...]]
DataWire = tuple[int, int, int, int, int, int, int, bool, int, str, str, tuple[str, ...]]
PrecommitWire = tuple[int, int, int, int, JournalWire, JournalWire, DataWire | None, DataWire | None, DataWire | None, str]


@dataclass(frozen=True, slots=True)
class PrecommitReceipt:
    stage: PrecommitStage
    system: int
    sqlite: int
    cleanup: int
    admission: SwapReceipt
    settlement: SwapReceipt
    effect: DataReceipt | None
    source: DataReceipt | None
    candidate: DataReceipt | None
    job: str


class NativePrecommitError(RuntimeError):
    def __init__(self, receipt: PrecommitReceipt) -> None:
        self.receipt = receipt
        reason = {
            PrecommitStage.PROFILE: "Candidate embedding identity or snapshot cursor differs from the declared migration target",
            PrecommitStage.SOURCE_PROOF: "Memory candidate has not caught up to the source",
            PrecommitStage.CANDIDATE_PROOF: "Memory candidate changed content, references or replay receipts",
            PrecommitStage.FENCE: "Memory verification requires the source write fence",
        }.get(receipt.stage, "Native memory prepublication work refused")
        super().__init__(f"{reason}: {receipt.stage.name.lower()} (system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"admission={receipt.admission.stage.name.lower()}/{receipt.admission.extent.name.lower()}, "
                         f"physical={receipt.effect.stage.name.lower() + '/' + receipt.effect.candidate.name.lower() if receipt.effect else 'none'}, "
                         f"settlement={receipt.settlement.stage.name.lower()}/{receipt.settlement.extent.name.lower()})")


def _journal(raw: JournalWire) -> SwapReceipt:
    stage, system, sqlite, cleanup, extent, jobs = raw
    return SwapReceipt(SwapStage(stage), system, sqlite, cleanup, SwapExtent(extent), jobs)


def _data(raw: DataWire | None) -> DataReceipt | None:
    if raw is None:
        return None
    stage, system, sqlite, crypto, cleanup, applied, catalog, created, cursor, digest, table, documents = raw
    return DataReceipt(DataStage(stage), system, sqlite, crypto, cleanup, DataExtent(applied), DataExtent(catalog),
                       created, cursor, digest, table, documents)


def _journal_ok(receipt: SwapReceipt, extent: SwapExtent) -> bool:
    return (receipt.stage is SwapStage.COMPLETE and not (receipt.system or receipt.sqlite or receipt.cleanup)
            and receipt.extent is extent and len(receipt.jobs) == 1)


def _data_ok(receipt: DataReceipt | None, extent: DataExtent) -> bool:
    return (receipt is not None and receipt.stage is DataStage.COMPLETE and not (receipt.system or receipt.sqlite or receipt.crypto or receipt.cleanup)
            and receipt.candidate is extent and receipt.catalogue is DataExtent.NOT_APPLIED)


def require_precommit(raw: PrecommitWire, action: PrecommitAction) -> PrecommitReceipt:
    stage, system, sqlite, cleanup, admission, settlement, effect, source, candidate, job = raw
    receipt = PrecommitReceipt(PrecommitStage(stage), system, sqlite, cleanup, _journal(admission), _journal(settlement),
                               _data(effect), _data(source), _data(candidate), job)
    captured = action is PrecommitAction.CAPTURE
    writing = action in (PrecommitAction.CAPTURE, PrecommitAction.REPLAY)
    verified = action is PrecommitAction.VERIFY
    proof_ok = (receipt.source is not None and receipt.candidate is not None
                and receipt.source.digest == receipt.candidate.digest
                and len(receipt.source.digest) == 64
                and all(char in "0123456789abcdef" for char in receipt.source.digest))
    if (receipt.stage is not PrecommitStage.COMPLETE or system or sqlite or cleanup
            or not _journal_ok(receipt.admission, SwapExtent.COMMITTED if captured else SwapExtent.NOT_APPLIED)
            or not _journal_ok(receipt.settlement, SwapExtent.COMMITTED) or receipt.settlement.jobs != (job,)
            or (writing and not _data_ok(receipt.effect, DataExtent.COMMITTED))
            or (not writing and receipt.effect is not None)
            or (writing and (receipt.effect is None or receipt.effect.created != captured))
            or (verified and (not proof_ok or not _data_ok(receipt.source, DataExtent.NOT_APPLIED) or not _data_ok(receipt.candidate, DataExtent.NOT_APPLIED)))
            or (not verified and (receipt.source is not None or receipt.candidate is not None))):
        raise NativePrecommitError(receipt)
    return receipt


class _Module(Protocol):
    MEMORY_SWAP_PRECOMMIT_ENABLED: int
    def memory_swap_precommit(self, root: str, action: int, job_id: str, source: str, candidate: str, stamp: str) -> PrecommitWire: ...


class NativeSwapPrecommit:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        self._call = bind_native_factory(lambda: ((declared.MEMORY_SWAP_PRECOMMIT_ENABLED,), declared.memory_swap_precommit),
                                         (1,), "native memory swap prepublication contract unavailable")

    def perform(self, root: Path, action: PrecommitAction, job_id: str, source: str, candidate: str = "") -> PrecommitReceipt:
        if action is PrecommitAction.VERIFY:
            raise RuntimeError("Memory verification requires the exact native fence token")
        return require_precommit(self._call(str(root.resolve()), int(action), job_id, source, candidate, utc_now()), action)
