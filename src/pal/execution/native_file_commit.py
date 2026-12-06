"""Typed native CAS port; text formatting and protected host ports stay Python."""
from __future__ import annotations

import errno
from enum import IntEnum
import os
from pathlib import Path
import tempfile
from typing import NoReturn, Protocol, TypeAlias

from pal.execution.file_state import FileContentChangedError, _mutation_lock_bucket, file_cache_key
from pal.execution.native_logical_state import _status
from pal.execution.tool_facade import EffectOutcome, EffectReceipt, RetryDirective, ToolExecutionError
from pal.shared.diagnostics import exception_reason

CommitRequest: TypeAlias = tuple[bytes, bytes, int, bytes | None, bytes, bool]
CommitResult: TypeAlias = tuple[int, int, int, bool, bool, int, bool, str]


class NativeCommitBinding(Protocol):
    def file_registry_commit(self, request: CommitRequest) -> tuple[int, CommitResult | None]: ...


class CommitStage(IntEnum):
    OK = 0
    INVALID = 1
    LOCK_DIRECTORY = 2
    LOCK_OPEN = 3
    LOCK_ACQUIRE = 4
    PARENT_CREATE = 5
    PARENT_KIND = 6
    TEMPORARY_OPEN = 7
    TEMPORARY_WRITE = 8
    TEMPORARY_SYNC = 9
    TEMPORARY_CLOSE = 10
    APPEARED = 11
    DISAPPEARED = 12
    UNREADABLE = 13
    CHANGED = 14
    SOURCE_MODE = 15
    TEMPORARY_MODE = 16
    REPLACE = 17
    DIRECTORY_OPEN = 18
    DIRECTORY_SYNC = 19
    DIRECTORY_CLOSE = 20
    TEMPORARY_REMOVE = 21
    LOCK_RELEASE = 22
    LOCK_CLOSE = 23
    ALLOCATION = 24
    SUBMISSION = 25
    BACKEND = 26
    CANCELLED = 27


class NativeFileCommit:
    def __init__(self, binding: NativeCommitBinding) -> None:
        if not callable(getattr(binding, 'file_registry_commit', None)):
            raise RuntimeError('native file commit capability required')
        self._binding = binding

    def __call__(self, path: Path, *, expected_content: str | None, new_content: str, create_parents: bool = False) -> None:
        lock_root = Path(tempfile.gettempdir()) / 'pal-file-locks'
        bucket = _mutation_lock_bucket(file_cache_key(path))
        code, value = self._binding.file_registry_commit((os.fsencode(path), os.fsencode(lock_root), bucket,
            expected_content.encode('utf-8') if expected_content is not None else None, new_content.encode('utf-8'), create_parents))
        _status('file commit', code)
        if value is None:
            raise RuntimeError('missing native file commit receipt')
        self.check(path, lock_root, bucket, value)

    @staticmethod
    def cancelled(path: str, value: CommitResult) -> NoReturn:
        raw_stage, uv_error, system_error, applied, directory_synced, cancellation, work_started, _ = value
        outcome = EffectOutcome.APPLIED if applied else EffectOutcome.UNKNOWN if work_started else EffectOutcome.NOT_STARTED
        raise ToolExecutionError('File operation cancelled; inspect the original receipt before retrying.',
            error_code='FILE_CANCELLED', retry=RetryDirective.DO_NOT_RETRY if applied else RetryDirective.RECONCILE_FIRST if work_started else RetryDirective.SAFE,
            effect_receipt=EffectReceipt(outcome=outcome),
            details={'file_path': path, 'cancellation': cancellation, 'work_started': work_started,
                     'applied': applied, 'directory_synced': directory_synced, 'stage': raw_stage, 'uv_error': uv_error, 'system_error': system_error})

    @staticmethod
    def check(path: Path, lock_root: Path, bucket: int, value: CommitResult) -> None:
        raw_stage, uv_error, system_error, applied, directory_synced, cancellation, work_started, symbol = value
        try:
            stage = CommitStage(raw_stage)
        except ValueError as exc:
            raise RuntimeError('unknown native file commit stage') from exc
        if cancellation:
            NativeFileCommit.cancelled(str(path), value)
        if stage is CommitStage.OK:
            if not applied:
                raise RuntimeError('native commit success without replacement receipt')
            return
        messages = {
            CommitStage.APPEARED: f'path appeared before commit: {path}',
            CommitStage.DISAPPEARED: f'path disappeared or changed kind: {path}',
            CommitStage.UNREADABLE: f'could not revalidate {path}',
            CommitStage.CHANGED: f'file changed before commit: {path}',
        }
        if stage in messages:
            raise FileContentChangedError(messages[stage])
        number = system_error or getattr(errno, symbol, errno.EIO)
        if not isinstance(number, int):
            number = errno.EIO
        filename = None
        if stage in (CommitStage.LOCK_OPEN, CommitStage.LOCK_ACQUIRE, CommitStage.LOCK_RELEASE, CommitStage.LOCK_CLOSE):
            filename = str(lock_root / f'bucket-{bucket:03d}.lock')
        elif stage is CommitStage.LOCK_DIRECTORY:
            filename = str(lock_root)
        elif stage in (CommitStage.PARENT_CREATE, CommitStage.DIRECTORY_OPEN, CommitStage.DIRECTORY_SYNC, CommitStage.DIRECTORY_CLOSE):
            filename = str(path.parent)
        elif stage in (CommitStage.SOURCE_MODE, CommitStage.REPLACE):
            filename = str(path)
        error = OSError(number, os.strerror(number), filename) if filename is not None else OSError(number, os.strerror(number))
        if applied:
            directory_failure = stage in (CommitStage.DIRECTORY_OPEN, CommitStage.DIRECTORY_SYNC, CommitStage.DIRECTORY_CLOSE)
            message = (f'File replacement and directory synchronization completed for {path}, but closing the directory failed.'
                if directory_failure and directory_synced else
                f'File replacement applied to {path}, but directory synchronization failed; crash durability is unconfirmed.'
                if directory_failure else f'File replacement applied to {path}, but native cleanup failed.')
            raise ToolExecutionError(exception_reason(error) + '\n' + message,
                error_code=('DIRECTORY_CLOSE_FAILED' if directory_synced else 'DURABILITY_FAILED') if directory_failure else 'FILE_COMMIT_CLEANUP_FAILED',
                retry=RetryDirective.DO_NOT_RETRY, effect_receipt=EffectReceipt(outcome=EffectOutcome.APPLIED),
                details={'file_path': str(path), 'directory_synced': directory_synced},
                recovery_hint='Do not repeat the applied write. Inspect the directory I/O error and read the current file before any further edits.')
        if stage is CommitStage.PARENT_KIND and symbol == 'ENOTDIR':
            raise NotADirectoryError(path.parent)
        raise error
