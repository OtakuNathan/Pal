"""Typed codec for the shared native file observation backend."""
from __future__ import annotations

import errno
from enum import IntEnum
import os
from pathlib import Path
from typing import Protocol, TypeAlias

from pal.execution.file_state import FileMetadata
from pal.execution.native_logical_state import _status

IoRequest: TypeAlias = tuple[bytes, int]
IoResult: TypeAlias = tuple[int, int, int, int, int, bytes, str]


class IoStage(IntEnum):
    OK = 0
    INVALID = 1
    OPEN = 2
    METADATA = 3
    KIND = 4
    READ = 5
    CLOSE = 6
    ENCODING = 7
    ALLOCATION = 8
    CAPACITY = 9
    SUBMISSION = 10
    BACKEND = 11
    MKDIR = 12


class NativeIoBinding(Protocol):
    def file_registry_io(self, request: IoRequest) -> tuple[int, IoResult | None]: ...


class NativeFileIo:
    def __init__(self, binding: NativeIoBinding):
        if not callable(getattr(binding, 'file_registry_io', None)):
            raise RuntimeError('native file observation capability required')
        self._binding = binding

    def _request(self, path: Path, mode: int) -> IoResult:
        code, value = self._binding.file_registry_io((os.fsencode(path), mode))
        _status('file observation', code)
        if value is None:
            raise RuntimeError('missing native file observation receipt')
        raw_stage, _, _, _, _, data, symbol = value
        stage = IoStage(raw_stage)
        if stage is IoStage.ENCODING:
            # A strict UTF-8 decode reconstructs the public UnicodeDecodeError;
            # the native validator retains the chunk containing the bad bytes.
            data.decode('utf-8')
            raise RuntimeError('native encoding failure without invalid bytes')
        if stage is not IoStage.OK:
            number = getattr(errno, symbol, errno.EIO)
            raise OSError(number, os.strerror(number), str(path))
        return value

    def read(self, path: Path) -> tuple[str, int]:
        _, _, _, mtime, _, data, _ = self._request(path, 0)
        return data.decode('utf-8'), mtime

    def stat(self, path: Path) -> FileMetadata:
        _, _, kind, mtime, size, _, _ = self._request(path, 1)
        return FileMetadata(kind, mtime, size)

    def mkdir(self, path: Path) -> None:
        self._request(path, 2)
