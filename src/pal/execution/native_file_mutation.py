"""Presentation boundary for the owning native mutation service."""
from __future__ import annotations

from dataclasses import dataclass
import os
from pathlib import Path
import tempfile
from typing import Any, Protocol, TypeAlias

from pal.execution.contracts import CapabilityResult
from pal.execution.file_state import FileContentChangedError, _mutation_lock_bucket, file_cache_key
from pal.execution.native_file_commit import NativeFileCommit, CommitRequest, CommitResult
from pal.execution.native_file_text import Plan, decode_plan, Request as TextRequest, Reply as TextReply, Ranges
from pal.execution.native_file_io import IoRequest
from pal.execution.native_logical_state import _status
from pal.execution.tool_facade import EffectOutcome, EffectReceipt, RetryDirective, ToolExecutionError
from pal.shared import RuntimeStatus


MutationRequest: TypeAlias = tuple[int, tuple[tuple[str, str, str], tuple[str, ...] | None], IoRequest, TextRequest, CommitRequest]
MutationReply: TypeAlias = tuple[int, int, bool, CommitResult, TextReply, Ranges, tuple[str, ...], int, int]


class NativeMutationBinding(Protocol):
    def file_registry_mutation(self, request: MutationRequest) -> tuple[int, MutationReply | None]: ...


@dataclass(frozen=True)
class Mutation:
    plan: Plan
    created: bool
    parents: tuple[str, ...]
    covered: tuple[tuple[int, int], ...]


def mutate(binding: NativeMutationBinding, store: int, path: Path, *, session: str, content: str,
           edits: list[Any] | None, visible: frozenset[str] | None) -> Mutation | CapabilityResult:
    from pal.execution.file_edit import _validate_edit
    from pal.execution.file_write import _err
    def field(edit: Any, key: str) -> bytes:
        value = edit.get(key) if isinstance(edit, dict) else None
        return value.encode('utf-8') if isinstance(value, str) else b''
    wire = () if edits is None else tuple((field(edit, 'old_string'), field(edit, 'new_string'),
        bool(edit.get('replace_all', False)) if isinstance(edit, dict) else False, _validate_edit(edit) is None) for edit in edits)
    name, raw = str(path), os.fsencode(path)
    lock_root = Path(tempfile.gettempdir()) / 'pal-file-locks'
    bucket = _mutation_lock_bucket(file_cache_key(path))
    request: MutationRequest = (store, ((session, name, '0' * 64), tuple(sorted(visible)) if visible is not None else None),
        (raw, 0), (int(edits is not None), name, b'', content.encode('utf-8'), False, (), wire),
        (raw, os.fsencode(lock_root), bucket, None, b'', False))
    code, value = binding.file_registry_mutation(request)
    _status('native file mutation', code)
    if value is None:
        raise RuntimeError('missing native file mutation receipt')
    failure, owner_code, created, effect, text, covered, parents, io_stage, io_error = value
    # Check physical facts before presentation/status. Cancellation and cleanup
    # may accompany a successful replacement and must never imply safe retry.
    if effect[6] or effect[5] or failure == 7:
        try:
            NativeFileCommit.check(path, lock_root, bucket, effect)
        except FileContentChangedError as exc:
            return _err(RuntimeStatus.FORBIDDEN, 'STALE_FILE', file_path=name, details=str(exc))
        except OSError as exc:
            return _err(RuntimeStatus.ERROR, 'WRITE_FAILED', file_path=name, details=str(exc), commit_uncertain=bool(effect[6]))
    if failure in (3, 4, 5):
        return _err(RuntimeStatus.FORBIDDEN, {3: 'NOT_READ', 4: 'STALE_FILE', 5: 'PARTIAL_READ'}[failure], file_path=name)
    if failure == 2 and io_stage == 4:
        return _err(RuntimeStatus.ERROR, 'NOT_A_FILE', file_path=name)
    if failure == 2:
        return _err(RuntimeStatus.ERROR, 'NOT_A_FILE' if io_stage == 4 else 'READ_FAILED', file_path=name,
            details=f'native observation failed (stage={io_stage}, error={io_error})')
    if failure == 8 and effect[3]:
        raise ToolExecutionError('File replacement applied, but publishing its snapshot failed. Read the current file before further edits.',
            error_code='FILE_PUBLICATION_FAILED', retry=RetryDirective.DO_NOT_RETRY,
            effect_receipt=EffectReceipt(outcome=EffectOutcome.APPLIED), details={'file_path': name, 'owner_code': owner_code})
    if failure and failure != 6:
        return _err(RuntimeStatus.ERROR, 'STALE_FILE' if owner_code == 5 else 'WRITE_FAILED', file_path=name,
            details=f'native mutation refused (failure={failure}, code={owner_code})')
    return Mutation(decode_plan(text), bool(created), tuple(parents), covered)
