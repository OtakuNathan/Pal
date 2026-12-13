"""Native sealed generation receipts and unique active writer-fence tokens."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from pathlib import Path
from typing import Protocol, cast

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory
from pal.memory.native_swap_publication import PublicationReceipt, PublicationWire, require_publication
from pal.memory.native_swap_precommit import PrecommitAction, PrecommitReceipt, PrecommitWire, require_precommit
from pal.memory.native_fence import FenceExtent
from pal.memory.native_generation import GenerationExtent, GenerationReceipt, require_receipt


class ActiveFenceStage(IntEnum):
    COMPLETE = 0
    INPUT = 1
    LEASE = 2
    CATALOGUE = 3
    STALE = 4
    GUARD = 5
    GUARD_COMMIT = 6
    MARKER = 7
    CATALOGUE_COMMIT = 8
    COMPENSATION = 9
    CLEANUP = 10


@dataclass(frozen=True, slots=True)
class ActiveFenceReceipt:
    stage: ActiveFenceStage
    system: int
    sqlite: int
    cleanup: int
    compensation_error: int
    guard: FenceExtent
    catalogue: FenceExtent
    restored: FenceExtent
    held: bool
    generation: str


class NativeActiveFenceError(RuntimeError):
    def __init__(self, receipt: ActiveFenceReceipt) -> None:
        self.receipt = receipt
        super().__init__(f"native active memory fence refused at {receipt.stage.name.lower()} "
                         f"(system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"guard={receipt.guard.name.lower()}, catalogue={receipt.catalogue.name.lower()}, "
                         f"restored={receipt.restored.name.lower()}, compensation={receipt.compensation_error})")


_FenceWire = tuple[int, int, int, int, int, int, int, int, bool, str]
_SealWire = tuple[int, int, int, int, int, int, str, str]


class _Owner(Protocol):
    def acquire(self, root: str, generation: str) -> _FenceWire: ...
    def release(self) -> _FenceWire: ...
    def publish_swap(self, root: str, generation: str, job_id: str, candidate: str, rows: str, stamp: str) -> PublicationWire: ...
    def verify_swap(self, root: str, generation: str, job_id: str, candidate: str, stamp: str) -> PrecommitWire: ...


class _Module(Protocol):
    MEMORY_GENERATION_LIFECYCLE_ENABLED: int
    def GenerationFenceOwner(self, version: int) -> _Owner: ...
    def seal_memory_generation(self, root: str, generation: str) -> _SealWire: ...


def _receipt(raw: _FenceWire, generation: str, *, held: bool) -> ActiveFenceReceipt:
    stage, system, sqlite, cleanup, compensation, guard, catalogue, restored, actual_held, identity = raw
    receipt = ActiveFenceReceipt(ActiveFenceStage(stage), system, sqlite, cleanup, compensation, FenceExtent(guard),
                                  FenceExtent(catalogue), FenceExtent(restored), actual_held, identity)
    if (receipt.stage is not ActiveFenceStage.COMPLETE or system or sqlite or cleanup or compensation
            or identity != generation or actual_held != held
            or receipt.catalogue is not FenceExtent.COMMITTED or receipt.guard is FenceExtent.UNKNOWN
            or (held and receipt.guard is not FenceExtent.COMMITTED) or receipt.restored is not FenceExtent.NOT_APPLIED):
        raise NativeActiveFenceError(receipt)
    return receipt


class NativeGenerationFenceToken:
    """One real native writer lease; dropping it never restores the guard."""

    def __init__(self, owner: _Owner, root: Path, generation: str) -> None:
        self._owner = owner
        self._generation = generation
        self._root = str(root.resolve())
        try:
            _receipt(owner.acquire(self._root, generation), generation, held=True)
        except BaseException:
            # An invalid receipt must not retain a writer through the
            # exception traceback. Native abandonment leaves durable
            # recovery evidence intact; it never silently thaws.
            del self._owner
            del owner
            raise

    def verify_swap(self, job_id: str, candidate: str) -> PrecommitReceipt:
        return require_precommit(self._owner.verify_swap(self._root, self._generation, job_id, candidate, utc_now()), PrecommitAction.VERIFY)

    def publish_swap(self, job_id: str, candidate: str, rows: str) -> PublicationReceipt:
        return require_publication(self._owner.publish_swap(self._root, self._generation, job_id, candidate, rows, utc_now()), candidate)

    def release(self) -> ActiveFenceReceipt:
        return _receipt(self._owner.release(), self._generation, held=False)


class NativeGenerationLifecycle:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        diagnostic = "native memory generation lifecycle contract unavailable"
        self._factory = bind_native_factory(
            lambda: ((declared.MEMORY_GENERATION_LIFECYCLE_ENABLED,), declared.GenerationFenceOwner), (3,), diagnostic)
        self._seal = bind_native_factory(
            lambda: ((declared.MEMORY_GENERATION_LIFECYCLE_ENABLED,), declared.seal_memory_generation), (3,), diagnostic)

    def acquire(self, root: Path, generation: str) -> NativeGenerationFenceToken:
        return NativeGenerationFenceToken(self._factory(1), root, generation)

    def seal(self, root: Path, generation: str) -> GenerationReceipt:
        return require_receipt(self._seal(str(root.resolve()), generation), generation, GenerationExtent.NOT_APPLIED)
