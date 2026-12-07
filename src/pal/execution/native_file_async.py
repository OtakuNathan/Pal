"""Async Portal presentation transport for the shared FF-owned file service.

The notification socket carries wake hints only. Native retained slots own
admission, ordering, cancellation, effects and metadata completion. A cancelled
Python waiter still drains its accepted native operation before its journal
can be settled or its file owner closed.
"""
from __future__ import annotations

import asyncio
import os
from pathlib import Path
import socket
from typing import Any, Protocol, TypeAlias

from pal.execution.contracts import CapabilityResult
from pal.execution.file_tool_contracts import FileRegistryError, _capability_payload, _execution_error
from pal.execution.file_state import file_commit_port
from pal.execution.native_file_registry import NativeFileRegistry, BeginValue, SyncValue, retained_failure, _delivery, _policy, _scope
from pal.execution.native_file_read import ReadRequest, read_request, present_read
from pal.execution.native_file_mutation import (MutationRequest, HelperPrepared,
    mutation_request, present_mutation, invoke_helper, finish_helper_reply, _before_effect)
from pal.execution.file_tool_contracts import DeliveryValue, LogicalCode, NativeLogicalError, _status, _turn
from pal.execution.tool_facade import ToolExecutionError

Ticket: TypeAlias = tuple[int, int]
Request: TypeAlias = tuple[int, BeginValue, ReadRequest | None, MutationRequest | None, SyncValue | None, bool, int]
Output: TypeAlias = tuple[int, int, int, Any]
Feedback: TypeAlias = tuple[Ticket, int, DeliveryValue | None, int, bool]


class AsyncFileBinding(Protocol):
    def file_registry_submit(self, request: Request) -> tuple[int, Ticket]: ...
    def file_registry_take(self, ticket: Ticket) -> tuple[int, Output | None]: ...
    def file_registry_feedback(self, feedback: Feedback) -> tuple[int, bool | None]: ...
    def file_registry_cancel(self, request: tuple[str, str]) -> tuple[int, bool | None]: ...


class NativeFilePending:
    """One owning Portal call and its notification descriptor; single consumer."""

    def __init__(self, registry: NativeFileRegistry | None, binding: AsyncFileBinding, *, kind: int,
                 begin: BeginValue = ('', 0, '', '', True), read: ReadRequest | None = None,
                 mutation: MutationRequest | None = None, sync: SyncValue | None = None,
                 path: Path | None = None, early: CapabilityResult | Exception | None = None,
                 edits: list[Any] | None = None, file_path: str = '', failures: dict[int, CapabilityResult] | None = None):
        self.registry, self.binding = registry, binding
        self.kind, self.begin, self.path = kind, begin, path
        self.early, self.edits, self.file_path, self.failures = early, edits, file_path, failures
        self.lock_root = Path(os.fsdecode(mutation[4][1])) if mutation is not None else Path('.')
        self.bucket = mutation[4][2] if mutation is not None else 0
        self.revision = sync[1] if sync is not None else 0
        self.interrupted: asyncio.CancelledError | None = None
        self._last: Output | None = None
        self._socket, peer = socket.socketpair()
        self._socket.setblocking(False)
        peer.setblocking(False)
        try:
            code, self.ticket = binding.file_registry_submit((kind, begin, read, mutation, sync,
                mutation is not None and file_commit_port.get() is not None, peer.fileno()))
            if kind in (0, 3):
                _before_effect('submit native asynchronous file operation', code)
            else:
                _status('submit native asynchronous file operation', code)
        except BaseException:
            self._socket.close()
            raise
        finally:
            peer.close()

    def __del__(self):
        channel = getattr(self, '_socket', None)
        if channel is not None:
            channel.close()

    def _feedback(self, kind: int = 0, delivery: DeliveryValue | None = None,
                  helper_kind: int = 0, synced: bool = False) -> None:
        code, accepted = self.binding.file_registry_feedback((self.ticket, kind, delivery, helper_kind, synced))
        _status('submit native file completion metadata', code)
        if accepted is not True:
            raise RuntimeError('missing native file completion metadata admission')

    async def _next(self) -> Output:
        loop = asyncio.get_running_loop()
        while True:
            # The native slot, not a wake byte or a Python waiter, owns readiness.
            # A cancelled sock_recv may consume a byte before its task resumes;
            # probing the retained slot also handles that cancellation race.
            code, value = self.binding.file_registry_take(self.ticket)
            if code != LogicalCode.STALE:
                _status('take native file completion', code)
                if value is None:
                    raise RuntimeError('missing native asynchronous file completion')
                self._last = value
                return value
            try:
                hint = await loop.sock_recv(self._socket, 1)
            except asyncio.CancelledError as exc:
                self.interrupted = self.interrupted or exc
                if self.kind in (0, 3):
                    code, _ = self.binding.file_registry_cancel((self.begin[0], self.begin[2]))
                    _status('cancel native asynchronous file execution', code)
                continue
            if hint == b'\x01':
                continue
            if hint == b'\x03':
                if self.kind in (0, 3):
                    _before_effect('admit native file notification', LogicalCode.CLOSED)
                _status('admit native file notification', LogicalCode.CLOSED)
            if hint == b'\x02':
                if self.kind in (0, 3):
                    _before_effect('admit native file notification', LogicalCode.UNAVAILABLE)
                raise FileRegistryError('Native file notification admission refused')
            if not hint:
                # A final result may have been published just before EOF.
                code, value = self.binding.file_registry_take(self.ticket)
                if code == LogicalCode.OK and value is not None:
                    self._last = value
                    return value
                _status('join native file notification', code)
                raise RuntimeError('native file completion channel closed without a retained receipt')
            raise RuntimeError('invalid native file wake hint')

    async def _present(self, output: Output) -> CapabilityResult:
        code, policy, tag, value = output
        _policy(policy)
        if tag == 1:
            if self.path is None and not (value[-1] or value[0] == 7):
                raise RuntimeError('native read completion omitted its presentation path')
            return present_read(self.path if self.path is not None else '', code, value)
        _before_effect('execute native file operation', code)
        if tag == 2 and value[3][5] and (self.early is not None or self.path is None):
            from pal.execution.native_file_commit import NativeFileCommit
            NativeFileCommit.cancelled(str(self.path) if self.path is not None else '', value[3])
        if isinstance(self.early, Exception):
            raise self.early
        if self.early is not None:
            return self.early
        if self.path is None:
            raise RuntimeError('native file completion omitted its presentation path')
        host_error = None
        if tag == 3:
            prepared: HelperPrepared = value
            self._feedback(1)
            code, policy, tag, value = await self._next()
            _before_effect('claim native protected file intent', code)
            _policy(policy)
            if tag == 4:
                accepted, _ = value
                if not accepted:
                    raise RuntimeError('native helper claim omitted its typed refusal')
                kind, synced, host_error = invoke_helper(self.path, prepared)
                try:
                    self._feedback(2, helper_kind=kind, synced=synced)
                    code, policy, tag, value = await self._next()
                    _policy(policy)
                except Exception as exc:
                    # The host call has returned. Losing the metadata bridge
                    # cannot erase its confirmed physical receipt or retry it.
                    try:
                        completion_code = exc.code if isinstance(exc, NativeLogicalError) else LogicalCode.INDETERMINATE
                        finish_helper_reply(self.path, prepared, self.edits, completion_code,
                            None, kind, synced, host_error)
                    except ToolExecutionError as failure:
                        failure.details['native_completion_error'] = str(exc)
                        raise failure from exc
                    raise
                value, host_error = finish_helper_reply(self.path, prepared, self.edits, code,
                    value if tag == 2 else None, kind, synced, host_error)
        if tag != 2:
            raise RuntimeError('unexpected native file execution completion')
        result = present_mutation(self.path, value, edits=self.edits,
            lock_root=self.lock_root, bucket=self.bucket, host_error=host_error)
        if isinstance(result, CapabilityResult):
            return result
        if self.begin[3] == 'write':
            from pal.execution.file_write import _ok
            return _ok(self.path, result.plan.content, old_content='', created=result.created,
                parent_result_ids=result.parents, plan=result.plan)
        from pal.execution.file_edit import FileEditTool, _batch_error
        from pal.execution.file_state import FileState
        failures = dict(self.failures or {})
        failures.update(result.plan.errors(result.covered))
        if not result.plan.match_count:
            return _batch_error(self.file_path, failures)
        state = FileState(content='', mtime_ns=0, covered_ranges=result.covered, authority_result_ids=result.parents)
        return FileEditTool._present(self.file_path, self.path, self.edits or [], failures,
            state, '', result.plan.content, list(result.plan.applied), result.plan)

    async def _failure(self, error: Exception) -> dict[str, Any]:
        try:
            self._feedback(3)
            code, policy, tag, value = await self._next()
            _status('query original native physical file receipt', code)
            _policy(policy)
        except Exception as query_error:
            raise error from query_error
        if tag != 5 or value is None:
            raise error
        return retained_failure(value, error)

    async def result(self, *, capability: bool = False) -> Any:
        delivery = None
        payload: dict[str, Any] | None = None
        presented: CapabilityResult | None = None
        try:
            try:
                output = await self._next()
                if self.kind in (1, 2):
                    _status('complete native file synchronization', output[0])
                    _policy(output[1])
                    return {'revision': self.revision} if self.kind == 1 else None
                try:
                    presented = await self._present(output)
                    if capability:
                        return presented
                    payload = _capability_payload(presented)
                except ToolExecutionError as exc:
                    if capability:
                        raise
                    payload = _execution_error(exc)
                if payload.get('context_delivery'):
                    delivery = _delivery(payload['context_delivery'])
                return payload
            except ToolExecutionError as exc:
                if capability or self.kind in (1, 2):
                    raise
                payload = _execution_error(exc)
                return payload
            except Exception as exc:
                if self.kind in (1, 2):
                    raise
                payload = await self._failure(exc)
                return as_capability(payload) if capability else payload
        finally:
            try:
                # Only a final value may finish registry metadata. Unclaimed
                # helper intents are instead released by the native EOF route.
                if self._last is not None and self._last[2] not in (3, 4):
                    try:
                        self._feedback(delivery=delivery)
                        ack = await self._next()
                        _status('finish native file execution metadata', ack[0])
                        _policy(ack[1])
                    except Exception as exc:
                        if presented is not None and payload is None:
                            payload = _capability_payload(presented)
                        if self.kind in (1, 2) or payload is None:
                            raise
                        recovered = await self._failure(exc)
                        # The physical operation and any partial edit report
                        # survive failure of the final metadata acknowledgement.
                        original = payload.get('structured') or {}
                        for key in ('file_path', 'applied_edit_indices', 'failed_edits', 'bytes_written', 'created', 'operation'):
                            if key in original:
                                recovered['structured'][key] = original[key]
                        text = payload.get('llm_text') or payload.get('text')
                        if isinstance(text, str) and text:
                            recovered['llm_text'] += '\nOriginal operation result:\n' + text
                            recovered['text'] = recovered['llm_text']
                        return as_capability(recovered) if capability else recovered
            finally:
                self._socket.close()


def submit_execution(registry: NativeFileRegistry | None, binding: AsyncFileBinding, scope: object,
                     revision: object, operation_id: str, action: str, args: object, *, store: int = 0,
                     cache_visible: frozenset[str] | None = None, display_visible: frozenset[str] | None = None,
                     defer: bool = True) -> NativeFilePending:
    scope = _scope(scope)
    if type(revision) is not int or revision < 0:
        raise FileRegistryError('Synchronize current file context before execution')
    begin: BeginValue = (scope, _turn(revision), operation_id, action, isinstance(args, dict))
    read: ReadRequest | None = None
    mutation: MutationRequest | None = None
    path: Path | None = None
    early: CapabilityResult | Exception | None = None
    edits: list[Any] | None = None
    failures: dict[int, CapabilityResult] | None = None
    file_path = ''
    if isinstance(args, dict):
        if action == 'edit' and isinstance(args.get('edits'), list):
            args = {**args, 'edits': [dict(item) if isinstance(item, dict) else item for item in args['edits']]}
        try:
            if action == 'read':
                from pal.execution.file_read import _prepare_read, _requested_blocks, _used_explicit_ranges
                read_input = _prepare_read(args)
                if isinstance(read_input, CapabilityResult):
                    early = read_input
                else:
                    path, offset, limit = read_input
                    read = read_request(store, path, session=scope, offset=offset, blocks=_requested_blocks(args, offset, limit),
                        multi=_used_explicit_ranges(args), defer=defer, cache_visible=cache_visible, display_visible=display_visible)
            elif action == 'write':
                from pal.execution.file_write import _prepare_write
                write_input = _prepare_write(args)
                if isinstance(write_input, CapabilityResult):
                    early = write_input
                else:
                    path, content = write_input
                    mutation = mutation_request(store, path, session=scope, content=content, edits=None, visible=cache_visible)
            elif action == 'edit':
                from pal.execution.file_edit import _prepare_edit, _err
                from pal.execution.file_state import resolve_file_path
                from pal.shared import RuntimeStatus
                edit_input = _prepare_edit(args)
                if isinstance(edit_input, CapabilityResult):
                    early = edit_input
                else:
                    file_path, edits, failures = edit_input
                    try:
                        path = resolve_file_path(file_path)
                    except (OSError, ValueError) as exc:
                        early = _err(RuntimeStatus.ERROR, str(exc), error_code='READ_FAILED', file_path=file_path)
                    else:
                        mutation = mutation_request(store, path, session=scope, content='', edits=edits, visible=cache_visible)
        except Exception as exc:
            # Native scope/revision/action policy still has the same precedence
            # over a tool input diagnostic as the synchronous shared contract.
            early = exc
    return NativeFilePending(registry, binding, kind=3 if store else 0, begin=begin, read=read, mutation=mutation,
        path=path, early=early, edits=edits, file_path=file_path, failures=failures)


def as_capability(payload: dict[str, Any]) -> CapabilityResult:
    from pal.execution.tool_facade import EffectReceipt, EffectOutcome
    value = payload.get('effect_receipt')
    receipt = EffectReceipt(outcome=EffectOutcome(value['outcome']), receipt=value['receipt']) if value is not None else None
    return CapabilityResult(status=payload['status'], text=payload.get('text', ''), llm_text=payload['llm_text'],
        structured=payload.get('structured'), effect_receipt=receipt, recovery_hint=payload.get('recovery_hint', ''),
        context_delivery=payload.get('context_delivery'))
