"""Typed adapter for an exact generation's Native cleanup owner."""
from __future__ import annotations

import logging
from enum import IntEnum
from typing import Protocol

CleanupReceipt = tuple[int, int, bool, bool, tuple[str, ...]]


class CleanupEvent(IntEnum):
    BEGIN = 0
    FAILURE = 1
    RELEASE = 2


class CleanupOwner(Protocol):
    def observe(self) -> CleanupReceipt: ...
    def apply(self, command: tuple[int, tuple[str, ...], bool]) -> CleanupReceipt: ...


class NativeGenerationCleanup:
    """No mirrored mutable phase; a retained old generation can read its terminal facts."""

    def __init__(self, owner: CleanupOwner) -> None:
        self._owner = owner
        if self._checked(owner.observe()) != (0, 0, False, False, ()):
            raise RuntimeError("native plugin cleanup initial receipt mismatch")

    @staticmethod
    def _checked(receipt: CleanupReceipt) -> CleanupReceipt:
        code, phase, started, released, errors = receipt
        if code:
            raise RuntimeError(f"native plugin cleanup refused (code={code})")
        if (type(phase) is not int or phase not in (0, 1, 2, 3)
                or type(started) is not bool or type(released) is not bool
                or started != (phase in (1, 3)) or released != (phase in (2, 3))
                or type(errors) is not tuple or (errors and not started)
                or any(type(error) is not str for error in errors)):
            raise RuntimeError("native plugin cleanup receipt mismatch")
        return receipt

    @property
    def started(self) -> bool:
        return self._checked(self._owner.observe())[2]

    @property
    def errors(self) -> tuple[str, ...]:
        return self._checked(self._owner.observe())[4]

    @property
    def released(self) -> bool:
        return self._checked(self._owner.observe())[3]

    @staticmethod
    def _matches(receipt: CleanupReceipt, event: CleanupEvent, errors: tuple[str, ...]) -> bool:
        if event == CleanupEvent.RELEASE:
            return receipt[3]
        return receipt[2] and not receipt[3] and (event != CleanupEvent.FAILURE or receipt[4] == errors)

    def _apply(self, event: CleanupEvent, errors: tuple[str, ...] = ()) -> None:
        try:
            receipt = self._owner.apply((int(event), errors, event == CleanupEvent.RELEASE))
        except Exception as primary:
            # These are value-only state operations: an exact observation can
            # recover the effect without replaying any external callback.
            try:
                receipt = self._checked(self._owner.observe())
            except Exception as recovery:
                primary.add_note(f"native plugin cleanup observation failed: {recovery}")
                raise primary
            if not self._matches(receipt, event, errors):
                raise
            logging.getLogger(__name__).warning("Recovered exact native plugin cleanup receipt")
        if not self._matches(self._checked(receipt), event, errors):
            raise RuntimeError("native plugin cleanup effect receipt mismatch")

    def begin(self) -> None:
        self._apply(CleanupEvent.BEGIN)

    def fail(self, errors: tuple[str, ...]) -> None:
        self._apply(CleanupEvent.FAILURE, errors)

    def release(self) -> None:
        self._apply(CleanupEvent.RELEASE)
