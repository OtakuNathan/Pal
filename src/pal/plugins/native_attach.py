"""Exact Native plugin attach continuation, with detached Python effect receipts."""
from __future__ import annotations

from contextlib import contextmanager
from dataclasses import dataclass
from enum import IntEnum
from itertools import count
import logging
from typing import Iterator, Protocol

from pal.shared import RuntimeStatus


class AttachAction(IntEnum):
    DONE = 0
    PROBE_DEPENDENCY = 1
    ATTACH_DEPENDENCY = 2
    BLOCKERS = 3
    ATTACH_SELF = 4
    LIST_RESTORE = 5
    PROBE_RESTORE = 6
    CLEAR_SUSPENSION = 7
    ATTACH_RESTORE = 8


class AttachUpdate(IntEnum):
    NONE = 0
    LOAD_FAILED = 1
    ATTACHED = 2


WireStep = tuple[int, int, int, int, str, int, int, str]
Begin = tuple[int, str, bool, bool, bool, tuple[str, ...]]
Payload = tuple[bool, bool, bool, bool] | tuple[bool, bool] | tuple[int, str] | tuple[str, ...] | bool
Settle = tuple[int, int, int, str, Payload]
_STATUSES = tuple(RuntimeStatus)


class AttachOwner(Protocol):
    def begin(self, value: Begin) -> WireStep: ...
    def settle(self, value: Settle) -> WireStep: ...
    def lookup(self, correlation: int) -> WireStep: ...
    def observe(self, ticket: int) -> WireStep: ...
    def close(self, ticket: int) -> int: ...
    def active(self) -> int: ...


@dataclass(frozen=True, slots=True)
class AttachStep:
    ticket: int
    sequence: int
    action: AttachAction
    target: str
    status: RuntimeStatus
    update: AttachUpdate
    diagnostic: str


def callback_receipt(status: str, detail: str = "") -> Payload:
    return _STATUSES.index(RuntimeStatus(status)), detail


class NativeAttachCoordinator:
    """C++ retains all continuation state. This adapter owns no recursion set."""

    def __init__(self, owner: AttachOwner) -> None:
        self._owner = owner
        if owner.active() != 0:
            raise RuntimeError("native plugin attach initial owner not empty")
        self._correlations = count(1)
        self._unconfirmed = False

    @staticmethod
    def _checked(raw: WireStep) -> AttachStep:
        code, ticket, seq, action, target, status, update, diagnostic = raw
        if code:
            raise RuntimeError(f"native plugin attach refused (code={code})")
        if (ticket < 0 or seq < 0 or bool(ticket) != bool(seq)
                or not 0 <= action <= 8 or not 0 <= status < len(_STATUSES)
                or not 0 <= update <= 2):
            raise RuntimeError("native plugin attach receipt mismatch")
        if action != AttachAction.DONE and (not ticket or status or update or diagnostic):
            raise RuntimeError("native plugin attach pending receipt mismatch")
        if action == AttachAction.DONE and (target or (not ticket and _STATUSES[status] not in (RuntimeStatus.ERROR, RuntimeStatus.NOT_FOUND))):
            raise RuntimeError("native plugin attach terminal receipt mismatch")
        return AttachStep(ticket, seq, AttachAction(action), target, _STATUSES[status], AttachUpdate(update), diagnostic)

    def _begin(self, plugin_id: str, rollback: bool, removal: bool,
               manifest: bool, dependencies: tuple[str, ...]) -> AttachStep:
        if self._unconfirmed:
            raise RuntimeError("native plugin attach admission remains unconfirmed")
        correlation = next(self._correlations)
        try:
            return self._checked(self._owner.begin((correlation, plugin_id, rollback, removal, manifest, dependencies)))
        except Exception as primary:
            # A lost begin receipt cannot consume another attempt for the
            # same name: the exact issued correlation must have a slot.
            try:
                raw = self._owner.lookup(correlation)
                if raw[0] == 0:
                    recovered = self._checked(raw)
                    if not recovered.ticket:
                        raise RuntimeError("native plugin attach correlation lacks a ticket")
            except Exception as recovery:
                self._unconfirmed = True
                primary.add_note(f"native plugin attach admission observation failed: {recovery}")
                raise primary
            if raw[0] != 0 or not raw[1]:
                if raw[0] != 2:
                    self._unconfirmed = True
                raise
            logging.getLogger(__name__).warning("Recovered exact native plugin attach admission receipt")
            return recovered

    def settle(self, step: AttachStep, payload: Payload) -> AttachStep:
        try:
            raw = self._owner.settle((step.ticket, step.sequence, int(step.action), step.target, payload))
            result = self._checked(raw)
        except Exception as primary:
            # The callback has already returned. Only a newer exact
            # continuation receipt can be recovered; never replay it.
            try:
                raw = self._owner.observe(step.ticket)
            except Exception as recovery:
                primary.add_note(f"native plugin attach continuation observation failed: {recovery}")
                raise primary
            if raw[0] or raw[1] != step.ticket or raw[2] != step.sequence + 1:
                raise
            logging.getLogger(__name__).warning("Recovered exact native plugin attach continuation receipt")
            result = self._checked(raw)
        if result.ticket != step.ticket or result.sequence != step.sequence + 1:
            raise RuntimeError("native plugin attach continuation identity changed")
        return result

    def _close(self, ticket: int) -> None:
        try:
            code = self._owner.close(ticket)
        except Exception as primary:
            try:
                observed = self._owner.observe(ticket)
            except Exception as recovery:
                self._unconfirmed = True
                primary.add_note(f"native plugin attach close observation failed: {recovery}")
                raise primary
            if observed[0] != 2:
                self._unconfirmed = True
                raise
            logging.getLogger(__name__).warning("Recovered exact native plugin attach close receipt")
            return
        if code:
            self._unconfirmed = True
            raise RuntimeError(f"native plugin attach close refused (code={code})")

    @contextmanager
    def attempt(self, plugin_id: str, rollback: bool, removal: bool,
                manifest: bool, dependencies: tuple[str, ...]) -> Iterator[AttachStep]:
        step = self._begin(plugin_id, rollback, removal, manifest, dependencies)
        try:
            yield step
        except BaseException as primary:
            if step.ticket:
                try:
                    self._close(step.ticket)
                except BaseException as cleanup:
                    primary.add_note(f"native plugin attach cleanup failed: {cleanup}")
            raise
        else:
            if step.ticket:
                self._close(step.ticket)
