"""Typed local catalogue retention and unique read-lease receipts."""
from __future__ import annotations

import sqlite3
from dataclasses import dataclass
from enum import IntEnum
from pathlib import Path
from typing import Protocol, cast

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory


class Stage(IntEnum):
    COMPLETE = 0
    INPUT = 1
    OPEN = 2
    BEGIN = 3
    READ = 4
    RETIRED = 5
    WRITE = 6
    COMMIT = 7
    LEASE = 8
    REMOVE = 9
    CLEANUP = 10


class Extent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


@dataclass(frozen=True, slots=True)
class PinReceipt:
    stage: Stage
    system: int
    sqlite: int
    cleanup: int
    extent: Extent
    generation: str


@dataclass(frozen=True, slots=True)
class RoleBindingReceipt:
    stage: Stage
    system: int
    sqlite: int
    cleanup: int
    extent: Extent
    generation: str
    provider: str


@dataclass(frozen=True, slots=True)
class CollectReceipt:
    stage: Stage
    system: int
    sqlite: int
    cleanup: int
    extent: Extent
    collected: tuple[str, ...]
    removed: tuple[str, ...]
    partial: str


class NativeGenerationRetentionError(RuntimeError):
    def __init__(self, receipt: PinReceipt | CollectReceipt | RoleBindingReceipt) -> None:
        self.receipt = receipt
        super().__init__(f"native memory generation retention refused at {receipt.stage.name.lower()} "
                         f"(system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"extent={receipt.extent.name.lower()})")


class RetiredGenerationPin(NativeGenerationRetentionError):
    def __init__(self, receipt: PinReceipt) -> None:
        super().__init__(receipt)
        self.args = ("released workflow cannot reacquire its memory generation",)


class MissingGenerationPin(NativeGenerationRetentionError):
    def __init__(self, receipt: PinReceipt) -> None:
        super().__init__(receipt)
        self.args = ("logical workflow has no live memory generation pin",)


_PinWire = tuple[int, int, int, int, int, str]
_RoleBindingWire = tuple[int, int, int, int, int, str, str]
_CollectWire = tuple[int, int, int, int, int, tuple[str, ...], tuple[str, ...], str]


class _Owner(Protocol):
    def acquire(self, root: str, workflow: str) -> _PinWire: ...
    def release(self) -> _PinWire: ...


class _RoleBindingModule(Protocol):
    ROLE_MEMORY_BINDING_ENABLED: int
    def read_role_memory_binding(self, root: str, workflow: str) -> _RoleBindingWire: ...


class NativeRoleMemoryBinding:
    """One read-only snapshot of the live pin and retained provider."""

    def __init__(self, module: object) -> None:
        declared = cast(_RoleBindingModule, module)
        self._read = bind_native_factory(
            lambda: ((declared.ROLE_MEMORY_BINDING_ENABLED,), declared.read_role_memory_binding),
            (1,), "native role memory binding contract unavailable")

    def observe(self, root: Path, workflow: str) -> RoleBindingReceipt:
        stage, system, code, cleanup, extent, generation, provider = self._read(str(root.resolve()), workflow)
        receipt = RoleBindingReceipt(Stage(stage), system, code, cleanup, Extent(extent), generation, provider)
        if (receipt.stage is not Stage.COMPLETE or system or code or cleanup
                or receipt.extent is not Extent.NOT_APPLIED or not generation or not provider):
            raise NativeGenerationRetentionError(receipt)
        return receipt


class _Module(Protocol):
    MEMORY_GENERATION_RETENTION_ENABLED: int
    def memory_generation_pin(self, root: str, operation: int, workflow: str, managed: bool, stamp: str) -> _PinWire: ...
    def collect_memory_generations(self, root: str, cutoff: int) -> _CollectWire: ...
    def GenerationReadLease(self, version: int) -> _Owner: ...


def _pin_receipt(raw: _PinWire, extent: Extent, *, identity: bool = True, missing: bool = False) -> PinReceipt:
    stage, system, code, cleanup, applied, generation = raw
    receipt = PinReceipt(Stage(stage), system, code, cleanup, Extent(applied), generation)
    if extent is Extent.COMMITTED and receipt.stage is Stage.RETIRED and not cleanup and receipt.extent is Extent.NOT_APPLIED:
        raise RetiredGenerationPin(receipt)
    if (missing and receipt.stage is Stage.READ and code == sqlite3.SQLITE_NOTFOUND
            and not cleanup and receipt.extent is Extent.NOT_APPLIED):
        raise MissingGenerationPin(receipt)
    if (receipt.stage is not Stage.COMPLETE or system or code or cleanup
            or receipt.extent is not extent or bool(generation) != identity):
        raise NativeGenerationRetentionError(receipt)
    return receipt


class NativeReadLeaseToken:
    def __init__(self, owner: _Owner, root: Path, workflow: str) -> None:
        self._owner = owner
        try:
            self.generation = _pin_receipt(owner.acquire(str(root.resolve()), workflow), Extent.NOT_APPLIED, missing=True).generation
        except BaseException:
            del self._owner
            del owner
            raise

    def release(self) -> None:
        receipt = _pin_receipt(self._owner.release(), Extent.NOT_APPLIED)
        if receipt.generation != self.generation:
            raise NativeGenerationRetentionError(receipt)


class NativeGenerationRetention:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        diagnostic = "native memory generation retention contract unavailable"
        self._pin = bind_native_factory(
            lambda: ((declared.MEMORY_GENERATION_RETENTION_ENABLED,), declared.memory_generation_pin), (1,), diagnostic)
        self._collect = bind_native_factory(
            lambda: ((declared.MEMORY_GENERATION_RETENTION_ENABLED,), declared.collect_memory_generations), (1,), diagnostic)
        self._lease = bind_native_factory(
            lambda: ((declared.MEMORY_GENERATION_RETENTION_ENABLED,), declared.GenerationReadLease), (1,), diagnostic)

    def pin(self, root: Path, workflow: str, *, managed: bool) -> str:
        return _pin_receipt(self._pin(str(root.resolve()), 0, workflow, managed, utc_now()), Extent.COMMITTED).generation

    def release(self, root: Path, workflow: str) -> None:
        _pin_receipt(self._pin(str(root.resolve()), 1, workflow, False, ""), Extent.COMMITTED, identity=False)

    def pinned(self, root: Path, workflow: str) -> str:
        return _pin_receipt(self._pin(str(root.resolve()), 2, workflow, False, ""), Extent.NOT_APPLIED, missing=True).generation

    def lease(self, root: Path, workflow: str) -> NativeReadLeaseToken:
        return NativeReadLeaseToken(self._lease(1), root, workflow)

    def collect(self, root: Path, cutoff: int) -> list[str]:
        stage, system, code, cleanup, applied, collected, removed, partial = self._collect(str(root.resolve()), cutoff)
        receipt = CollectReceipt(Stage(stage), system, code, cleanup, Extent(applied), collected, removed, partial)
        if (receipt.stage is not Stage.COMPLETE or system or code or cleanup or receipt.extent is not Extent.COMMITTED
                or partial or len(set(collected)) != len(collected) or not set(removed).issubset(collected)):
            raise NativeGenerationRetentionError(receipt)
        return list(collected)
