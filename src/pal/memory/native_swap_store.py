"""Typed Portal receipts for native memory generation job persistence."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum, StrEnum
import json
import sqlite3
from pathlib import Path
from typing import Any, Protocol, cast

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory
from pal.memory.swap_state import SwapEvent, SwapFacts, SwapLaunch, SwapPhase


class SwapOperation(IntEnum):
    INITIALIZE = 0
    CREATE = 1
    SAVE = 2
    LOAD = 3
    PENDING = 4
    RESERVE = 5
    ADVANCE = 6
    PUBLISH = 7
    PAUSE = 8
    LAUNCH_PREPARE = 9
    LAUNCH_CLAIM = 10
    INDEX_STEP = 11


class SwapStage(IntEnum):
    COMPLETE = 0
    INPUT = 1
    OPEN = 2
    BEGIN = 3
    SCHEMA = 4
    READ = 5
    STALE = 6
    GUARD = 7
    CANDIDATE = 8
    WRITE = 9
    ARCHIVE = 10
    COMMIT = 11
    CLEANUP = 12


class SwapExtent(IntEnum):
    NOT_APPLIED = 0
    COMMITTED = 1
    UNKNOWN = 2


@dataclass(frozen=True, slots=True)
class SwapReceipt:
    stage: SwapStage
    system: int
    sqlite: int
    cleanup: int
    extent: SwapExtent
    jobs: tuple[str, ...]


@dataclass(frozen=True, slots=True)
class NativeLaunchPlan:
    action: SwapLaunch
    job_json: str
    head: str
    needs_source: bool


class IndexAction(StrEnum):
    STOP = "stop"
    BATCH = "batch"
    FINISH = "finish"
    FAILURE = "failure"


@dataclass(frozen=True, slots=True)
class NativeIndexStep:
    action: IndexAction
    job_json: str
    generation: str
    provider: str
    error: str


class NativeSwapStoreError(RuntimeError):
    def __init__(self, receipt: SwapReceipt, *, diagnostic: str | None = None) -> None:
        self.receipt = receipt
        super().__init__((diagnostic + "; " if diagnostic else "") + f"native memory swap refused at {receipt.stage.name.lower()} "
                         f"(system={receipt.system}, sqlite={receipt.sqlite}, cleanup={receipt.cleanup}, "
                         f"extent={receipt.extent.name.lower()})")


class _Module(Protocol):
    MEMORY_SWAP_STORE_ENABLED: int
    def memory_swap_store(self, root: str, operation: int, payload: str, stamp: str,
                          event: int, facts: int) -> tuple[int, int, int, int, int, tuple[str, ...]]: ...
    def memory_swap_policy(self, operation: int, phase: int, mask: int) -> int: ...


def _mask(facts: SwapFacts) -> int:
    return (int(facts.source_current) | int(facts.caught_up) << 1 | int(facts.fenced) << 2
            | int(facts.published) << 3 | int(facts.indexed) << 4)


class NativeMemorySwapStore:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        diagnostic = "native memory swap store contract unavailable"
        self._call = bind_native_factory(
            lambda: ((declared.MEMORY_SWAP_STORE_ENABLED,), declared.memory_swap_store), (4,), diagnostic)
        self._policy = bind_native_factory(
            lambda: ((declared.MEMORY_SWAP_STORE_ENABLED,), declared.memory_swap_policy), (4,), diagnostic)

    def perform(self, root: Path, operation: SwapOperation, payload: str = "", *,
                event: SwapEvent = SwapEvent.SNAPSHOT, facts: SwapFacts = SwapFacts()) -> tuple[dict[str, Any], ...]:
        # The durable store derives source/current and published from its
        # catalogue snapshot; these are provider-owned observations only.
        provider_facts = int(facts.caught_up) | int(facts.fenced) << 1 | int(facts.indexed) << 2
        stage, system, sqlite, cleanup, extent, jobs = self._call(
            str(root.resolve()), int(operation), payload, utc_now(), tuple(SwapEvent).index(event), provider_facts)
        receipt = SwapReceipt(SwapStage(stage), system, sqlite, cleanup, SwapExtent(extent), jobs)
        read = operation in (SwapOperation.LOAD, SwapOperation.PENDING)
        if operation in (SwapOperation.LOAD, SwapOperation.PAUSE) and receipt.stage is SwapStage.READ and sqlite == sqlite3.SQLITE_NOTFOUND and not system and not cleanup:
            raise ValueError(f"Unknown memory swap job: {payload}")
        accepted_extent = (SwapExtent.NOT_APPLIED, SwapExtent.COMMITTED) if operation in (SwapOperation.INITIALIZE, SwapOperation.PAUSE, SwapOperation.LAUNCH_PREPARE, SwapOperation.LAUNCH_CLAIM, SwapOperation.INDEX_STEP) else (
            SwapExtent.NOT_APPLIED if read else SwapExtent.COMMITTED,)
        if (receipt.stage is not SwapStage.COMPLETE or system or sqlite or cleanup
                or receipt.extent not in accepted_extent):
            raise NativeSwapStoreError(receipt)
        if operation is not SwapOperation.PENDING and len(jobs) != (0 if operation is SwapOperation.INITIALIZE else 1):
            raise NativeSwapStoreError(receipt)
        return tuple(cast(dict[str, Any], json.loads(job)) for job in jobs)

    @staticmethod
    def _launch_plan(value: dict[str, Any]) -> NativeLaunchPlan:
        if (set(value) != {"action", "job_json", "head", "needs_source"}
                or not isinstance(value["job_json"], str) or not isinstance(value["head"], str)
                or type(value["needs_source"]) is not bool):
            raise RuntimeError("native memory launch receipt invalid")
        return NativeLaunchPlan(SwapLaunch(value["action"]), value["job_json"], value["head"], value["needs_source"])

    def prepare_launch(self, root: Path, job_id: str, *, resume: bool) -> NativeLaunchPlan:
        return self._launch_plan(self.perform(root, SwapOperation.LAUNCH_PREPARE,
            json.dumps({"job_id": job_id, "resume": resume}))[0])

    def claim_launch(self, root: Path, job_id: str, plan: NativeLaunchPlan, *, resume: bool,
                     target_provider: str, profile: dict[str, str | None]) -> NativeLaunchPlan:
        try:
            receipt = self._launch_plan(self.perform(root, SwapOperation.LAUNCH_CLAIM, json.dumps({
                "job_id": job_id, "resume": resume, "head": plan.head, "job_json": plan.job_json,
                "target_provider": target_provider, "profile": profile,
            }, ensure_ascii=False))[0])
        except NativeSwapStoreError as error:
            if error.receipt.stage is SwapStage.GUARD and error.receipt.sqlite == sqlite3.SQLITE_MISMATCH:
                raise NativeSwapStoreError(error.receipt, diagnostic="Migration target embedding identity changed; restore its declared configuration before resuming") from error
            raise
        if receipt.action is not SwapLaunch.RUN or receipt.head != plan.head or receipt.needs_source != plan.needs_source:
            raise RuntimeError("native memory launch claim binding changed")
        return receipt

    def index_step(self, root: Path, job_id: str, *, previous: NativeIndexStep | None = None,
                   batch: dict[str, object] | None = None) -> NativeIndexStep:
        report = None
        if batch is not None:
            if previous is None or previous.action is not IndexAction.BATCH:
                raise RuntimeError("native index batch has no admission")
            # The provider owns these physical observations, not the
            # continuation. Refuse malformed counts rather than guessing.
            pending = batch.get("pending")
            refreshed = batch.get("refreshed", 0)
            read_only = batch.get("read_only", False)
            error = batch.get("last_embedding_error") or ""
            if (type(pending) is not int or not 0 <= pending < 2**64
                    or type(refreshed) is not int or not 0 <= refreshed < 2**64
                    or type(read_only) is not bool or not isinstance(error, str)):
                raise RuntimeError("memory provider returned an invalid index batch receipt")
            report = {"pending": pending, "refreshed": refreshed, "read_only": read_only, "error": error}
        elif previous is not None:
            raise RuntimeError("native index admission requires a batch receipt")
        value = self.perform(root, SwapOperation.INDEX_STEP, json.dumps({"job_id": job_id,
            "job_json": previous.job_json if previous else "", "report": report}, ensure_ascii=False))[0]
        if (set(value) != {"action", "job_json", "generation", "provider", "error"}
                or any(not isinstance(value[key], str) for key in ("job_json", "generation", "provider", "error"))):
            raise RuntimeError("native memory index receipt invalid")
        step = NativeIndexStep(IndexAction(value["action"]), value["job_json"], value["generation"], value["provider"], value["error"])
        if bool(step.error) != (step.action is IndexAction.FAILURE):
            raise RuntimeError("native memory index error receipt invalid")
        return step

    def can_publish(self, phase: SwapPhase, facts: SwapFacts) -> bool:
        result = self._policy(0, tuple(SwapPhase).index(phase), _mask(facts))
        if result not in (0, 1):
            raise RuntimeError("native swap publication policy returned an invalid receipt")
        return bool(result)

    def launch(self, phase: SwapPhase, facts: SwapFacts, *, paused: bool) -> SwapLaunch:
        result = self._policy(1, tuple(SwapPhase).index(phase), _mask(facts) | int(paused) << 5)
        if not 0 <= result < len(SwapLaunch):
            raise RuntimeError("native swap launch policy returned an invalid receipt")
        return tuple(SwapLaunch)[result]
