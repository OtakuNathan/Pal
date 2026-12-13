"""Actual Pal async tools use the shared FF owner and existing logical store."""
from __future__ import annotations

import asyncio
import os
from pathlib import Path

import pytest

from pal.execution.file_capabilities import FileCapabilityMixin
from pal.execution.file_read import FileReadTool
from pal.execution.file_write import FileWriteTool
from pal.execution.file_edit import FileEditTool
from pal.execution.native_logical_state import LogicalCode
from pal.execution.runtime import ExecutionRuntime
from pal.execution.tool_facade import EffectOutcome, ToolExecutionError, ToolRejectedError
from pal.shared import IntrospectionCall
from pal.shared.tool_protocol import new_tool_call
from tests.test_native_logical_execution import backend, owner  # noqa: F401
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def runtime(backend, owner, native_module, tmp_path):
    assert native_module.EXECUTION_FILE_ASYNC_ENABLED == 2
    value = ExecutionRuntime(runtime_root=tmp_path / 'runtime', lifecycle_gate=owner, logical_state=backend)
    value.begin_tool_result_turn(turn_id='turn', scope_key='session', input_id='input')
    try:
        yield value
    finally:
        value.shutdown()


def call(runtime, action, path, **args):
    return IntrospectionCall(name=f'op_file_{action}', args={'file_path': str(path), **args},
        meta={'execution_runtime': runtime, 'turn_id': 'turn'})


def forbidden(*args, **kwargs):
    raise AssertionError('native async tool entered the synchronous file orchestration')


def test_real_capability_async_entrypoint_requires_actual_l1_delivery(runtime, tmp_path, monkeypatch):
    path = tmp_path / 'source'
    path.write_text('one\ntwo\n')
    tools = FileCapabilityMixin()
    monkeypatch.setattr(asyncio, 'to_thread', forbidden)
    monkeypatch.setattr(runtime.logical_state, 'run_file_operation', forbidden)
    for kind in (FileReadTool, FileWriteTool, FileEditTool):
        monkeypatch.setattr(kind, 'invoke', forbidden)

    async def run():
        read = await tools.file_read_async(call(runtime, 'read', path))
        assert read.status == 'ok' and 'two' in read.text and read.context_delivery
        with pytest.raises(ToolRejectedError) as missing:
            await tools.file_write_async(call(runtime, 'write', path, content='refused'))
        assert missing.value.error_code == 'NOT_READ'
        assert path.read_text() == 'one\ntwo\n'
        runtime.commit_tool_delivery(turn_id='turn', context_delivery=read.context_delivery, result_id='read-result')
        runtime.execution_sessions.set_visible_results('turn', ('read-result',))
        edited = await tools.file_edit_async(call(runtime, 'edit', path,
            edits=[{'old_string': 'two', 'new_string': '中😀'}]))
        assert edited.status == 'ok' and edited.structured['applied_edit_indices'] == [0]
        assert path.read_text() == 'one\n中😀\n'
        runtime.commit_tool_delivery(turn_id='turn', context_delivery=edited.context_delivery, result_id='edited-result')
        runtime.execution_sessions.set_visible_results('turn', ('read-result', 'edited-result'))
        written = await tools.file_write_async(call(runtime, 'write', path, content='final\r\n'))
        assert written.status == 'ok' and path.read_bytes() == b'final\r\n'
    asyncio.run(asyncio.wait_for(run(), 10))


def test_async_snapshot_read_keeps_snapshot_pin_and_never_authorizes_source_edit(runtime, tmp_path):
    source = tmp_path / 'source'
    source.write_text('old value\n')
    ref = runtime.result_snapshots.capture(source.read_text(), call_id='output', lifetime='session')
    tool_call = new_tool_call(name='read_file', args={'file_path': ref.path})
    tools = FileCapabilityMixin()

    async def run():
        request = call(runtime, 'read', ref.path)
        request.meta['tool_call'] = tool_call
        read = await tools.file_read_async(request)
        assert read.status == 'ok' and read.snapshot_refs == (ref,) and read.context_delivery is None
        assert Path(ref.path).is_file()
        with pytest.raises(ToolRejectedError) as immutable:
            await tools.file_edit_async(call(runtime, 'edit', ref.path,
                edits=[{'old_string': 'old', 'new_string': 'new'}]))
        assert immutable.value.error_code == 'immutable_result_snapshot'
        with pytest.raises(ToolRejectedError) as no_grant:
            await tools.file_edit_async(call(runtime, 'edit', source,
                edits=[{'old_string': 'old', 'new_string': 'new'}]))
        assert no_grant.value.error_code == 'NOT_READ'
        assert source.read_text() == 'old value\n'
    try:
        asyncio.run(asyncio.wait_for(run(), 10))
    finally:
        runtime.result_snapshots.finish_delivery(lifetime='session', call_id=tool_call.call_id)


def test_async_protected_callback_uses_native_intent_and_original_partial_edit(runtime, tmp_path, monkeypatch):
    import threading
    from pal.execution.file_state import file_commit_port
    from tests.test_native_file_helper import helper_server
    path = tmp_path / 'protected'
    path.write_bytes(b'one\ntwo\n')
    tools = FileCapabilityMixin()
    monkeypatch.setattr(runtime.logical_state, 'run_file_operation', forbidden)

    async def run():
        read = await tools.file_read_async(call(runtime, 'read', path))
        runtime.commit_tool_delivery(turn_id='turn', context_delivery=read.context_delivery, result_id='read-result')
        runtime.execution_sessions.set_visible_results('turn', ('read-result',))
        with helper_server([path], monkeypatch) as (commit, calls):
            token = file_commit_port.set(commit)
            try:
                edited = await tools.file_edit_async(call(runtime, 'edit', path, edits=[
                    {'old_string': 'two', 'new_string': 'new'}, {'old_string': 'absent', 'new_string': 'no'}]))
            finally:
                file_commit_port.reset(token)
            assert edited.status == 'ok' and edited.structured['applied_edit_indices'] == [0]
            assert len(edited.structured['failed_edits']) == 1
            assert path.read_text() == 'one\nnew\n'
            assert len(calls) == 1 and calls[0][0] == threading.get_ident()
            assert calls[0][2] == {'expected_content': 'one\ntwo\n', 'new_content': 'one\nnew\n'}
    asyncio.run(asyncio.wait_for(run(), 10))


@pytest.mark.parametrize('failure', ('presentation', 'take-conversion', 'metadata-admission', 'metadata-take'))
def test_original_ticket_recovers_applied_effect_without_replay(runtime, tmp_path, monkeypatch, failure):
    import pal.execution.native_file_async as adapter
    original = runtime.logical_state._binding

    class Fault:
        failed = False
        submitted = 0
        queries = 0
        ack = False

        def __getattr__(self, name):
            return getattr(original, name)

        def file_registry_submit(self, request):
            self.submitted += 1
            return original.file_registry_submit(request)

        def file_registry_feedback(self, request):
            if request[1] == 3:
                self.queries += 1
            if request[1] == 0:
                self.ack = True
                if failure == 'metadata-admission' and not self.failed:
                    self.failed = True
                    return LogicalCode.FULL, None
            return original.file_registry_feedback(request)

        def file_registry_take(self, ticket):
            value = original.file_registry_take(ticket)
            if value[0] == 0 and not self.failed and (
                    failure == 'take-conversion' or (failure == 'metadata-take' and self.ack)):
                self.failed = True
                raise MemoryError('injected after native payload take')
            return value

    fault = Fault()
    monkeypatch.setattr(runtime.logical_state, '_binding', fault)
    if failure == 'presentation':
        def failed_presentation(*args, **kwargs):
            raise MemoryError('injected after physical completion')
        monkeypatch.setattr(adapter, 'present_mutation', failed_presentation)
    path = tmp_path / failure

    async def run():
        result = await runtime.logical_state.ainvoke_file_tool('write', {'file_path': str(path), 'content': 'applied'},
            session='session')
        assert result.status == 'error' and result.effect_receipt.outcome is EffectOutcome.APPLIED
        assert result.structured['error_code'] == 'FILE_PRESENTATION_FAILED'
        assert result.structured['directory_synced'] and result.structured['work_started']
        assert result.context_delivery is None and path.read_text() == 'applied'
        assert fault.submitted == 1 and fault.queries == 1
    asyncio.run(asyncio.wait_for(run(), 10))


@pytest.mark.skipif(os.name != 'posix' or not Path('/proc/self/fd').is_dir(), reason='POSIX lock observation')
def test_cancelled_pal_waiter_keeps_actual_ff_physical_receipt(runtime, tmp_path, monkeypatch):
    import fcntl
    from pal.execution.file_state import _mutation_lock_bucket, file_cache_key
    original = runtime.logical_state._binding
    path = tmp_path / 'cancelled'
    lock_root = tmp_path / 'locks'
    lock_root.mkdir()
    lock_path = lock_root / f'bucket-{_mutation_lock_bucket(file_cache_key(path)):03d}.lock'

    class Locked:
        def __getattr__(self, name):
            return getattr(original, name)

        def file_registry_submit(self, request):
            kind, begin, read, mutation, sync, helper, fd = request
            store, authority, observation, text, commit = mutation
            target, _, bucket, old, new, parents = commit
            return original.file_registry_submit((kind, begin, read,
                (store, authority, observation, text, (target, os.fsencode(lock_root), bucket, old, new, parents)),
                sync, helper, fd))

    monkeypatch.setattr(runtime.logical_state, '_binding', Locked())

    async def run():
        with lock_path.open('a+b') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            task = asyncio.create_task(runtime.logical_state.ainvoke_file_tool('write',
                {'file_path': str(path), 'content': 'applied'}, session='session'))
            try:
                async with asyncio.timeout(5):
                    while True:
                        opened = 0
                        for fd in Path('/proc/self/fd').iterdir():
                            try:
                                opened += os.readlink(fd) == str(lock_path)
                            except OSError:
                                pass
                        if opened >= 2:
                            break
                        assert not task.done()
                        await asyncio.sleep(.001)
                task.cancel('cancel original file waiter')
                await asyncio.sleep(0)
                assert not task.done()
            finally:
                fcntl.flock(lock, fcntl.LOCK_UN)
            with pytest.raises(ToolExecutionError) as cancelled:
                await task
            assert cancelled.value.error_code == 'FILE_CANCELLED'
            assert cancelled.value.effect_receipt.outcome is EffectOutcome.APPLIED
            assert path.read_text() == 'applied'
    asyncio.run(asyncio.wait_for(run(), 10))
