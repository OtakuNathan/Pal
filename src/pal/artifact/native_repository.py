"""Resident artifact metadata owner; no attachment I/O or tool authority."""
from __future__ import annotations

from enum import IntEnum
from functools import cache
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import json
from typing import Any, Callable, Protocol, cast

from pal.artifact.contracts import ArtifactHotState, ArtifactRecord, ArtifactRepresentation, PreparedArtifactRetirement
from pal.artifact.native_read_repository import NativeReadOnlyArtifactRepository, _Owner, _Row, _bind_reader, _record, _representation
from pal.foundation import utc_now
from pal.native_launch import installed_executable
from pal.foundation.native_contracts import bind_native_factory


class _Write(IntEnum):
    RECORD = 0
    REPRESENTATION = 1
    HOT = 2
    MIGRATE_CLEANUP = 3
    DELETE_REPRESENTATIONS = 4
    DELETE_HOT = 5
    PREPARE_RETIREMENT = 6
    RETAIN_RETIREMENT = 7
    COMPLETE_RETIREMENT = 8


_WriteReceipt = tuple[int, int, int, int, int, tuple[_Row, ...]]


class _WriteOwner(Protocol):
    def status(self) -> _WriteReceipt: ...
    def mutate(self, operation: int, fields: _Row, timestamp: str) -> _WriteReceipt: ...


class _WriteModule(Protocol):
    ARTIFACT_WRITE_REPOSITORY_ENABLED: int
    def ArtifactWriteRepository(self, version: int, path: str) -> _WriteOwner: ...


def _object_json(value: dict[str, Any]) -> str:
    return json.dumps(dict(value), ensure_ascii=False, allow_nan=False)


def _check(receipt: _WriteReceipt, *, committed: bool) -> tuple[int, tuple[_Row, ...]]:
    code, system, cleanup, extent, count, rows = receipt
    if code or extent != (1 if committed else 0):
        raise RuntimeError(
            f"native artifact metadata mutation refused (code={code}, sqlite={system}, cleanup={cleanup}, extent={extent})"
        )
    return count, rows


class NativeArtifactRepository(NativeReadOnlyArtifactRepository):
    def __init__(self, module: object, database_path: Path,
                 *, _writer: Callable[[int, str], _WriteOwner] | None = None,
                 _reader: Callable[[int, str], _Owner] | None = None) -> None:
        super().__init__(module, database_path, _reader=_reader)
        factory = _writer if _writer is not None else _bind_writer(module)
        self._writer = factory(2, str(database_path))
        _check(self._writer.status(), committed=False)

    def _change(self, operation: _Write, fields: _Row = ()) -> tuple[int, tuple[_Row, ...]]:
        return _check(self._writer.mutate(int(operation), fields, utc_now()), committed=True)

    def _saved(self, operation: _Write, fields: _Row) -> _Row:
        count, rows = self._change(operation, fields)
        if count != 1 or len(rows) != 1 or rows[0][0] != fields[0]:
            raise RuntimeError("native artifact mutation receipt mismatch")
        return rows[0]

    def prepare_retirement(self, artifact_id: str, *, reason: str, retired_at: str) -> PreparedArtifactRetirement:
        identity = str(artifact_id or "").strip()
        count, rows = self._change(_Write.PREPARE_RETIREMENT, (identity, reason, retired_at))
        if not rows and count == 0:
            return PreparedArtifactRetirement(None, False)
        if len(rows) != 1 or count not in (0, 1) or rows[0][0] != identity:
            raise RuntimeError("native artifact retirement preparation receipt mismatch")
        return PreparedArtifactRetirement(_record(rows[0]), count == 1, rows[0])

    def settle_retirement(self, prepared: PreparedArtifactRetirement, *, cleanup_error: str | None = None) -> None:
        if prepared.record is None or not isinstance(prepared.receipt, tuple) or len(prepared.receipt) != 18:
            raise ValueError("missing native artifact retirement receipt")
        fields = prepared.receipt
        operation = _Write.COMPLETE_RETIREMENT
        if cleanup_error is not None:
            operation = _Write.RETAIN_RETIREMENT
            fields = (*fields, cleanup_error)
        self._saved(operation, fields)

    def upsert_record(self, record: ArtifactRecord) -> ArtifactRecord:
        return _record(self._saved(_Write.RECORD, (
            record.artifact_id, record.scope_key, record.turn_id, record.kind, record.source_channel,
            record.file_name, record.original_path, record.original_mime_type, record.original_size_bytes,
            record.normalized_path, record.normalized_mime_type, record.normalized_size_bytes,
            record.summary, record.status, record.notes, _object_json(record.metadata), record.created_at, record.updated_at,
        )))

    def upsert_representation(self, representation: ArtifactRepresentation) -> ArtifactRepresentation:
        return _representation(self._saved(_Write.REPRESENTATION, (
            representation.representation_id, representation.artifact_id, representation.representation_kind,
            _object_json(representation.selector), representation.path, representation.mime_type,
            representation.size_bytes, representation.text_preview, representation.summary, representation.status,
            _object_json(representation.metadata), representation.created_at, representation.updated_at,
        )))

    def upsert_hot_state(self, state: ArtifactHotState) -> ArtifactHotState:
        return ArtifactHotState(*self._saved(_Write.HOT, (
            state.hot_id, state.artifact_id, state.scope_key, state.last_accessed_at,
            state.expires_at, state.hard_expires_at, state.access_count,
        )))

    def migrate_legacy_pending_cleanup_records(self) -> int:
        return self._change(_Write.MIGRATE_CLEANUP)[0]

    def delete_representations(self, artifact_id: str) -> int:
        return self._change(_Write.DELETE_REPRESENTATIONS, (str(artifact_id or ""),))[0]

    def delete_hot_states(self, artifact_id: str) -> int:
        return self._change(_Write.DELETE_HOT, (str(artifact_id or ""),))[0]


def _bind_writer(module: object) -> Callable[[int, str], _WriteOwner]:
    native = cast(_WriteModule, module)
    return bind_native_factory(
        lambda: ((native.ARTIFACT_WRITE_REPOSITORY_ENABLED,), native.ArtifactWriteRepository),
        (2,), "native artifact metadata mutation contract unavailable",
    )


class NativeArtifactRepositoryFactory:
    """Cold version admission; the actual database is opened after provisioning."""

    def __init__(self, module: object) -> None:
        self._module = module
        self._writer = _bind_writer(module)
        # The read contract is also mandatory at cold selection.
        self._reader = _bind_reader(module)

    def __call__(self, database_path: Path) -> NativeArtifactRepository:
        return NativeArtifactRepository(self._module, database_path, _writer=self._writer, _reader=self._reader)


@cache
def installed_artifact_factory() -> NativeArtifactRepositoryFactory:
    """Select only the metadata image paired with the installed CLI."""
    image = installed_executable().parent.parent / "lib/pal-native/_pal_artifact_metadata.so"
    if image.is_symlink() or image.parent.is_symlink() or image.parent.parent.is_symlink() or not image.is_file():
        raise ImportError(f"Invalid or missing installed artifact metadata image: {image}")
    spec = spec_from_file_location("_pal_artifact_metadata", image)
    if spec is None or spec.loader is None:
        raise ImportError(f"Unable to load installed artifact metadata image: {image}")
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return NativeArtifactRepositoryFactory(module)
