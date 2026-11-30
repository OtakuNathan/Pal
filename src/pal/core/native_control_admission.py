"""Owner-loop reference registry for FF-owned exclusive control leases."""
from __future__ import annotations

import asyncio
from dataclasses import dataclass
from typing import Any, Callable, Literal, Mapping, Protocol


ControlWorkKind = Literal["idle_operation", "context_change", "memory_maintenance", "reset", "temporary_turn"]


@dataclass(frozen=True)
class NativeControlLease:
    reference: str
    kind: ControlWorkKind


@dataclass(frozen=True)
class NativeControlDecision:
    lease: NativeControlLease | None
    reason: str = ""


class NativeControlTransport(Protocol):
    def claim_control(self, reference: str, kind: str, origin_attempt: str) -> str: ...
    def release_control(self, reference: str, kind: str) -> str: ...
    def withdraw_control_claim(self, reference: str) -> bool: ...
    def release_reset(self, reference: str, committed: bool) -> str: ...


class NativeControlAdmission:
    """No admission decisions on the Python side; retain and settle receipts."""

    def __init__(self, transport: NativeControlTransport, loop: asyncio.AbstractEventLoop,
                 origin_attempt: Callable[[], str]) -> None:
        self.transport = transport
        self.loop = loop
        self.origin_attempt = origin_attempt
        self._serial = 0
        self._claims: dict[NativeControlLease, asyncio.Future[NativeControlDecision]] = {}
        self._leases: set[NativeControlLease] = set()
        self._releases: dict[NativeControlLease, asyncio.Future[bool]] = {}
        self._withdrawals: set[asyncio.Task[bool]] = set()

    async def claim(self, kind: ControlWorkKind) -> NativeControlDecision:
        self._serial += 1
        if self._serial >= 1 << 64:
            raise RuntimeError("native control identities exhausted")
        owner = NativeControlLease(str(self._serial), kind)
        receipt: asyncio.Future[NativeControlDecision] = self.loop.create_future()
        self._claims[owner] = receipt
        try:
            result = self.transport.claim_control(owner.reference, owner.kind, self.origin_attempt())
        except BaseException:
            del self._claims[owner]
            raise
        if result != "queued":
            del self._claims[owner]
            if result == "invalid":
                raise ValueError("native control rejected its claim identity")
            return NativeControlDecision(None, result)
        try:
            return await asyncio.shield(receipt)
        except asyncio.CancelledError:
            # The lease may already have crossed. Never abandon it simply
            # because the original Python caller stopped waiting.
            receipt.add_done_callback(self._withdraw_claim)
            if kind == "reset":
                self.transport.withdraw_control_claim(owner.reference)
            raise

    def _withdraw_claim(self, receipt: asyncio.Future[NativeControlDecision]) -> None:
        lease = receipt.result().lease
        if lease is None:
            return
        task = self.loop.create_task(self.release(lease), name=f"native.control.withdraw:{lease.reference}")
        self._withdrawals.add(task)
        task.add_done_callback(self._withdraw_done)

    def _withdraw_done(self, task: asyncio.Task[bool]) -> None:
        self._withdrawals.discard(task)
        try:
            if not task.result():
                raise RuntimeError("native cancelled claim could not release its acquired lease")
        except (Exception, asyncio.CancelledError) as error:
            self.loop.call_exception_handler({"message": "native control claim withdrawal failed", "exception": error})

    async def release(self, owner: NativeControlLease, *, reset_committed: bool = False) -> bool:
        if owner not in self._leases:
            return False
        existing = self._releases.get(owner)
        if existing is not None:
            return await asyncio.shield(existing)
        receipt: asyncio.Future[bool] = self.loop.create_future()
        self._releases[owner] = receipt
        try:
            if owner.kind == "reset":
                result = self.transport.release_reset(owner.reference, reset_committed)
            else:
                if reset_committed:
                    raise ValueError("only a reset lease can commit reset")
                result = self.transport.release_control(owner.reference, owner.kind)
        except BaseException:
            del self._releases[owner]
            raise
        if result != "queued":
            del self._releases[owner]
            raise RuntimeError(f"native control release rejected a live lease: {result}")
        return await asyncio.shield(receipt)

    def receive(self, notice: Mapping[str, Any]) -> None:
        raw = notice["owner"]
        owner = NativeControlLease(raw["reference"], raw["kind"])
        status = notice["status"]
        if notice["type"] == "control_claim":
            future = self._claims.pop(owner)
            if status == "claimed":
                self._leases.add(owner)
                future.set_result(NativeControlDecision(owner))
            elif status == "refused":
                future.set_result(NativeControlDecision(None, notice["reason"]))
            else:
                raise ValueError(f"unknown control claim disposition {status!r}")
        else:
            release_receipt = self._releases.pop(owner)
            if status == "released":
                self._leases.remove(owner)
                release_receipt.set_result(True)
            elif status == "stale":
                # Exact native refusal cannot clear a successor. A correctly
                # registered owner never expects this status for a live lease.
                self._leases.discard(owner)
                release_receipt.set_result(False)
            else:
                raise ValueError(f"unknown control release disposition {status!r}")

    @property
    def pending(self) -> bool:
        return bool(self._claims or self._leases or self._releases)

    async def join(self) -> None:
        if self.pending:
            raise RuntimeError("native exclusive control receipts did not settle before join")
        if self._withdrawals:
            await asyncio.gather(*tuple(self._withdrawals))
