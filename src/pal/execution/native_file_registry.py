"""Typed codec for the shared FF-owned file registry; no Python authority map."""
from __future__ import annotations

from collections.abc import Callable
from typing import Any, Protocol, TypeAlias, TypeVar, cast, TYPE_CHECKING

from pal.execution.file_tool_contracts import (
    FileRegistryError, DeliveryValue, LogicalCode, NativeLogicalError, _status, _turn,
    _fingerprint as _fingerprint, _line as _line,
    LiveValue as LiveValue, SyncValue as SyncValue, BeginValue as BeginValue,
    AdmissionValue as AdmissionValue, FinishValue as FinishValue,
    _policy as _policy, _receipt as _receipt, _scope as _scope, _identity as _identity,
    _delivery as _delivery, retained_failure as retained_failure, sync_request as sync_request,
)
from pal.execution.native_file_operations import NativeFileOperationBinding, NativeFileOperations
from pal.execution.native_logical_state import NativeLogicalBinding, NativeLogicalState

if TYPE_CHECKING:
    from pal.execution.native_file_async import NativeFilePending


Invoke: TypeAlias = Callable[[NativeLogicalState, str, frozenset[str] | None, str, dict[str, Any]], dict[str, Any]]
T = TypeVar('T')


class NativeFileRegistryBinding(NativeFileOperationBinding, Protocol):
    def file_registry_configure(self, capacity: tuple[int]) -> tuple[int, int | None]: ...
    def file_registry_sync(self, request: SyncValue) -> tuple[int, int | None]: ...
    def file_registry_begin(self, request: BeginValue) -> tuple[int, AdmissionValue | None]: ...
    def file_registry_finish(self, request: FinishValue) -> tuple[int, int | None]: ...
    def file_registry_effect(self, request: tuple[str, str]) -> tuple[int, tuple[Any, ...] | None]: ...
    def file_registry_cancel(self, request: tuple[str, str]) -> tuple[int, bool | None]: ...
    def file_registry_close(self) -> tuple[int, int | None]: ...


class NativeFileRegistry:
    def __init__(self, binding: NativeFileRegistryBinding, *, capacity: int) -> None:
        if not callable(getattr(binding, 'file_registry_scope', None)):
            raise RuntimeError('native file registry scope capability required')
        self._binding = binding
        self._files = NativeFileOperations(binding)
        _receipt('configure file registry', binding.file_registry_configure((_turn(capacity),)))

    def cancel(self, scope: str, operation_id: str) -> bool:
        code, value = self._binding.file_registry_cancel((_scope(scope), str(operation_id)))
        _status('cancel file execution', code)
        if value is None:
            raise RuntimeError('missing native file cancellation receipt')
        return value

    def close(self) -> None:
        def close() -> None:
            _receipt('close file registry', self._binding.file_registry_close())
        self._scope_call(close, closing=True)

    def _scope_call(self, body: Callable[[], None], *, closing: bool = False) -> None:
        code, accepted = self._binding.file_registry_scope(body)
        if closing and code == LogicalCode.CLOSED:
            return
        _status('file registry scope', code)
        if accepted is not True:
            raise RuntimeError('missing native file registry scope receipt')

    def _protected(self, call: Callable[[], T]) -> T:
        return self._files.run(call)

    def sync(self, scope: object, revision: object, live: object, pending: object = (), closed: object = False,
             visible: object = None) -> dict[str, int]:
        return self._protected(lambda: self._sync(scope, revision, live, pending, closed, visible))

    def _sync(self, scope: object, revision: object, live: object, pending: object, closed: object,
              visible: object) -> dict[str, int]:
        value = sync_request(scope, revision, live, pending, closed, visible)
        _receipt('synchronize file registry', self._binding.file_registry_sync(value))
        return {'revision': value[1]}

    def execute(self, scope: object, revision: object, operation_id: str, action: str, args: object, invoke: Invoke) -> dict[str, Any]:
        return self._protected(lambda: self._execute(scope, revision, operation_id, action, args, invoke))

    def _execute(self, scope: object, revision: object, operation_id: str, action: str, args: object, invoke: Invoke) -> dict[str, Any]:
        scope = _scope(scope)
        if type(revision) is not int or revision < 0:
            raise FileRegistryError('Synchronize current file context before execution')
        code, value = self._binding.file_registry_begin((scope, _turn(revision), operation_id, action, isinstance(args, dict)))
        _status('begin file execution', code)
        if value is None:
            raise RuntimeError('missing native file execution admission')
        error, ticket, store, visible = value
        _policy(error)
        delivered = None
        try:
            backend = NativeLogicalState._registry_view(cast(NativeLogicalBinding, self._binding), store)
            if not isinstance(args, dict):
                raise RuntimeError('native file authority admitted invalid arguments')
            result = invoke(backend, scope, frozenset(visible) if visible is not None else None, action, args)
            if result.get('context_delivery'):
                delivered = _delivery(result['context_delivery'])
            return result
        except Exception as exc:
            return self.presentation_failed(scope, operation_id, exc)
        finally:
            _receipt('finish file execution', self._binding.file_registry_finish((scope, ticket, delivered)))

    def submit(self, scope: object, revision: object, operation_id: str, action: str, args: object) -> NativeFilePending:
        from pal.execution.native_file_async import AsyncFileBinding, submit_execution
        return submit_execution(self, cast(AsyncFileBinding, self._binding), scope, revision, operation_id, action, args)

    async def async_sync(self, scope: object, revision: object, live: object, pending: object = (),
                         closed: object = False, visible: object = None) -> dict[str, int]:
        from pal.execution.native_file_async import AsyncFileBinding, NativeFilePending
        call = NativeFilePending(self, cast(AsyncFileBinding, self._binding), kind=1,
            sync=sync_request(scope, revision, live, pending, closed, visible))
        result = await call.result()
        if call.interrupted is not None:
            raise call.interrupted
        # This call was constructed as a synchronization operation.
        return cast(dict[str, int], result)

    async def aclose(self) -> None:
        from pal.execution.native_file_async import AsyncFileBinding, NativeFilePending
        try:
            call = NativeFilePending(self, cast(AsyncFileBinding, self._binding), kind=2)
            await call.result()
        except NativeLogicalError as exc:
            if exc.code != LogicalCode.CLOSED:
                raise
            return
        if call.interrupted is not None:
            raise call.interrupted

    def presentation_failed(self, scope: str, operation_id: str, exc: Exception) -> dict[str, Any]:
        code, retained = self._binding.file_registry_effect((scope, operation_id))
        if code or retained is None:
            raise exc
        return retained_failure(retained, exc)
