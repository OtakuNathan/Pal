"""Native review storage runner; only detached domain records cross Portal."""
from __future__ import annotations

import os
from contextlib import contextmanager
from uuid import uuid4
from typing import TYPE_CHECKING, Iterator, Protocol, Callable, Any, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.memory.review_store import ReviewOperation, ReviewRecord, ReviewTransaction
from pal.memory.native_review_state import Action, _action, _json, _state
from pal.foundation import utc_now
from dataclasses import asdict

if TYPE_CHECKING:
    from pal.memory.storage import MemoryStorage


Status = tuple[int, int, int, int]
Row = tuple[str, str, str, str]
Receipt = tuple[Status, int, tuple[Row, ...]]
Command = (tuple[int] | tuple[int, int] | tuple[int, str] | tuple[int, int, int] | tuple[int, int, str] | tuple[int, int, bool]
           | tuple[int, int, str, str, str] | tuple[int, int, str, str, str, str])


FacetRequest = tuple[int, str, str, str, str, tuple[str, ...]]
FacetReply = tuple[int, str, str, str, str, str]
CoordinatorInput = tuple[int, str, str, str, str, str, str, str, bool, Action]
CoordinatorReceipt = tuple[tuple[int, str, str, bool], Status, Status, str]


class _Owner(Protocol):
    def status(self) -> Status: ...
    def apply(self, value: Command) -> Receipt: ...
    def coordinate(self, value: CoordinatorInput, facet: Callable[[FacetRequest], FacetReply]) -> CoordinatorReceipt: ...


class _Module(Protocol):
    MEMORY_REVIEW_STORE_ENABLED: int
    MEMORY_REVIEW_COORDINATOR_ENABLED: int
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


class _NativeOperation:
    def __init__(self, owner: _Owner, ticket: int) -> None:
        self._owner: _Owner | None = owner
        self._ticket = ticket
        self._sequence = 0

    def invalidate(self) -> None:
        self._owner = None

    def _inspect(self, owner: _Owner, sequence: int) -> int:
        status, ticket, rows = owner.apply((6, self._ticket, sequence))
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
        owner = self._owner
        if owner is None:
            raise RuntimeError("native review operation is closed")
        self._sequence += 1
        sequence = self._sequence
        try:
            status, ticket, rows = owner.apply((0, self._ticket, sequence))
            _check(status)
            if not ticket or status[3] != 0 or rows:
                raise RuntimeError("native review admission receipt mismatch")
        except BaseException as primary:
            # This exact operation/sequence is the only recoverable admission.
            # There is no global "current transaction" or admission lock.
            try:
                pending = self._inspect(owner, sequence)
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
                # Never replay a domain/provider callback. Only the exact
                # local transaction may still require rollback.
                try:
                    if self._inspect(owner, sequence) == ticket:
                        self._finish(owner, ticket, False)
                except BaseException as cleanup:
                    primary.add_note(f"native review settlement reconciliation failed: {cleanup}")
                raise
        finally:
            transaction.invalidate()


class NativeReviewStore:
    def __init__(self, owner: _Owner) -> None:
        _check(owner.status())
        self._owner: _Owner | None = owner

    def coordinate(self, kind: int, batch: str, facet: Callable[[FacetRequest], FacetReply], *,
                   provider: str = "", source: Any = None, route: Any = None, candidates: Any = None,
                   args: dict[str, Any] | None = None, flag: bool = False) -> tuple[dict[str, Any], str]:
        if self._owner is None:
            raise RuntimeError("memory review store is closed")
        domain, storage, cleanup, result = self._owner.coordinate(
            (kind, batch, provider, _json(source), _json(asdict(route) if route is not None else None),
             _json(candidates), utc_now(), uuid4().hex, flag, _action(args or {})), facet)
        try:
            _check(storage)
            state = _state(domain)
        except (ValueError, RuntimeError, PermissionError) as primary:
            try:
                _check(cleanup)
            except (RuntimeError, PermissionError) as secondary:
                primary.add_note(f"native review cleanup failed: {secondary}")
            raise
        _check(cleanup)
        return state, result

    @staticmethod
    def _inspect_operation(owner: _Owner, request: str) -> int:
        status, ticket, rows = owner.apply((8, request))
        _check(status)
        if status[3] != 0 or rows:
            raise RuntimeError("native review operation inspection receipt mismatch")
        return ticket

    @staticmethod
    def _leave(owner: _Owner, ticket: int) -> None:
        if _receipt(owner.apply((9, ticket)), ticket):
            raise RuntimeError("native review operation settlement receipt mismatch")

    @classmethod
    def _recover_leave(cls, owner: _Owner, request: str, ticket: int | None, primary: BaseException) -> None:
        try:
            pending = cls._inspect_operation(owner, request)
            if pending and (ticket is None or pending == ticket):
                cls._leave(owner, pending)
        except BaseException as cleanup:
            primary.add_note(f"native review operation reconciliation failed: {cleanup}")

    @contextmanager
    def operation(self) -> Iterator[ReviewOperation]:
        owner = self._owner
        if owner is None:
            raise RuntimeError("memory review store is closed")
        # Correlation is not authority. The native operation reducer issues
        # the actual exclusive ticket, across every nested SQLite transaction.
        request = uuid4().hex
        try:
            status, ticket, rows = owner.apply((7, request))
            _check(status)
            if not ticket or status[3] != 0 or rows:
                raise RuntimeError("native review operation admission receipt mismatch")
        except BaseException as primary:
            self._recover_leave(owner, request, None, primary)
            raise
        operation = _NativeOperation(owner, ticket)
        try:
            yield operation
        except BaseException as primary:
            try:
                self._leave(owner, ticket)
            except BaseException as cleanup:
                primary.add_note(f"native review operation settlement failed: {cleanup}")
                self._recover_leave(owner, request, ticket, primary)
            raise
        else:
            try:
                self._leave(owner, ticket)
            except BaseException as primary:
                self._recover_leave(owner, request, ticket, primary)
                raise
        finally:
            operation.invalidate()

    @contextmanager
    def transaction(self) -> Iterator[ReviewTransaction]:
        with self.operation() as operation, operation.transaction() as transaction:
            yield transaction

    def close(self) -> None:
        owner = self._owner
        if owner is None:
            return
        status, ticket, rows = owner.apply((10,))
        if status[0] == 2:
            raise RuntimeError("native review store has an active operation")
        _check(status)
        if ticket or rows or status[3] != 0:
            raise RuntimeError("native review close receipt mismatch")
        self._owner = None


class NativeReviewStoreFactory:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        self._factory = bind_native_factory(lambda: ((native.MEMORY_REVIEW_STORE_ENABLED, native.MEMORY_REVIEW_COORDINATOR_ENABLED), native.MemoryReviewStore),
                                            (2, 1), "native review storage contract unavailable")

    def __call__(self, storage: MemoryStorage | None) -> NativeReviewStore:
        input_value = (b"", True, False) if storage is None else (
            os.fsencode(storage.catalog_path), False, storage.read_only)
        return NativeReviewStore(self._factory(input_value))
