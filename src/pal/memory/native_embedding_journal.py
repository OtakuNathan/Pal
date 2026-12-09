"""Scoped offline embedding journal receipt and exact predecessor token."""
from __future__ import annotations

from collections.abc import Callable
from enum import IntEnum
import hashlib
import json
from pathlib import Path
from typing import Any, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory


class Operation(IntEnum):
    READ = 0
    RECOVER = 1
    START = 2
    CANDIDATE = 3
    PIN = 4
    REBUILD = 5
    PROGRESS = 6
    VERIFY = 7
    PUBLISHED = 8
    FINISH = 9
    NOTE = 10


Wire = tuple[int, int, int, int, str, str]
Call = Callable[[str, int, str, str], Wire]
Record = dict[str, Any]


class _Module(Protocol):
    MEMORY_EMBEDDING_JOURNAL_ENABLED: int

    def embedding_journal(self, root: str, operation: int, expected: str, record: str) -> Wire: ...


class NativeEmbeddingJournalError(RuntimeError):
    pass


class JournalSession:
    def __init__(self, root: Path, call: Call, *, recover: bool) -> None:
        self._root = str(root.resolve())
        self._call = call
        self._token = ""
        self.state: Record | None = None
        self._apply(Operation.RECOVER if recover else Operation.READ, None)

    def save(self, operation: Operation, state: Record) -> None:
        if operation <= Operation.RECOVER:
            raise ValueError("journal save requires a declared mutation")
        self._apply(operation, state)

    def _apply(self, operation: Operation, state: Record | None) -> None:
        try:
            payload = "" if state is None else json.dumps(state, ensure_ascii=False, allow_nan=False)
        except (TypeError, ValueError) as exc:
            raise NativeEmbeddingJournalError("native embedding journal payload invalid") from exc
        try:
            stage, system, cleanup, extent, token, record = self._call(self._root, int(operation), self._token, payload)
        except Exception as exc:
            # A failed Portal receipt can follow a committed native rename.
            # Do not append a secondary failure record to a stale token.
            raise NativeEmbeddingJournalError("native embedding journal receipt unavailable; reopen before retrying") from exc
        writing = operation >= Operation.START
        if stage or system or cleanup or extent != int(writing):
            raise NativeEmbeddingJournalError(
                f"native embedding journal refused (stage={stage}, system={system}, cleanup={cleanup}, extent={extent})"
            )
        if record:
            if hashlib.sha256(record.encode()).hexdigest() != token:
                raise NativeEmbeddingJournalError("native embedding journal receipt digest mismatch")
            try:
                decoded = json.loads(record)
            except ValueError as exc:
                raise NativeEmbeddingJournalError("native embedding journal receipt record invalid") from exc
            if not isinstance(decoded, dict) or (writing and decoded != state):
                raise NativeEmbeddingJournalError("native embedding journal receipt record mismatch")
            self.state = decoded
        elif token or writing:
            raise NativeEmbeddingJournalError("native embedding journal receipt missing record")
        else:
            self.state = None
        self._token = token


class NativeEmbeddingJournal:
    def __init__(self, module: object) -> None:
        declared = cast(_Module, module)
        self._call = bind_native_factory(
            lambda: ((declared.MEMORY_EMBEDDING_JOURNAL_ENABLED,), declared.embedding_journal),
            (1,), "native embedding journal contract unavailable",
        )

    def session(self, root: Path, *, recover: bool = False) -> JournalSession:
        return JournalSession(root, self._call, recover=recover)
