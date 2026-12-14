"""Native intents own policy while the protected host callback stays on its caller."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import subprocess
import sys
import threading

import pytest

from pal.execution.file_registry import FileRegistry
from pal.execution.file_state import file_commit_port
from pal.execution.native_file_registry import NativeFileRegistry
from pal.execution.tool_facade import EffectOutcome, EffectReceipt, RetryDirective, ToolExecutionError
from tests.test_native_file_text import binding  # noqa: F401
from tests.test_native_live_bridge import native_module  # noqa: F401


@contextmanager
def helper_server(paths, monkeypatch):
    if os.name != 'posix':
        pytest.skip('protected companion uses POSIX descriptor passing')
    import socket
    from pal.execution.mounted_file_editor import commit_mounted_file
    from pal.foundation.bwrap_companion import CHANNEL_ENV
    channel, peer = socket.socketpair()
    environment = dict(os.environ)
    environment['PYTHONPATH'] = str(Path(__file__).resolve().parents[1]/'python')
    process = subprocess.Popen([sys.executable, '-B', '-m', 'pal.execution.mounted_file_editor',
        json.dumps({str(i): str(path) for i, path in enumerate(paths)})], stdin=peer,
        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, env=environment)
    peer.close()
    monkeypatch.setenv(CHANNEL_ENV, str(channel.fileno()))
    calls = []
    def invoke(path, **fields):
        calls.append((threading.get_ident(), path, fields))
        commit_mounted_file(str(paths.index(path)), **fields)
    try:
        yield invoke, calls
    finally:
        channel.close()
        _, diagnostic = process.communicate(timeout=10)
        assert process.returncode == 0, diagnostic.decode(errors='replace')


def test_native_helper_rpc_has_no_python_preimage_or_plan(binding, tmp_path, monkeypatch):
    from pal.execution import file_state, native_file_text
    from pal.execution.native_logical_state import NativeLogicalState
    path, new = tmp_path/'source', tmp_path/'new'/'source'
    path.write_bytes('one\r\ntwo 😀\n'.encode())
    registry = FileRegistry(native_registry=NativeFileRegistry(binding, capacity=64))
    try:
        registry.sync('scope', 0, {})
        read = registry.execute('scope', 0, 'read', 'read', {'file_path':str(path)})
        registry.sync('scope', 1, {'seen':{'operation_id':'read','manifest':read['context_delivery']}})
        with helper_server([path, new], monkeypatch) as (commit, calls):
            def forbidden(*args, **kwargs):
                raise AssertionError('the host bridge must not orchestrate native mutation policy')
            for name in ('get_valid_state', '__contains__', 'mark_read'):
                monkeypatch.setattr(file_state.SessionFileStateCache, name, forbidden)
            for name in ('read_utf8_snapshot', 'atomic_compare_and_swap_utf8', 'make_file_parents', 'content_digest'):
                monkeypatch.setattr(file_state, name, forbidden)
            for name in ('prepare_write', 'prepare_edit', 'remember'):
                monkeypatch.setattr(native_file_text, name, forbidden)
            for name in ('file_grant', 'file_text_plan', 'set_file_snapshot'):
                monkeypatch.setattr(NativeLogicalState, name, forbidden)
            token = file_commit_port.set(commit)
            try:
                edited = registry.execute('scope', 1, 'edit', 'edit', {'file_path':str(path),'edits':[
                    {'old_string':'two', 'new_string':'new'}, {'old_string':'absent','new_string':'failed'}]})
                assert edited['status'] == 'ok' and edited['structured']['applied_edit_indices'] == [0]
                assert calls[0][0] == threading.get_ident()
                assert calls[0][2] == {'expected_content':'one\r\ntwo 😀\n', 'new_content':'one\r\nnew 😀\n'}
                assert path.read_bytes() == 'one\r\nnew 😀\n'.encode()
                created = registry.execute('scope', 1, 'create', 'write', {'file_path':str(new),'content':'created'})
                assert created['status'] == 'ok' and new.read_text() == 'created'
                assert calls[1][2] == {'expected_content':None, 'new_content':'created', 'create_parents':True}
                assert binding.file_registry_effect(('scope','create'))[1][3:5] == (True,True)
            finally:
                file_commit_port.reset(token)
    finally:
        registry.close()


@pytest.mark.parametrize('applied_failure', [False, True])
def test_helper_failed_reply_preserves_unknown_or_applied_partial_edit(binding, tmp_path, monkeypatch, applied_failure):
    path = tmp_path/'source'; path.write_text('one\ntwo\n')
    registry = FileRegistry(native_registry=NativeFileRegistry(binding, capacity=64))
    try:
        registry.sync('scope', 0, {})
        read = registry.execute('scope', 0, 'read', 'read', {'file_path':str(path)})
        registry.sync('scope', 1, {'seen':{'operation_id':'read','manifest':read['context_delivery']}})
        with helper_server([path], monkeypatch) as (commit, _):
            def fail_after_reply(target, **fields):
                commit(target, **fields)
                if not applied_failure:
                    raise OSError('host confirmation disconnected')
                raise ToolExecutionError('confirmed replacement, then host cleanup failed', error_code='HOST_CLEANUP_FAILED',
                    retry=RetryDirective.DO_NOT_RETRY, effect_receipt=EffectReceipt(outcome=EffectOutcome.APPLIED), details={'directory_synced':True})
            token = file_commit_port.set(fail_after_reply)
            try:
                result = registry.execute('scope', 1, 'edit', 'edit', {'file_path':str(path),'edits':[
                    {'old_string':'two','new_string':'new'}, {'old_string':'missing','new_string':'failed'}]})
            finally:
                file_commit_port.reset(token)
        assert path.read_text() == 'one\nnew\n' and not result.get('context_delivery')
        assert result['effect_receipt']['outcome'] == ('applied' if applied_failure else 'unknown')
        if applied_failure:
            assert result['structured']['error_code'] == 'HOST_CLEANUP_FAILED'
            assert result['structured']['applied_edit_indices'] == [0]
            assert result['structured']['failed_edits'][0]['edit_index'] == 1
        else:
            assert result['structured']['error_code'] == 'WRITE_FAILED'
        _, retained = binding.file_registry_effect(('scope','edit'))
        assert retained[3] is applied_failure and retained[6]
    finally:
        registry.close()


def test_helper_cancel_before_claim_performs_no_host_call(binding, tmp_path):
    class CancelBeforeClaim:
        registry = None
        def __getattr__(self, name):
            return getattr(binding, name)
        def file_registry_helper_claim(self, intent):
            assert self.registry.cancel('scope','write')
            return binding.file_registry_helper_claim(intent)
    bridge = CancelBeforeClaim()
    registry = bridge.registry = FileRegistry(native_registry=NativeFileRegistry(bridge, capacity=64))
    path = tmp_path/'absent'/'source'
    def forbidden(*args, **kwargs):
        raise AssertionError('cancelled intent reached the host')
    token = file_commit_port.set(forbidden)
    try:
        registry.sync('scope', 0, {})
        result = registry.execute('scope', 0, 'write', 'write', {'file_path':str(path),'content':'new'})
        assert result['structured']['error_code'] == 'FILE_CANCELLED'
        assert result['effect_receipt']['outcome'] == 'not_started'
        assert not path.parent.exists()
    finally:
        file_commit_port.reset(token)
        registry.close()


def test_helper_claim_presentation_failure_retains_unknown_and_releases_intent(binding, tmp_path):
    class LostClaim:
        intent = 0
        def __getattr__(self, name):
            return getattr(binding, name)
        def file_registry_helper_claim(self, intent):
            self.intent = intent
            result = binding.file_registry_helper_claim(intent)
            assert result[0] == 0 and result[1][0]
            raise MemoryError('claim reply presentation failed')
    bridge = LostClaim()
    registry = FileRegistry(native_registry=NativeFileRegistry(bridge, capacity=64))
    path = tmp_path/'source'
    def forbidden(*args, **kwargs):
        raise AssertionError('unconfirmed claim reached host')
    token = file_commit_port.set(forbidden)
    try:
        registry.sync('scope', 0, {})
        result = registry.execute('scope', 0, 'write', 'write', {'file_path':str(path),'content':'new'})
        assert result['structured']['error_code'] == 'FILE_PRESENTATION_FAILED'
        assert result['effect_receipt']['outcome'] == 'unknown' and not path.exists()
        def check_released():
            assert binding.file_registry_helper_claim(bridge.intent)[0] == 5
            assert binding.file_registry_helper_release() == (0,0)
        assert binding.file_registry_scope(check_released) == (0,True)
    finally:
        file_commit_port.reset(token)
        registry.close()


def test_helper_native_completion_refusal_keeps_confirmed_applied_receipt(binding, tmp_path, monkeypatch):
    class RefuseFinish:
        def __getattr__(self, name):
            return getattr(binding, name)
        def file_registry_helper_finish(self, request):
            return 7, None  # Refused metadata admission; the host must not run again.
    registry = FileRegistry(native_registry=NativeFileRegistry(RefuseFinish(), capacity=64))
    path = tmp_path/'source'
    try:
        registry.sync('scope', 0, {})
        with helper_server([path], monkeypatch) as (commit, calls):
            token = file_commit_port.set(commit)
            try:
                result = registry.execute('scope', 0, 'write', 'write', {'file_path':str(path),'content':'new'})
            finally:
                file_commit_port.reset(token)
        assert path.read_text() == 'new' and len(calls) == 1
        assert result['effect_receipt']['outcome'] == 'applied'
        assert result['structured']['error_code'] == 'FILE_PUBLICATION_FAILED'
        assert result['structured']['native_completion_code'] == 7
        assert not result.get('context_delivery')
    finally:
        registry.close()


@pytest.mark.parametrize('host_failure', [False, True])
def test_cancelled_helper_waits_for_physical_callback_before_close(binding, tmp_path, monkeypatch, host_failure):
    path = tmp_path/'source'
    registry = FileRegistry(native_registry=NativeFileRegistry(binding, capacity=64))
    entered, release, closed = threading.Event(), threading.Event(), threading.Event()
    results, errors = [], []
    caller = closer = None
    try:
        registry.sync('scope', 0, {})
        with helper_server([path], monkeypatch) as (commit, calls):
            def held(target, **fields):
                commit(target, **fields)
                entered.set()
                assert release.wait(5)
                if host_failure:
                    raise ToolExecutionError('host cleanup failed after replacement', error_code='HOST_CLEANUP_FAILED',
                        effect_receipt=EffectReceipt(outcome=EffectOutcome.APPLIED), details={'directory_synced':True})
            def execute():
                token = file_commit_port.set(held)
                try:
                    results.append(registry.execute('scope', 0, 'write', 'write', {'file_path':str(path),'content':'applied'}))
                except BaseException as exc:
                    errors.append(exc)
                finally:
                    file_commit_port.reset(token)
            caller = threading.Thread(target=execute)
            caller.start()
            assert entered.wait(5) and path.read_text() == 'applied'
            assert calls[0][0] == caller.ident
            _, pending = binding.file_registry_effect(('scope','write'))
            assert not pending[3] and pending[6]  # Exact admitted operation, unknown until its real host receipt.
            assert not registry.cancel('scope','wrong')
            assert registry.cancel('scope','write')
            assert not registry.cancel('scope','write')
            def close():
                try:
                    registry.close()
                except BaseException as exc:
                    errors.append(exc)
                finally:
                    closed.set()
            closer = threading.Thread(target=close)
            closer.start()
            assert not closed.wait(.03) and not results
            release.set()
            caller.join(5); closer.join(5)
            assert not caller.is_alive() and not closer.is_alive() and not errors
            result, = results
            assert result['structured']['error_code'] == 'FILE_CANCELLED'
            assert result['structured']['applied'] and result['structured']['directory_synced']
            assert result['effect_receipt']['outcome'] == 'applied' and not result.get('context_delivery')
            if host_failure:
                assert result['structured']['host_error_code'] == 'HOST_CLEANUP_FAILED'
                assert 'host cleanup failed' in result['structured']['host_error']
    finally:
        release.set()
        for thread in (caller, closer):
            if thread is not None:
                thread.join(5)
        registry.close()


def test_helper_explicit_not_started_updates_original_unknown_receipt(binding, tmp_path):
    registry = FileRegistry(native_registry=NativeFileRegistry(binding, capacity=64))
    path = tmp_path/'source'
    def refused(*args, **kwargs):
        raise ToolExecutionError('host refused before submission', error_code='HOST_NOT_STARTED',
            effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED))
    token = file_commit_port.set(refused)
    try:
        registry.sync('scope', 0, {})
        result = registry.execute('scope', 0, 'write', 'write', {'file_path':str(path),'content':'new'})
        assert result['structured']['error_code'] == 'HOST_NOT_STARTED'
        assert result['effect_receipt']['outcome'] == 'not_started'
        assert not path.exists() and not result.get('context_delivery')
        code, retained = binding.file_registry_effect(('scope','write'))
        assert code == 0 and not retained[3] and not retained[6]
    finally:
        file_commit_port.reset(token)
        registry.close()


def test_helper_native_admission_failure_is_not_started(binding, tmp_path):
    class Full:
        def __getattr__(self, name):
            return getattr(binding, name)
        def file_registry_helper_prepare(self, request):
            return 8, None
    registry = FileRegistry(native_registry=NativeFileRegistry(Full(), capacity=64))
    path = tmp_path/'source'
    def forbidden(*args, **kwargs):
        raise AssertionError('refused native operation reached the host')
    token = file_commit_port.set(forbidden)
    try:
        registry.sync('scope', 0, {})
        result = registry.execute('scope', 0, 'write', 'write', {'file_path':str(path),'content':'new'})
        assert result['structured']['error_code'] == 'FILE_ADMISSION_FAILED'
        assert result['structured']['native_code'] == 8
        assert result['effect_receipt']['outcome'] == 'not_started' and not path.exists()
    finally:
        file_commit_port.reset(token)
        registry.close()


def test_unclaimed_helper_presentation_failure_preserves_read_authority(binding, tmp_path, monkeypatch):
    class LostPrepare:
        fail = True
        def __getattr__(self, name):
            return getattr(binding, name)
        def file_registry_helper_prepare(self, request):
            result = binding.file_registry_helper_prepare(request)
            if self.fail:
                raise MemoryError('prepared DTO presentation failed before claim')
            return result
    bridge = LostPrepare()
    path = tmp_path/'source'; path.write_text('before')
    registry = FileRegistry(native_registry=NativeFileRegistry(bridge, capacity=64))
    try:
        registry.sync('scope', 0, {})
        read = registry.execute('scope', 0, 'read', 'read', {'file_path':str(path)})
        registry.sync('scope', 1, {'seen':{'operation_id':'read','manifest':read['context_delivery']}})
        with helper_server([path], monkeypatch) as (commit, calls):
            token = file_commit_port.set(commit)
            try:
                with pytest.raises(MemoryError, match='before claim'):
                    registry.execute('scope', 1, 'edit', 'edit', {'file_path':str(path),'edits':[{'old_string':'before','new_string':'after'}]})
                assert path.read_text() == 'before' and not calls
                bridge.fail = False
                written = registry.execute('scope', 1, 'write', 'write', {'file_path':str(path),'content':'after'})
                assert written['status'] == 'ok' and path.read_text() == 'after' and len(calls) == 1
            finally:
                file_commit_port.reset(token)
    finally:
        registry.close()
