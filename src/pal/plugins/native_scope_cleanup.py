"""Native LIFO cleanup authority; opaque callbacks and futures stay in Python."""
from __future__ import annotations

import asyncio
from collections.abc import Sequence, Iterator
from dataclasses import dataclass
from enum import IntEnum
import inspect
from itertools import count
import logging
from typing import Any, Callable, Protocol, overload

from pal.shared.diagnostics import exception_report


class State(IntEnum):
    READY = 0
    INVOKING = 1
    WAITING = 2
    CHECKING = 3
    DONE = 4


class Outcome(IntEnum):
    SUCCESS = 0
    FAILURE = 1
    PENDING = 2


Cleanup = Callable[[], Any]
WireSlot = tuple[int, int, int, int, int, str]
Claim = tuple[int, int, int]
Settlement = tuple[int, int, int, int, str]


class ScopeCleanupOwner(Protocol):
    def head(self) -> WireSlot: ...
    def lookup(self, token: int) -> WireSlot: ...
    def read(self) -> tuple[int, tuple[int, ...]]: ...
    def push(self, token: int) -> WireSlot: ...
    def begin(self, claim: Claim) -> WireSlot: ...
    def settle(self, settlement: Settlement) -> WireSlot: ...
    def settlement(self, claim: Claim) -> WireSlot: ...


@dataclass(frozen=True, slots=True)
class Slot:
    ticket: int
    token: int
    sequence: int
    state: State
    diagnostic: str

    @property
    def claim(self) -> Claim:
        return self.ticket, self.token, self.sequence


class NativeScopeCleanup(Sequence[Cleanup]):
    """Native owns order, exact operation identity and pending/ready state."""

    def __init__(self, owner: ScopeCleanupOwner) -> None:
        self._owner = owner
        if owner.read() != (0, ()):
            raise RuntimeError("native scope cleanup initial roster mismatch")
        self._payloads: dict[int, Cleanup] = {}
        self._pending: dict[int, asyncio.Future[Any]] = {}
        self._tokens = count(1)
        self._unconfirmed = False

    def _ready(self) -> None:
        if self._unconfirmed:
            raise RuntimeError("native scope cleanup receipt remains unconfirmed")

    @staticmethod
    def _checked(raw: WireSlot) -> Slot:
        code, ticket, token, seq, state, diagnostic = raw
        if code:
            raise RuntimeError(f"native scope cleanup refused (code={code})")
        if (ticket < 0 or token < 0 or seq < 0 or bool(ticket) != bool(token)
                or not 0 <= state <= 4 or (not ticket and (seq or state or diagnostic))):
            raise RuntimeError("native scope cleanup receipt mismatch")
        return Slot(ticket, token, seq, State(state), diagnostic)

    def _snapshot(self) -> tuple[Cleanup, ...]:
        self._ready()
        code, tokens = self._owner.read()
        if code or len(tokens) != len(set(tokens)):
            raise RuntimeError("native scope cleanup roster mismatch")
        try:
            return tuple(self._payloads[token] for token in tokens)
        except KeyError as failure:
            raise RuntimeError("native scope cleanup callback binding missing") from failure

    def __len__(self) -> int:
        return len(self._snapshot())

    @overload
    def __getitem__(self, index: int) -> Cleanup: ...
    @overload
    def __getitem__(self, index: slice) -> Sequence[Cleanup]: ...
    def __getitem__(self, index: int | slice) -> Cleanup | Sequence[Cleanup]:
        return self._snapshot()[index]

    def __iter__(self) -> Iterator[Cleanup]:
        return iter(self._snapshot())

    def register(self, cleanup: Cleanup) -> None:
        self._ready()
        token = next(self._tokens)
        self._payloads[token] = cleanup
        try:
            receipt = self._checked(self._owner.push(token))
            if receipt.token != token or not receipt.ticket or receipt.sequence or receipt.state is not State.READY:
                raise RuntimeError("native scope cleanup registration mismatch")
        except Exception as primary:
            try:
                receipt = self._checked(self._owner.lookup(token))
            except Exception as recovery:
                self._unconfirmed = True
                primary.add_note(f"native scope cleanup registration observation failed: {recovery}")
                raise primary
            if not receipt.ticket:
                self._payloads.pop(token)
                raise
            if receipt.token != token or receipt.sequence or receipt.state is not State.READY:
                self._unconfirmed = True
                raise
            logging.getLogger(__name__).warning("Recovered exact native scope cleanup registration")

    def _begin(self, previous: Slot) -> Slot:
        expected = State.CHECKING if previous.state is State.WAITING else State.INVOKING
        def checked(raw: WireSlot) -> Slot:
            slot = self._checked(raw)
            if slot.claim != (previous.ticket, previous.token, previous.sequence + 1) or slot.state is not expected:
                raise RuntimeError("native scope cleanup claim mismatch")
            return slot
        try:
            return checked(self._owner.begin(previous.claim))
        except Exception as primary:
            try:
                current = self._checked(self._owner.head())
            except Exception as recovery:
                self._unconfirmed = True
                primary.add_note(f"native scope cleanup claim observation failed: {recovery}")
                raise primary
            if current.claim != (previous.ticket, previous.token, previous.sequence + 1) or current.state is not expected:
                if current != previous:
                    self._unconfirmed = True
                raise
            logging.getLogger(__name__).warning("Recovered exact native scope cleanup claim")
            return current

    def _settle(self, slot: Slot, outcome: Outcome, diagnostic: str) -> Slot:
        expected = (State.DONE, State.READY, State.WAITING)[outcome]
        def checked(raw: WireSlot) -> Slot:
            result = self._checked(raw)
            if result.claim != slot.claim or result.state is not expected or result.diagnostic != diagnostic:
                raise RuntimeError("native scope cleanup settlement mismatch")
            return result
        try:
            return checked(self._owner.settle((*slot.claim, int(outcome), diagnostic)))
        except Exception as primary:
            try:
                observed = checked(self._owner.settlement(slot.claim))
            except Exception as recovery:
                self._unconfirmed = True
                primary.add_note(f"native scope cleanup settlement observation failed: {recovery}")
                raise primary
            logging.getLogger(__name__).warning("Recovered exact native scope cleanup settlement")
            return observed

    def close(self, run_awaitable: Callable[[Any], Any]) -> list[str]:
        self._ready()
        while True:
            previous = self._checked(self._owner.head())
            if not previous.ticket:
                if self._payloads or self._pending:
                    raise RuntimeError("native scope cleanup empty roster retained bindings")
                return []
            if previous.state not in (State.READY, State.WAITING):
                return [exception_report(RuntimeError("plugin cleanup callback already in progress"))]
            callback = self._payloads.get(previous.token)
            if callback is None:
                raise RuntimeError("native scope cleanup callback binding missing")
            if (previous.state is State.WAITING) != (previous.token in self._pending):
                raise RuntimeError("native scope cleanup pending binding mismatch")
            slot = self._begin(previous)
            outcome = Outcome.SUCCESS
            diagnostic = ""
            try:
                result = self._pending[slot.token] if slot.state is State.CHECKING else callback()
                if asyncio.isfuture(result):
                    self._pending[slot.token] = result
                    if not result.done():
                        outcome = Outcome.PENDING
                        diagnostic = exception_report(RuntimeError("plugin cleanup task remains pending; retry after it settles"))
                    else:
                        result.result()
                elif inspect.isawaitable(result):
                    run_awaitable(result)
            except (Exception, asyncio.CancelledError) as failure:
                outcome = Outcome.FAILURE
                diagnostic = exception_report(failure)
            # Native must acknowledge the exact completion before any
            # opaque callback/future binding is released.
            settled = self._settle(slot, outcome, diagnostic)
            if settled.state is not State.WAITING:
                self._pending.pop(slot.token, None)
            if settled.state is State.DONE:
                del self._payloads[slot.token]
            else:
                return [settled.diagnostic]
