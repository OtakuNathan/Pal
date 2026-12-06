"""Typed codec for the shared FF-owned file registry; no Python authority map."""
from __future__ import annotations

import json
from collections.abc import Callable, Mapping
from typing import Any, Protocol, TypeAlias, TypeVar, cast

from pal.execution.file_registry import FileRegistryError, _fingerprint
from pal.execution.file_state import native_file_commit_port
from pal.execution.native_file_commit import CommitRequest, CommitResult, NativeCommitBinding, NativeFileCommit
from pal.execution.native_logical_state import DeliveryValue, LogicalCode, NativeLogicalBinding, NativeLogicalState, _line, _status, _turn
from pal.execution.session_state import FileDeliveryManifest


LiveValue: TypeAlias = tuple[str, str, str, DeliveryValue]
SyncValue: TypeAlias = tuple[str, int, str, tuple[LiveValue, ...], tuple[str, ...], bool, tuple[str, ...] | None]
BeginValue: TypeAlias = tuple[str, int, str, str, bool]
AdmissionValue: TypeAlias = tuple[int, int, int, tuple[str, ...] | None]
FinishValue: TypeAlias = tuple[str, int, DeliveryValue | None]
Invoke: TypeAlias = Callable[[NativeLogicalState, str, frozenset[str] | None, str, dict[str, Any]], dict[str, Any]]
T = TypeVar('T')


class NativeFileRegistryBinding(Protocol):
    def file_registry_commit(self, request: CommitRequest) -> tuple[int, CommitResult | None]: ...
    def file_registry_scope(self, body: Callable[[], None]) -> tuple[int, bool | None]: ...
    def file_registry_configure(self, capacity: tuple[int]) -> tuple[int, int | None]: ...
    def file_registry_sync(self, request: SyncValue) -> tuple[int, int | None]: ...
    def file_registry_begin(self, request: BeginValue) -> tuple[int, AdmissionValue | None]: ...
    def file_registry_finish(self, request: FinishValue) -> tuple[int, int | None]: ...
    def file_registry_close(self) -> tuple[int, int | None]: ...


_ERRORS = ('', 'File registry is closed', 'Invalid file scope', 'File scope capacity reached',
    'Invalid file synchronization', 'Stale file synchronization revision', 'Conflicting file synchronization revision',
    'File scope is closed', 'Invalid result identity', 'Retired authority cannot be resurrected',
    'Unknown staged file result', 'Invalid file manifest', 'Committed result identity is immutable',
    'Delivery changed file identity or version', 'Delivery added complete-file authority',
    'Delivery changed inherited authority', 'Delivery added unseen source text',
    'Synchronize current file context before execution', 'Operation was already executed; query its receipt',
    'Unknown file action', 'File scope has a running operation', 'Invalid file execution ticket',
    'Retired operation cannot be staged again', 'File arguments must be an object')


def _policy(error: int) -> None:
    if type(error) is not int or not 0 <= error < len(_ERRORS):
        raise RuntimeError('unknown native file registry policy status')
    if error:
        raise FileRegistryError(_ERRORS[error])


def _receipt(operation: str, result: tuple[int, int | None]) -> None:
    code, error = result
    _status(operation, code)
    if error is None:
        raise RuntimeError('missing native file registry receipt')
    _policy(error)


def _scope(scope: object) -> str:
    if not isinstance(scope, str) or not scope or len(scope) > 512:
        raise FileRegistryError('Invalid file scope')
    return scope


def _identity(value: object) -> object:
    # Encode Python JSON-value equality for immutable result identities.
    # bool, integral float and int compare equally; list/tuple do not. Tags
    # preserve user dictionary keys without inventing a second proof policy.
    if value is None:
        return ('none',)
    if isinstance(value, str):
        return ('text', value)
    if isinstance(value, (bool, int)):
        return ('number', int(value))
    if isinstance(value, float):
        return ('number', int(value) if value.is_integer() else value)
    if isinstance(value, dict):
        return ('object', tuple((key, _identity(item)) for key, item in sorted(value.items())))
    if isinstance(value, (list, tuple)):
        return ('list' if isinstance(value, list) else 'tuple', tuple(_identity(item) for item in value))
    raise FileRegistryError('Invalid result identity')


def _delivery(value: Mapping[str, Any] | None) -> DeliveryValue:
    manifest = FileDeliveryManifest.from_dict(value)
    if manifest is None:
        raise FileRegistryError('Invalid file manifest')
    return ('', manifest.file_key, manifest.digest, _line(manifest.total_lines),
        tuple((_line(s.start_line), _line(s.end_line), _line(s.visible_start_in_line),
               _line(s.visible_end_in_line), _line(s.line_length)) for s in manifest.spans),
        manifest.empty_file, manifest.complete_file, manifest.operation, manifest.before_digest,
        tuple((_line(a), _line(b)) for a, b in manifest.inherited_ranges), manifest.parent_result_ids)


class NativeFileRegistry:
    def __init__(self, binding: NativeFileRegistryBinding, *, capacity: int) -> None:
        if not callable(getattr(binding, 'file_registry_scope', None)):
            raise RuntimeError('native file registry scope capability required')
        self._binding = binding
        self._commit = NativeFileCommit(cast(NativeCommitBinding, binding))
        _receipt('configure file registry', binding.file_registry_configure((_turn(capacity),)))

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
        # A synchronous return adapter only. The C++ scope retains the actual
        # call, including exceptions; there is no Python waiter or authority.
        result: list[T] = []
        self._scope_call(lambda: result.append(call()))
        if len(result) != 1:
            raise RuntimeError('missing native file registry callback result')
        return result[0]

    def sync(self, scope: object, revision: object, live: object, pending: object = (), closed: object = False,
             visible: object = None) -> dict[str, int]:
        return self._protected(lambda: self._sync(scope, revision, live, pending, closed, visible))

    def _sync(self, scope: object, revision: object, live: object, pending: object, closed: object,
              visible: object) -> dict[str, int]:
        scope = _scope(scope)
        if (type(revision) is not int or revision < 0 or not isinstance(live, dict)
                or type(closed) is not bool or not isinstance(pending, (list, tuple))
                or not all(isinstance(oid, str) and oid for oid in pending)
                or (visible is not None and (not isinstance(visible, (list, tuple))
                    or not all(isinstance(rid, str) and rid for rid in visible)))):
            raise FileRegistryError('Invalid file synchronization')
        fingerprint = _fingerprint([live, list(pending), closed, visible])
        values: list[LiveValue] = []
        for result, item in live.items():
            if (not isinstance(result, str) or not result or not isinstance(item, dict)
                    or not isinstance(item.get('operation_id'), str) or not item['operation_id']):
                raise FileRegistryError('Invalid result identity')
            values.append((result, item['operation_id'], json.dumps(_identity(item), separators=(',', ':')),
                           _delivery(item['manifest'])))
        _receipt('synchronize file registry', self._binding.file_registry_sync((scope, _turn(revision), fingerprint,
            tuple(values), tuple(pending), closed, tuple(visible) if visible is not None else None)))
        return {'revision': revision}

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
        commit_context = native_file_commit_port.set(self._commit)
        try:
            backend = NativeLogicalState._registry_view(cast(NativeLogicalBinding, self._binding), store)
            if not isinstance(args, dict):
                raise RuntimeError('native file authority admitted invalid arguments')
            result = invoke(backend, scope, frozenset(visible) if visible is not None else None, action, args)
            if result.get('context_delivery'):
                delivered = _delivery(result['context_delivery'])
            return result
        finally:
            native_file_commit_port.reset(commit_context)
            _receipt('finish file execution', self._binding.file_registry_finish((scope, ticket, delivered)))
