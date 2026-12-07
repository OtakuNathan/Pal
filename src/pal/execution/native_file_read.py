"""Presentation codec for the authoritative native read-view operation."""
from __future__ import annotations

import errno
import os
from pathlib import Path
from typing import Protocol, TypeAlias

from pal.execution.contracts import CapabilityResult
from pal.execution.file_tool_contracts import (
    LogicalCode, _status, file_read_result as _result, FILE_READ_ERROR_MESSAGES as _ERROR_LLMS,
    ERR_FILE_NOT_FOUND, ERR_UNSUPPORTED_TEXT_ENCODING,
)
from pal.execution.native_file_io import IoStage
from pal.execution.session_state import FileDeliveryManifest, FileDeliverySpan
from pal.shared import RuntimeStatus
from pal.shared.diagnostics import exception_reason

ReadRequest: TypeAlias = tuple[int, bytes, str, str, str, tuple[str, ...] | None, tuple[str, ...] | None,
    tuple[tuple[str, str], ...], bool, bool]
ReadBlock: TypeAlias = tuple[int | str, int, bool, bool, bool]
ReadSpan: TypeAlias = tuple[int, int, int, int, int, int, int]
ReadResult: TypeAlias = tuple[int, int, int, str, bytes, int, str, int, int | str, int,
    bool, bool, bool, bool, bytes, tuple[ReadBlock, ...], tuple[ReadSpan, ...], int]


class NativeReadBinding(Protocol):
    def file_registry_read_view(self, request: ReadRequest) -> tuple[int, ReadResult | None]: ...


def read_view(binding: NativeReadBinding, store: int, path: Path, *, session: str, offset: int,
              blocks: tuple[tuple[int, int], ...], multi: bool, defer: bool,
              cache_visible: frozenset[str] | None, display_visible: frozenset[str] | None) -> CapabilityResult:
    request = read_request(store, path, session=session, offset=offset, blocks=blocks, multi=multi,
        defer=defer, cache_visible=cache_visible, display_visible=display_visible)
    code, value = binding.file_registry_read_view(request)
    return present_read(path, code, value)


def read_request(store: int, path: Path, *, session: str, offset: int,
                 blocks: tuple[tuple[int, int], ...], multi: bool, defer: bool,
                 cache_visible: frozenset[str] | None, display_visible: frozenset[str] | None) -> ReadRequest:
    return (store, os.fsencode(path), str(path), session, str(offset),
        tuple(cache_visible) if cache_visible is not None else None,
        tuple(display_visible) if display_visible is not None else None,
        tuple((str(start), str(limit)) for start, limit in blocks), multi, defer)


def present_read(path: Path | str, code: int, value: ReadResult | None) -> CapabilityResult:
    file_key = str(path)
    if code in (LogicalCode.STALE, LogicalCode.MISSING, LogicalCode.RETIRED):
        return _result(RuntimeStatus.ERROR, 'The file context changed while reading. Repeat the read in the current context.',
            error_code='FILE_CONTEXT_CHANGED', file_path=file_key)
    _status('read file view', code)
    if value is None:
        raise RuntimeError('missing native file read view receipt')
    failure, stage, _, symbol, diagnostic_bytes, kind, digest, total, start, end, bom, full, truncated, show_blocks, data, rows, spans, cancellation = value
    if cancellation or failure==7:
        return _result(RuntimeStatus.ERROR, 'File read cancelled.', error_code='FILE_CANCELLED', file_path=file_key)
    if failure:
        if failure == 2:
            return _result(RuntimeStatus.ERROR, _ERROR_LLMS[ERR_FILE_NOT_FOUND], error_code=ERR_FILE_NOT_FOUND, file_path=file_key)
        if failure == 3:
            return _result(RuntimeStatus.ERROR, f'Not a regular file: {path}', error_code='NOT_A_FILE', file_path=file_key)
        if failure == 1:
            return _result(RuntimeStatus.INVALID, 'Invalid native file read request.', error_code='INVALID_ARGUMENT', file_path=file_key)
        if failure not in (4, 5, 6):
            raise RuntimeError('unknown native file read failure')
        if stage == IoStage.ENCODING:
            try:
                diagnostic_bytes.decode('utf-8')
            except UnicodeDecodeError as exc:
                reason = exception_reason(exc)
                return _result(RuntimeStatus.ERROR, _ERROR_LLMS[ERR_UNSUPPORTED_TEXT_ENCODING] + '\n' + reason,
                    error_code=ERR_UNSUPPORTED_TEXT_ENCODING, file_path=file_key, diagnostic=reason)
            raise RuntimeError('native read encoding failure without invalid bytes')
        number = getattr(errno, symbol, errno.EIO)
        reason = exception_reason(OSError(number, os.strerror(number), file_key))
        return _result(RuntimeStatus.ERROR, f'failed to read file:\n{reason}', error_code='READ_FAILED', file_path=file_key, diagnostic=reason)
    if kind not in (0, 1, 2, 3):
        raise RuntimeError('unknown native file read view')
    text = data.decode('utf-8')
    structured: dict[str, object] = {'file_path': file_key, 'start_line': int(start), 'end_line': end,
        'total_lines': total, 'truncated': truncated, 'full_view': full, 'unchanged': kind == 3,
        'encoding': 'utf-8', 'utf8_bom': bom}
    if kind in (0, 1):
        structured['content'] = '' if kind == 1 else text
        structured['_context_delivery'] = FileDeliveryManifest(file_key=file_key, digest=digest, total_lines=total,
            spans=tuple(FileDeliverySpan(*span) for span in spans), empty_file=kind == 1).to_dict()
    if show_blocks:
        structured['blocks'] = [dict(start_line=int(a), end_line=b, truncated=c, unchanged=d, **({'beyond_eof': True} if e else {}))
            for a, b, c, d, e in rows]
    return _result(RuntimeStatus.OK, text, **structured)
