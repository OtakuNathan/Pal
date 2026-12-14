"""Read-only artifact metadata custody for an explicitly selected Native role.

The facade only reconstructs the existing detached DTOs. It neither opens an
artifact path nor provides a file or network capability.
"""
from __future__ import annotations

from enum import IntEnum
import json
from pathlib import Path
from typing import Any, Callable, Protocol, cast

from pal.artifact.contracts import ArtifactHotState, ArtifactRecord, ArtifactRepresentation, PreparedArtifactRetirement
from pal.artifact.repository import ArtifactRepository
from pal.foundation.native_contracts import bind_native_factory


class _Query(IntEnum):
    RECORD = 0
    RECORDS = 1
    PENDING_CLEANUP = 2
    MISSING_HOT = 3
    REPRESENTATION = 4
    REPRESENTATIONS = 5
    HOT = 6
    HOT_STATES = 7
    EXPIRED = 8
    COUNTS = 9


_Row = tuple[Any, ...]
_Receipt = tuple[int, int, tuple[_Row, ...]]


class _Owner(Protocol):
    def status(self) -> _Receipt: ...
    def query(self, operation: int, first: str, second: str) -> _Receipt: ...


class _Module(Protocol):
    ARTIFACT_READ_REPOSITORY_ENABLED: int
    def ArtifactReadRepository(self, version: int, path: str) -> _Owner: ...


def _check(receipt: _Receipt) -> tuple[_Row, ...]:
    code, system, rows = receipt
    if code != 0:
        raise RuntimeError(f"native artifact metadata read refused (code={code}, sqlite={system})")
    return rows


def _object(value: str) -> dict[str, Any]:
    parsed = json.loads(value)
    if parsed is None:
        return {}
    if not isinstance(parsed, dict):
        raise ValueError("invalid artifact metadata object")
    return parsed


def _record(row: _Row) -> ArtifactRecord:
    return ArtifactRecord(
        artifact_id=row[0], scope_key=row[1], turn_id=row[2], kind=row[3], source_channel=row[4],
        file_name=row[5], original_path=row[6], original_mime_type=row[7], original_size_bytes=row[8],
        normalized_path=row[9], normalized_mime_type=row[10], normalized_size_bytes=row[11],
        summary=row[12], status=row[13], notes=row[14], metadata=_object(row[15]),
        created_at=row[16], updated_at=row[17],
    )


def _representation(row: _Row) -> ArtifactRepresentation:
    return ArtifactRepresentation(
        representation_id=row[0], artifact_id=row[1], representation_kind=row[2], selector=_object(row[3]),
        path=row[4], mime_type=row[5], size_bytes=row[6], text_preview=row[7], summary=row[8],
        status=row[9], metadata=_object(row[10]), created_at=row[11], updated_at=row[12],
    )


def _bind_reader(module: object) -> Callable[[int, str], _Owner]:
    native = cast(_Module, module)
    return bind_native_factory(
        lambda: ((native.ARTIFACT_READ_REPOSITORY_ENABLED,), native.ArtifactReadRepository),
        (1,), "native artifact metadata read contract unavailable",
    )


class NativeReadOnlyArtifactRepository(ArtifactRepository):
    def __init__(self, module: object, database_path: Path,
                 *, _reader: Callable[[int, str], _Owner] | None = None) -> None:
        factory = _reader if _reader is not None else _bind_reader(module)
        self._owner = factory(1, str(database_path))
        _check(self._owner.status())

    def _read(self, query: _Query, first: str = "", second: str = "") -> tuple[_Row, ...]:
        return _check(self._owner.query(int(query), first, second))

    def inspect_counts(self, *, scope_key: str) -> dict[str, Any]:
        rows = self._read(_Query.COUNTS, scope_key)
        counts = {status: count for status, count, kind in rows if kind == 0}
        hot = [count for _, count, kind in rows if kind == 1]
        if len(hot) != 1:
            raise RuntimeError("native artifact count receipt mismatch")
        return {"scope_key": scope_key, "record_count": sum(counts.values()), "status_counts": counts,
                "hot_state_count": hot[0]}

    def get_record(self, artifact_id: str) -> ArtifactRecord | None:
        rows = self._read(_Query.RECORD, artifact_id)
        return _record(rows[0]) if rows else None

    def list_records(self, *, scope_key: str | None = None, turn_id: str | None = None) -> tuple[ArtifactRecord, ...]:
        return tuple(map(_record, self._read(_Query.RECORDS, scope_key or "", turn_id or "")))

    def list_pending_cleanup_records(self, *, scope_key: str | None = None) -> tuple[ArtifactRecord, ...]:
        return tuple(map(_record, self._read(_Query.PENDING_CLEANUP, scope_key or "")))

    def list_records_missing_hot_state(self, *, scope_key: str | None = None) -> tuple[ArtifactRecord, ...]:
        return tuple(map(_record, self._read(_Query.MISSING_HOT, scope_key or "")))

    def get_representation(self, representation_id: str) -> ArtifactRepresentation | None:
        rows = self._read(_Query.REPRESENTATION, representation_id)
        return _representation(rows[0]) if rows else None

    def list_representations(self, artifact_id: str, *, representation_kind: str | None = None) -> tuple[ArtifactRepresentation, ...]:
        return tuple(map(_representation, self._read(_Query.REPRESENTATIONS, artifact_id, representation_kind or "")))

    def get_hot_state(self, hot_id: str) -> ArtifactHotState | None:
        rows = self._read(_Query.HOT, hot_id)
        return ArtifactHotState(*rows[0]) if rows else None

    def list_hot_states(self, *, scope_key: str | None = None) -> tuple[ArtifactHotState, ...]:
        return tuple(ArtifactHotState(*row) for row in self._read(_Query.HOT_STATES, scope_key or ""))

    def list_expired_hot_states(self, *, expires_at: str, scope_key: str | None = None) -> tuple[ArtifactHotState, ...]:
        return tuple(ArtifactHotState(*row) for row in self._read(_Query.EXPIRED, scope_key or "", expires_at))

    def prepare_retirement(self, artifact_id: str, *, reason: str, retired_at: str) -> PreparedArtifactRetirement:
        raise PermissionError("native artifact metadata owner is read-only")

    def settle_retirement(self, prepared: PreparedArtifactRetirement, *, cleanup_error: str | None = None) -> None:
        raise PermissionError("native artifact metadata owner is read-only")

    def upsert_record(self, record: ArtifactRecord) -> ArtifactRecord:
        raise PermissionError("native artifact metadata owner is read-only")

    def upsert_representation(self, representation: ArtifactRepresentation) -> ArtifactRepresentation:
        raise PermissionError("native artifact metadata owner is read-only")

    def upsert_hot_state(self, state: ArtifactHotState) -> ArtifactHotState:
        raise PermissionError("native artifact metadata owner is read-only")

    def migrate_legacy_pending_cleanup_records(self) -> int:
        raise PermissionError("native artifact metadata owner is read-only")

    def delete_representations(self, artifact_id: str) -> int:
        raise PermissionError("native artifact metadata owner is read-only")

    def delete_hot_states(self, artifact_id: str) -> int:
        raise PermissionError("native artifact metadata owner is read-only")
