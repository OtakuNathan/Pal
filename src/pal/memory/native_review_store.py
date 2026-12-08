"""Native review storage runner; only detached domain records cross Portal."""
from __future__ import annotations

import os
from contextlib import contextmanager
from threading import RLock
from typing import TYPE_CHECKING, Iterator, Protocol, cast

from pal.memory.review_store import ReviewRecord, ReviewTransaction

if TYPE_CHECKING:
    from pal.memory.storage import MemoryStorage


Status = tuple[int, int, int, int]
Row = tuple[str, str, str, str]
Receipt = tuple[Status, int, tuple[Row, ...]]
Command = (tuple[int] | tuple[int, int] | tuple[int, int, str] | tuple[int, int, bool]
           | tuple[int, int, str, str, str] | tuple[int, int, str, str, str, str])


class _Owner(Protocol):
    def status(self) -> Status: ...
    def apply(self, value: Command) -> Receipt: ...


class _Module(Protocol):
    MEMORY_REVIEW_STORE_ENABLED: int
    def MemoryReviewStore(self, value: tuple[bytes, bool, bool]) -> _Owner: ...


def _check(status: Status) -> None:
    code, sql, cleanup, extent = status
    if code == 6:
        raise PermissionError("memory catalog is read-only")
    if code:
        raise RuntimeError(f"native review store refused (code={code}, sqlite={sql}, cleanup={cleanup}, extent={extent})")


def _receipt(receipt: Receipt, ticket: int, *, expected_extent: int = 0) -> tuple[Row, ...]:
    status, actual, rows = receipt
    _check(status)
    if actual != ticket or status[3] != expected_extent:
        raise RuntimeError("native review transaction receipt mismatch")
    return rows


class _NativeTransaction:
    def __init__(self, owner: _Owner, ticket: int) -> None:
        self._owner: _Owner | None = owner
        self._ticket = ticket

    def invalidate(self) -> None:
        self._owner = None

    def _apply(self, command: Command) -> Receipt:
        owner = self._owner
        if owner is None:
            raise RuntimeError("native review transaction is closed")
        return owner.apply(command)

    def read(self, batch_id: str) -> ReviewRecord | None:
        receipt = self._apply((1, self._ticket, batch_id))
        status, ticket, rows = receipt
        if status == (4, 0, 0, 0) and ticket == self._ticket and not rows:
            return None
        rows = _receipt(receipt, self._ticket)
        if len(rows) != 1 or rows[0][0] != batch_id:
            raise RuntimeError("native review row receipt mismatch")
        return ReviewRecord(*rows[0])

    def list(self) -> tuple[ReviewRecord, ...]:
        rows = _receipt(self._apply((2, self._ticket)), self._ticket)
        return tuple(ReviewRecord(*row) for row in rows)

    def insert(self, row: ReviewRecord) -> None:
        if _receipt(self._apply((3, self._ticket, row.batch_id, row.source_hash, row.state_json, row.updated_at)),
                    self._ticket):
            raise RuntimeError("native review insert returned unexpected rows")

    def save(self, batch_id: str, state_json: str, updated_at: str) -> None:
        if _receipt(self._apply((4, self._ticket, batch_id, state_json, updated_at)), self._ticket):
            raise RuntimeError("native review update returned unexpected rows")


class NativeReviewStore:
    def __init__(self, owner: _Owner) -> None:
        _check(owner.status())
        self._owner: _Owner | None = owner
        # Only admission/reconciliation and close share this lock. No
        # domain operation or plugin callback runs under it.
        self._admission_lock = RLock()

    @staticmethod
    def _inspect(owner: _Owner) -> int:
        status, ticket, rows = owner.apply((6,))
        _check(status)
        if status[3] != 0 or rows:
            raise RuntimeError("native review inspection returned unexpected values")
        return ticket

    @staticmethod
    def _finish(owner: _Owner, ticket: int, commit: bool) -> None:
        rows = _receipt(owner.apply((5, ticket, commit)), ticket, expected_extent=1 if commit else 2)
        if rows:
            raise RuntimeError("native review settlement returned unexpected rows")

    @contextmanager
    def transaction(self) -> Iterator[ReviewTransaction]:
        with self._admission_lock:
            owner = self._owner
            if owner is None:
                raise RuntimeError("memory review store is closed")
            previous = self._inspect(owner)
            try:
                receipt = owner.apply((0,))
                status, ticket, rows = receipt
                _check(status)
                if not ticket or status[3] != 0 or rows:
                    raise RuntimeError("native review admission receipt mismatch")
            except BaseException as primary:
                # Nothing has run in the transaction. If the begin receipt
                # was lost, only an exact new admission may be abandoned.
                if not previous:
                    try:
                        pending = self._inspect(owner)
                        if pending:
                            self._finish(owner, pending, False)
                    except BaseException as cleanup:
                        primary.add_note(f"native review admission reconciliation failed: {cleanup}")
                raise
        transaction = _NativeTransaction(owner, ticket)
        try:
            yield transaction
        except BaseException as primary:
            try:
                self._finish(owner, ticket, False)
            except BaseException as cleanup:
                primary.add_note(f"native review rollback failed: {cleanup}")
            raise
        else:
            try:
                self._finish(owner, ticket, True)
            except BaseException as primary:
                # No domain callback may be replayed. Reconcile only the
                # local exact SQLite transaction if still outstanding.
                try:
                    if self._inspect(owner) == ticket:
                        self._finish(owner, ticket, False)
                except BaseException as cleanup:
                    primary.add_note(f"native review settlement reconciliation failed: {cleanup}")
                raise
        finally:
            transaction.invalidate()

    def close(self) -> None:
        with self._admission_lock:
            owner = self._owner
            if owner is None:
                return
            status, ticket, rows = owner.apply((6,))
            if ticket or rows:
                raise RuntimeError("native review store has an active transaction")
            if status[0] != 8:  # an already poisoned store owns no transaction
                _check(status)
            # The native wrapper joins and destroys the FF owner on its
            # consumer thread as the final adapter reference is released.
            self._owner = None


class NativeReviewStoreFactory:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        try:
            enabled, factory = native.MEMORY_REVIEW_STORE_ENABLED, native.MemoryReviewStore
        except AttributeError as error:
            raise RuntimeError("native review storage contract unavailable") from error
        if enabled != 1 or not callable(factory):
            raise RuntimeError("native review storage contract unavailable")
        self._module = native

    def __call__(self, storage: MemoryStorage | None) -> NativeReviewStore:
        input_value = (b"", True, False) if storage is None else (
            os.fsencode(storage.catalog_path), False, storage.read_only)
        return NativeReviewStore(self._module.MemoryReviewStore(input_value))
