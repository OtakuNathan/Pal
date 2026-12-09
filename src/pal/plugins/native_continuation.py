"""Exact receipt transport for native plugin lifecycle continuations.

A missing conversion receipt is reconciled by identity, never by replaying
the physical effect. This adapter owns no lifecycle decision or phase.
"""
from __future__ import annotations

from contextlib import contextmanager
from itertools import count
from typing import Callable, Generic, Iterator, Protocol, TypeVar
import logging


B = TypeVar("B", contravariant=True)
P = TypeVar("P", contravariant=True)
Wire = tuple[int, int, int, int, str, int, int | str | tuple[int, bool, bool, int] | tuple[int, int, int, tuple[str, ...]] | tuple[int, tuple[str, ...]], str]
W = TypeVar("W", bound=Wire, covariant=True)


class ContinuationOwner(Protocol[B, P, W]):
    def begin(self, value: B) -> W: ...
    def settle(self, value: tuple[int, int, int, str, P]) -> W: ...
    def lookup(self, correlation: int) -> W: ...
    def observe(self, ticket: int) -> W: ...
    def close(self, ticket: int) -> int: ...
    def active(self) -> int: ...


class Identity(Protocol):
    @property
    def ticket(self) -> int: ...
    @property
    def sequence(self) -> int: ...
    @property
    def action(self) -> int: ...
    @property
    def target(self) -> str: ...


Begin = TypeVar("Begin")
Payload = TypeVar("Payload")
Receipt = TypeVar("Receipt", bound=Wire)
Step = TypeVar("Step", bound=Identity)


class ExactContinuation(Generic[Begin, Payload, Receipt, Step]):
    def __init__(self, owner: ContinuationOwner[Begin, Payload, Receipt],
                 decode: Callable[[Receipt], Step], label: str) -> None:
        self._owner = owner
        self._decode = decode
        self._label = label
        if owner.active() != 0:
            raise RuntimeError(f"{label} initial owner not empty")
        self._correlations = count(1)
        self._unconfirmed = False

    def _begin(self, command: Callable[[int], Begin]) -> Step:
        if self._unconfirmed:
            raise RuntimeError(f"{self._label} admission remains unconfirmed")
        correlation = next(self._correlations)
        try:
            return self._decode(self._owner.begin(command(correlation)))
        except Exception as primary:
            try:
                raw = self._owner.lookup(correlation)
                if raw[0] == 0:
                    recovered = self._decode(raw)
                    if not recovered.ticket:
                        raise RuntimeError(f"{self._label} correlation lacks a ticket")
            except Exception as recovery:
                self._unconfirmed = True
                primary.add_note(f"{self._label} admission observation failed: {recovery}")
                raise primary
            if raw[0] != 0 or not raw[1]:
                if raw[0] != 2:
                    self._unconfirmed = True
                raise
            logging.getLogger(__name__).warning("Recovered exact %s admission receipt", self._label)
            return recovered

    def settle(self, step: Step, payload: Payload) -> Step:
        try:
            result = self._decode(self._owner.settle((step.ticket, step.sequence, int(step.action), step.target, payload)))
        except Exception as primary:
            try:
                raw = self._owner.observe(step.ticket)
            except Exception as recovery:
                primary.add_note(f"{self._label} continuation observation failed: {recovery}")
                raise primary
            if raw[0] or raw[1] != step.ticket or raw[2] != step.sequence + 1:
                raise
            logging.getLogger(__name__).warning("Recovered exact %s continuation receipt", self._label)
            result = self._decode(raw)
        if result.ticket != step.ticket or result.sequence != step.sequence + 1:
            raise RuntimeError(f"{self._label} continuation identity changed")
        return result

    def _close(self, ticket: int) -> None:
        try:
            code = self._owner.close(ticket)
        except Exception as primary:
            try:
                observed = self._owner.observe(ticket)
            except Exception as recovery:
                self._unconfirmed = True
                primary.add_note(f"{self._label} close observation failed: {recovery}")
                raise primary
            if observed[0] != 2:
                self._unconfirmed = True
                raise
            logging.getLogger(__name__).warning("Recovered exact %s close receipt", self._label)
            return
        if code:
            self._unconfirmed = True
            raise RuntimeError(f"{self._label} close refused (code={code})")

    @contextmanager
    def _attempt(self, command: Callable[[int], Begin]) -> Iterator[Step]:
        step = self._begin(command)
        try:
            yield step
        except BaseException as primary:
            if step.ticket:
                try:
                    self._close(step.ticket)
                except BaseException as cleanup:
                    primary.add_note(f"{self._label} cleanup failed: {cleanup}")
            raise
        else:
            if step.ticket:
                self._close(step.ticket)
