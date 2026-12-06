"""Worker-owned file authority; delivery synchronization is revision fenced.

This module is exported with the file engine. A transport authenticates the
caller and fences the worker epoch before entering this registry.
"""
from __future__ import annotations

from dataclasses import dataclass, field
from collections.abc import Callable
import hashlib
import json
import threading

from pal.execution.file_read import FileReadTool, SessionFileVisibilityCache
from pal.execution.file_edit import FileEditTool
from pal.execution.file_write import FileWriteTool
from pal.execution.file_state import SessionFileStateCache
from pal.execution.session_state import FileDeliveryManifest, InMemoryLogicalExecutionState, LogicalExecutionStateBackend
from pal.execution.tool_facade import ToolExecutionError
from pal.shared.diagnostics import exception_reason


class FileRegistryError(ValueError):
    pass


@dataclass
class _Scope:
    backend: LogicalExecutionStateBackend
    revision: int = -1
    fingerprint: str = ''
    staged: dict = field(default_factory=dict)
    retired_results: set = field(default_factory=set)
    retired_operations: set = field(default_factory=set)
    live: dict = field(default_factory=dict)
    visible: frozenset[str] | None = None
    closed: bool = False


def _fingerprint(value: object) -> str:
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(',', ':')).encode()).hexdigest()


def _validate_proof(original, delivered):
    """Delivery can remove proof, including partial lines, but cannot add it."""
    for key in ('file_key', 'digest', 'total_lines', 'operation', 'before_digest'):
        if delivered.get(key) != original.get(key):
            raise FileRegistryError('Delivery changed file identity or version')
    for key in ('empty_file', 'complete_file'):
        if delivered.get(key) and not original.get(key):
            raise FileRegistryError('Delivery added complete-file authority')
    for key in ('inherited_ranges', 'parent_result_ids'):
        if delivered.get(key) and delivered.get(key) != original.get(key):
            raise FileRegistryError('Delivery changed inherited authority')
    for span in delivered.get('spans', ()):
        if not any(
            all(span.get(k) == source.get(k) for k in ('start_line', 'end_line', 'line_length'))
            and source['visible_start_in_line'] <= span['visible_start_in_line']
            <= span['visible_end_in_line'] <= source['visible_end_in_line']
            for source in original.get('spans', ())
        ):
            raise FileRegistryError('Delivery added unseen source text')


class FileRegistry:
    def __init__(self, *, capacity=4096, backend_factory: Callable[[], LogicalExecutionStateBackend] = InMemoryLogicalExecutionState, native_registry=None):
        self.scopes: dict[str, _Scope] = {}
        self.capacity = capacity
        self.lock = threading.RLock() if native_registry is None else None
        self._backend_factory = backend_factory
        self._closed = False
        self._native_registry = native_registry

    def cancel(self, scope: str, operation_id: str) -> bool:
        return self._native_registry.cancel(scope, operation_id) if self._native_registry is not None else False

    def close(self):
        if self._native_registry is not None:
            return self._native_registry.close()
        with self.lock:
            self._closed = True
            # Keep a failed owner reachable for explicit cleanup/retry.
            failure = None
            for scope, state in tuple(self.scopes.items()):
                try:
                    state.backend.close()
                except Exception as exc:
                    failure = failure or exc
                else:
                    del self.scopes[scope]
            if failure is not None:
                raise failure

    def _scope(self, scope):
        if self._closed:
            raise FileRegistryError('File registry is closed')
        if not isinstance(scope, str) or not scope or len(scope) > 512:
            raise FileRegistryError('Invalid file scope')
        if scope not in self.scopes:
            if len(self.scopes) >= self.capacity:
                raise FileRegistryError('File scope capacity reached')
            self.scopes[scope] = _Scope(backend=self._backend_factory())
        return self.scopes[scope]

    def sync(self, scope, revision, live, pending=(), closed=False, visible=None):
        if self._native_registry is not None:
            return self._native_registry.sync(scope, revision, live, pending, closed, visible)
        with self.lock:
            state = self._scope(scope)
            if (type(revision) is not int or revision < 0 or not isinstance(live, dict)
                    or type(closed) is not bool or not isinstance(pending, (list, tuple))
                    or not all(isinstance(oid, str) and oid for oid in pending)
                    or (visible is not None and (not isinstance(visible, (list, tuple))
                        or not all(isinstance(rid, str) and rid for rid in visible)))):
                raise FileRegistryError('Invalid file synchronization')
            fingerprint = _fingerprint([live, list(pending), closed, visible])
            if revision < state.revision:
                raise FileRegistryError('Stale file synchronization revision')
            if revision == state.revision:
                if fingerprint != state.fingerprint:
                    raise FileRegistryError('Conflicting file synchronization revision')
                return {'revision': revision}
            if state.closed or closed and (live or pending):
                raise FileRegistryError('File scope is closed')
            backend = self._backend_factory()
            committed = False
            try:
                backend.begin_input(execution_lifetime_id=scope, input_id=scope)
                for result_id, item in live.items():
                    if (not isinstance(result_id, str) or not result_id or not isinstance(item, dict)
                            or not isinstance(item.get('operation_id'), str) or not item['operation_id']):
                        raise FileRegistryError('Invalid result identity')
                    oid = item['operation_id']
                    if result_id in state.retired_results or oid in state.retired_operations:
                        raise FileRegistryError('Retired authority cannot be resurrected')
                    original = state.staged.get(oid)
                    if original is None:
                        raise FileRegistryError('Unknown staged file result')
                    manifest = FileDeliveryManifest.from_dict(item['manifest'])
                    if manifest is None:
                        raise FileRegistryError('Invalid file manifest')
                    delivery = manifest.to_dict()
                    _validate_proof(original, delivery)
                    if result_id in state.live and state.live[result_id] != item:
                        raise FileRegistryError('Committed result identity is immutable')
                    delivery['result_id'] = result_id
                    backend.record_delivery(execution_lifetime_id=scope, delivery=delivery)
                keep = set(pending) | {item['operation_id'] for item in live.values()}
                if keep & state.retired_operations:
                    raise FileRegistryError('Retired operation cannot be staged again')
                state.retired_results.update(set(state.live) - set(live))
                state.retired_operations.update(set(state.staged) - keep)
                state.staged = {oid: manifest for oid, manifest in state.staged.items() if oid in keep}
                state.live = json.loads(json.dumps(live))
                state.visible = frozenset(visible) if visible is not None else None
                previous = state.backend
                state.backend = backend
                state.revision, state.fingerprint, state.closed = revision, fingerprint, closed
                committed = True
                previous.close()
                return {'revision': revision}
            finally:
                if not committed:
                    backend.close()

    def submit(self, scope, revision, operation_id, action, args):
        if self._native_registry is None:
            raise RuntimeError('native asynchronous file authority required')
        return self._native_registry.submit(scope, revision, operation_id, action, args)

    async def async_sync(self, scope, revision, live, pending=(), closed=False, visible=None):
        if self._native_registry is None:
            raise RuntimeError('native asynchronous file authority required')
        return await self._native_registry.async_sync(scope, revision, live, pending, closed, visible)

    async def aclose(self):
        if self._native_registry is None:
            raise RuntimeError('native asynchronous file authority required')
        await self._native_registry.aclose()

    def execute(self, scope, revision, operation_id, action, args):
        if self._native_registry is not None:
            return self._native_registry.execute(scope, revision, operation_id, action, args, _invoke_file)
        with self.lock:
            state = self._scope(scope)
            if type(revision) is not int or state.closed or revision != state.revision or revision < 0:
                raise FileRegistryError('Synchronize current file context before execution')
            if not isinstance(args, dict):
                raise FileRegistryError('File arguments must be an object')
            if operation_id in state.retired_operations or operation_id in state.staged:
                raise FileRegistryError('Operation was already executed; query its receipt')
            payload = _invoke_file(state.backend, scope, state.visible, action, args)
            if payload.get('context_delivery'):
                state.staged[operation_id] = payload['context_delivery']
            return payload


def _invoke_file(backend, scope, visible, action, args):
    context = backend.context(scope)
    cache = SessionFileStateCache(backend, context, visible)
    if action == 'read':
        tool = FileReadTool(cache=cache,
            visibility_cache=SessionFileVisibilityCache(backend, context, visible),
            visibility_scope=scope, defer_delivery=True)
    elif action == 'edit':
        tool = FileEditTool(cache=cache)
    elif action == 'write':
        tool = FileWriteTool(cache=cache)
    else:
        raise FileRegistryError('Unknown file action')
    try:
        result = tool.invoke(args)
    except ToolExecutionError as exc:
        return _execution_error(exc)
    return _capability_payload(result)


def _execution_error(exc):
    reason = exception_reason(exc)
    return {'status': 'error', 'llm_text': reason, 'text': reason,
        'structured': {'error_code': exc.error_code, **exc.details},
        'effect_receipt': {'outcome': exc.effect_receipt.outcome,
            'receipt': exc.effect_receipt.receipt} if exc.effect_receipt else None,
        'recovery_hint': exc.recovery_hint}


def _capability_payload(result):
    # Both Pal and standalone result types are dataclasses. Receipt is
    # a facade model only in Pal, so serialize that boundary explicitly.
    payload = {'status': result.status, 'llm_text': result.llm_text,
        'text': result.text, 'structured': result.structured,
        'recovery_hint': result.recovery_hint, 'context_delivery': result.context_delivery}
    receipt = result.effect_receipt
    payload['effect_receipt'] = ({'outcome': receipt.outcome, 'receipt': receipt.receipt}
                                 if receipt else None)
    return payload
