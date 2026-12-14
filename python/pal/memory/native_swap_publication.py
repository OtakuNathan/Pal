"""Typed receipts from the exact-fence native publication owner."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum

from pal.memory.native_generation import GenerationExtent, GenerationReceipt, GenerationStage
from pal.memory.native_generation_data import DataExtent, DataReceipt
from pal.memory.native_swap_precommit import DataWire, JournalWire, _data, _data_ok, _journal, _journal_ok
from pal.memory.native_swap_store import SwapExtent, SwapReceipt


class PublicationStage(IntEnum):
    COMPLETE = 0
    INPUT = 1
    FENCE = 2
    ADMISSION = 3
    CANDIDATE = 4
    PROFILE = 5
    SOURCE_PROOF = 6
    CANDIDATE_PROOF = 7
    ARCHIVE = 8
    INVENTORY = 9
    SEAL = 10
    SETTLEMENT = 11
    CLEANUP = 12


SealWire = tuple[int, int, int, int, int, int, str, str]
PublicationWire = tuple[int, int, int, int, JournalWire, JournalWire, DataWire | None, DataWire | None, SealWire | None, str]


@dataclass(frozen=True, slots=True)
class PublicationReceipt:
    stage: PublicationStage
    system: int
    sqlite: int
    cleanup: int
    admission: SwapReceipt
    settlement: SwapReceipt
    source: DataReceipt | None
    candidate: DataReceipt | None
    seal: GenerationReceipt | None
    job: str


class NativePublicationError(RuntimeError):
    def __init__(self, receipt: PublicationReceipt) -> None:
        self.receipt = receipt
        reason = {
            PublicationStage.SOURCE_PROOF: "Memory changed after publication verification",
            PublicationStage.CANDIDATE_PROOF: "Memory changed after publication verification",
            PublicationStage.PROFILE: "Candidate embedding identity differs from the declared migration target",
        }.get(receipt.stage, "Native memory publication refused")
        super().__init__(f"{reason}: {receipt.stage.name.lower()} (system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"admission={receipt.admission.stage.name.lower()}/{receipt.admission.extent.name.lower()}, "
                         f"seal={receipt.seal.stage.name.lower() + '/' + receipt.seal.candidate.name.lower() if receipt.seal else 'none'}, "
                         f"settlement={receipt.settlement.stage.name.lower()}/{receipt.settlement.extent.name.lower()})")


def _seal(raw: SealWire | None) -> GenerationReceipt | None:
    if raw is None:
        return None
    stage, system, sqlite, cleanup, candidate, catalogue, generation, table = raw
    return GenerationReceipt(GenerationStage(stage), system, sqlite, cleanup, GenerationExtent(candidate),
                             GenerationExtent(catalogue), generation, table)


def require_publication(raw: PublicationWire, generation: str) -> PublicationReceipt:
    stage, system, sqlite, cleanup, admission, settlement, source, candidate, seal, job = raw
    receipt = PublicationReceipt(PublicationStage(stage), system, sqlite, cleanup, _journal(admission),
                                 _journal(settlement), _data(source), _data(candidate), _seal(seal), job)
    proof_ok = (receipt.source is not None and receipt.candidate is not None
                and receipt.source.digest == receipt.candidate.digest and len(receipt.source.digest) == 64
                and all(char in "0123456789abcdef" for char in receipt.source.digest))
    sealed = receipt.seal
    if (receipt.stage is not PublicationStage.COMPLETE or system or sqlite or cleanup
            or not _journal_ok(receipt.admission, SwapExtent.NOT_APPLIED)
            or not _journal_ok(receipt.settlement, SwapExtent.COMMITTED)
            or receipt.settlement.jobs != (job,) or not proof_ok
            or not _data_ok(receipt.source, DataExtent.NOT_APPLIED) or not _data_ok(receipt.candidate, DataExtent.NOT_APPLIED)
            or sealed is None or sealed.stage is not GenerationStage.COMPLETE
            or sealed.system or sealed.sqlite or sealed.cleanup or sealed.table
            or sealed.candidate is not GenerationExtent.COMMITTED or sealed.catalogue is not GenerationExtent.NOT_APPLIED
            or sealed.generation != generation):
        raise NativePublicationError(receipt)
    return receipt
