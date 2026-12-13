"""One scoped native file adapter for resident tools and standalone registries."""
from __future__ import annotations

from collections.abc import Callable
from typing import Protocol, TypeVar

from pal.execution.file_state import native_file_commit_port, native_file_observation_port
from pal.execution.native_file_commit import NativeCommitBinding, NativeFileCommit
from pal.execution.native_file_io import NativeFileIo, NativeIoBinding
from pal.execution.native_file_read import NativeReadBinding
from pal.execution.file_edit_contracts import NativeTextBinding
from pal.execution.native_file_mutation import NativeMutationBinding
from pal.execution.file_tool_contracts import _status

T = TypeVar('T')


class NativeFileOperationBinding(NativeCommitBinding, NativeIoBinding, NativeReadBinding, NativeTextBinding, NativeMutationBinding, Protocol):
    def file_registry_scope(self, body: Callable[[], None]) -> tuple[int, bool | None]: ...


class NativeFileOperations:
    def __init__(self, binding: NativeFileOperationBinding):
        if not callable(getattr(binding, 'file_registry_scope', None)):
            raise RuntimeError('native file scope capability required')
        if not callable(getattr(binding, 'file_registry_read_view', None)):
            raise RuntimeError('native file read capability required')
        if not callable(getattr(binding, 'file_registry_text', None)):
            raise RuntimeError('native file mutation plan capability required')
        if not callable(getattr(binding, 'file_registry_cancel', None)):
            raise RuntimeError('native file cancellation capability required')
        for capability in ('file_registry_mutation', 'file_registry_effect', 'file_registry_helper_prepare', 'file_registry_helper_claim', 'file_registry_helper_finish', 'file_registry_helper_release'):
            if not callable(getattr(binding, capability, None)):
                raise RuntimeError(f'native file service capability required: {capability}')
        self._binding = binding
        self._commit = NativeFileCommit(binding)
        self._io = NativeFileIo(binding)

    def run(self, call: Callable[[], T]) -> T:
        # This list carries one synchronous ABI result; it is not a waiter,
        # cached file observation, grant or lifecycle authority.
        result: list[T] = []
        def body() -> None:
            commit = native_file_commit_port.set(self._commit)
            observation = native_file_observation_port.set(self._io)
            try:
                result.append(call())
            finally:
                try:
                    code, released = self._binding.file_registry_helper_release()
                    _status('release protected native file intents', code)
                    if released is None:
                        raise RuntimeError('missing native file helper release receipt')
                finally:
                    native_file_observation_port.reset(observation)
                    native_file_commit_port.reset(commit)
        code, accepted = self._binding.file_registry_scope(body)
        _status('file operation scope', code)
        if accepted is not True or len(result) != 1:
            raise RuntimeError('missing native file operation scope result')
        return result[0]
