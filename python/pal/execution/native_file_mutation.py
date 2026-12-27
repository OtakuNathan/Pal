"""Presentation boundary for the owning native mutation service."""
from __future__ import annotations

from dataclasses import dataclass
import os
from pathlib import Path
import tempfile
from typing import Any, Protocol, TypeAlias

from pal.execution.contracts import CapabilityResult
from pal.execution.file_state import file_commit_port, FileContentChangedError, _mutation_lock_bucket, file_cache_key
from pal.execution.native_file_commit import NativeFileCommit, CommitRequest, CommitResult
from pal.execution.file_edit_contracts import EditWire, Plan, decode_plan, Request as TextRequest, Reply as TextReply, Ranges, EDIT_ERROR_MESSAGES
from pal.execution.native_file_io import IoRequest
from pal.execution.file_tool_contracts import NativeLogicalError, _status, file_write_error_result as _err
from pal.execution.file_edit_contracts import (
    validate_edit_input as _validate_edit, edit_error_result as _edit_err,
    annotate_applied_edit_failure as _applied_failure,
)
from pal.execution.tool_facade import EffectOutcome, EffectReceipt, RetryDirective, ToolExecutionError
from pal.shared import RuntimeStatus


MutationRequest: TypeAlias = tuple[int, tuple[tuple[str, str, str], tuple[str, ...] | None], IoRequest, TextRequest, CommitRequest]
HelperPrepared: TypeAlias = tuple[int, bool, bytes, TextReply, Ranges, tuple[str, ...], "MutationReply | None"]
MutationReply: TypeAlias = tuple[int, int, bool, CommitResult, TextReply, Ranges, tuple[str, ...], int, int]


class NativeMutationBinding(Protocol):
    def file_registry_mutation(self, request: MutationRequest) -> tuple[int, MutationReply | None]: ...
    def file_registry_helper_prepare(self, request: MutationRequest) -> tuple[int, HelperPrepared | None]: ...
    def file_registry_helper_claim(self, request: tuple[int]) -> tuple[int, tuple[bool, MutationReply | None] | None]: ...
    def file_registry_helper_finish(self, request: tuple[int, int, bool]) -> tuple[int, MutationReply | None]: ...
    def file_registry_helper_release(self) -> tuple[int, int | None]: ...


@dataclass(frozen=True)
class Mutation:
    plan: Plan
    created: bool
    parents: tuple[str, ...]
    covered: tuple[tuple[int, int], ...]


def _before_effect(operation: str, code: int) -> None:
    try:
        _status(operation, code)
    except NativeLogicalError as error:
        raise ToolExecutionError(str(error), error_code='FILE_ADMISSION_FAILED', retry=RetryDirective.SAFE,
            effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED), details={'native_code': code}) from error


def _through_helper(binding: NativeMutationBinding, request: MutationRequest, path: Path, edits: list[Any] | None) -> tuple[MutationReply, BaseException | None]:
    code, prepared = binding.file_registry_helper_prepare(request)
    _before_effect('prepare protected native file mutation', code)
    if prepared is None:
        raise RuntimeError('missing native file helper intent')
    intent, expected, before, plan, covered, parents, refused = prepared
    if not intent:
        if refused is None:
            raise RuntimeError('native helper preparation omitted refusal')
        return refused, None
    code, claimed = binding.file_registry_helper_claim((intent,))
    _before_effect('admit protected native file mutation', code)
    if claimed is None:
        raise RuntimeError('missing native helper admission')
    accepted, refused = claimed
    if not accepted:
        if refused is None:
            raise RuntimeError('missing native helper admission refusal')
        return refused, None
    # Only the opaque native intent survives this cold host boundary. The
    # owning bytes are its authorized preimage and planned replacement.
    kind, synced, error = invoke_helper(path, prepared)
    code, result = binding.file_registry_helper_finish((intent, kind, synced))
    return finish_helper_reply(path, prepared, edits, code, result, kind, synced, error)


def invoke_helper(path: Path, prepared: HelperPrepared) -> tuple[int, bool, BaseException | None]:
    _, expected, before, plan, _, _, _ = prepared
    kind, synced, error = 2, False, None
    try:
        port = file_commit_port.get()
        if port is None:
            raise RuntimeError('protected file helper disappeared')
        fields: dict[str, Any] = {'expected_content': before.decode('utf-8') if expected else None,
                                  'new_content': plan[2].decode('utf-8')}
        if not expected:
            fields['create_parents'] = True
        kind = 3
        port(path, **fields)
        kind, synced = 0, os.name == 'posix'
    except BaseException as exc:
        error = exc
        if isinstance(exc, FileContentChangedError):
            kind = 1
        elif isinstance(exc, ToolExecutionError) and exc.effect_receipt is not None:
            outcome = exc.effect_receipt.outcome
            kind = 4 if outcome == EffectOutcome.APPLIED else 2 if outcome == EffectOutcome.NOT_STARTED else 3
            synced = bool(exc.details.get('directory_synced', False))
    return kind, synced, error


def finish_helper_reply(path: Path, prepared: HelperPrepared, edits: list[Any] | None, code: int,
                        result: MutationReply | None, kind: int, synced: bool,
                        error: BaseException | None) -> tuple[MutationReply, BaseException | None]:
    _, _, _, plan, covered, parents, _ = prepared
    if code or result is None:
        # A refused metadata completion never retries the host call or erases
        # a physical receipt that the cold host ABI has already confirmed.
        if isinstance(error, ToolExecutionError):
            error.details['native_completion_code'] = code
            if kind == 4:
                _annotate_plan_failure(error, plan, covered, edits)
            raise error
        if kind in (0, 4):
            publication_error = ToolExecutionError('File replacement applied, but its native completion could not be recorded. Read the current file before further edits.',
                error_code='FILE_PUBLICATION_FAILED', retry=RetryDirective.DO_NOT_RETRY,
                effect_receipt=EffectReceipt(outcome=EffectOutcome.APPLIED),
                details={'file_path': str(path), 'directory_synced': synced, 'native_completion_code': code})
            _annotate_plan_failure(publication_error, plan, covered, edits)
            raise publication_error
        _status('finish protected native file mutation', code)
        raise RuntimeError('missing native file helper completion')
    failure, owner_code, created, effect, _, _, _, io_stage, io_error = result
    return (failure, owner_code, created, effect, plan, covered, parents, io_stage, io_error), error


def _annotate_edit_failure(exc: ToolExecutionError, value: MutationReply, edits: list[Any] | None) -> None:
    if edits is None or not value[3][3]:
        return
    _annotate_plan_failure(exc, value[4], value[5], edits)


def _annotate_plan_failure(exc: ToolExecutionError, text: TextReply, covered: Ranges, edits: list[Any] | None) -> None:
    if edits is None:
        return
    plan = decode_plan(text)
    failures = plan.errors(covered, edits)
    for index, edit in enumerate(edits):
        invalid = _validate_edit(edit)
        if invalid is not None:
            failures[index] = _edit_err(RuntimeStatus.INVALID, invalid[1], error_code=invalid[0])
    _applied_failure(exc, list(plan.applied), failures)


def mutate(binding: NativeMutationBinding, store: int, path: Path, *, session: str, content: str,
           edits: list[Any] | None, visible: frozenset[str] | None) -> Mutation | CapabilityResult:
    request = mutation_request(store, path, session=session, content=content, edits=edits, visible=visible)
    host_error: BaseException | None = None
    if file_commit_port.get() is None:
        code, value = binding.file_registry_mutation(request)
        _before_effect('native file mutation', code)
        if value is None:
            raise RuntimeError('missing native file mutation receipt')
    else:
        value, host_error = _through_helper(binding, request, path, edits)
    return present_mutation(path, value, edits=edits, lock_root=Path(os.fsdecode(request[4][1])),
        bucket=request[4][2], host_error=host_error)


def edit_wire(edits: list[Any] | None) -> tuple[EditWire, ...]:
    def field(edit: Any, key: str) -> bytes:
        value = edit.get(key) if isinstance(edit, dict) else None
        return value.encode('utf-8') if isinstance(value, str) else b''
    return () if edits is None else tuple((field(edit, 'old_string'), field(edit, 'new_string'),
        bool(edit.get('replace_all', False)) if isinstance(edit, dict) else False, _validate_edit(edit) is None) for edit in edits)


def mutation_request(store: int, path: Path, *, session: str, content: str,
                     edits: list[Any] | None, visible: frozenset[str] | None) -> MutationRequest:
    wire = edit_wire(edits)
    name, raw = str(path), os.fsencode(path)
    lock_root = Path(tempfile.gettempdir()) / 'pal-file-locks'
    bucket = _mutation_lock_bucket(file_cache_key(path))
    request: MutationRequest = (store, ((session, name, '0' * 64), tuple(sorted(visible)) if visible is not None else None),
        (raw, 0), (int(edits is not None), name, b'', content.encode('utf-8'), False, (), wire),
        (raw, os.fsencode(lock_root), bucket, None, b'', False))
    return request


def present_mutation(path: Path, value: MutationReply, *, edits: list[Any] | None,
                     lock_root: Path, bucket: int, host_error: BaseException | None = None) -> Mutation | CapabilityResult:
    name = str(path)
    failure, owner_code, created, effect, text, covered, parents, io_stage, io_error = value
    if host_error is not None and not effect[5]:
        if isinstance(host_error, ToolExecutionError):
            _annotate_edit_failure(host_error, value, edits)
            raise host_error
        if isinstance(host_error, FileContentChangedError):
            return _err(RuntimeStatus.FORBIDDEN, 'STALE_FILE', file_path=name, details=str(host_error))
        if isinstance(host_error, OSError):
            return _err(RuntimeStatus.ERROR, 'WRITE_FAILED', file_path=name, details=str(host_error), commit_uncertain=True,
                effect_receipt=EffectReceipt(outcome=EffectOutcome.UNKNOWN if effect[6] else EffectOutcome.NOT_STARTED))
        raise host_error
    # Check physical facts before presentation/status. Cancellation and cleanup
    # may accompany a successful replacement and must never imply safe retry.
    if effect[6] or effect[5] or failure == 7:
        try:
            NativeFileCommit.check(path, lock_root, bucket, effect)
        except ToolExecutionError as exc:
            if host_error is not None:
                exc.details['host_error'] = str(host_error)
                if isinstance(host_error, ToolExecutionError):
                    exc.details['host_error_code'] = host_error.error_code
            _annotate_edit_failure(exc, value, edits)
            raise
        except FileContentChangedError as exc:
            return _err(RuntimeStatus.FORBIDDEN, 'STALE_FILE', file_path=name, details=str(exc))
        except OSError as exc:
            return _err(RuntimeStatus.ERROR, 'WRITE_FAILED', file_path=name, details=str(exc), commit_uncertain=bool(effect[6]),
                effect_receipt=EffectReceipt(outcome=EffectOutcome.UNKNOWN if effect[6] else EffectOutcome.NOT_STARTED))
    if failure in (3, 4, 5):
        # An edit reports with the edit contract's wording, as the portable
        # editor does; a write keeps the write contract.
        code = {3: 'NOT_READ', 4: 'STALE_FILE', 5: 'PARTIAL_READ'}[failure]
        if edits is not None:
            return _edit_err(RuntimeStatus.FORBIDDEN, EDIT_ERROR_MESSAGES[code], error_code=code, file_path=name)
        return _err(RuntimeStatus.FORBIDDEN, code, file_path=name)
    if failure == 2 and created and edits is not None:
        return _edit_err(RuntimeStatus.ERROR, "No existing file to edit. Check the path or create it with write_file.",
                         error_code="FILE_NOT_FOUND", file_path=name)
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
