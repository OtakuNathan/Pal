"""Real FF cancellation through the resident binding retains committed facts."""
import os
from pathlib import Path
import threading
import time

import pytest

from pal.execution.file_registry import FileRegistry
from pal.execution.file_state import _mutation_lock_bucket, file_cache_key
from pal.execution.native_file_registry import NativeFileRegistry
from pal.foundation.native_lifecycle_gate import native_lifecycle_gate
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.skipif(os.name != 'posix' or not Path('/proc/self/fd').is_dir(), reason='POSIX lock/descriptor observation')
def test_admitted_cancel_waits_for_physical_write_and_retains_effect(native_module, tmp_path):
    import fcntl
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    lock_root = tmp_path/'locks'
    lock_root.mkdir()
    class Binding:
        def __getattr__(self, name):
            return getattr(gate.native_transport, name)
        def file_registry_commit(self, request):
            path, _, bucket, old, new, parents = request
            return gate.native_transport.file_registry_commit((path, os.fsencode(lock_root), bucket, old, new, parents))
        def file_registry_mutation(self, request):
            store, authority, observation, text, commit = request
            path, _, bucket, old, new, parents = commit
            return gate.native_transport.file_registry_mutation((store, authority, observation, text,
                (path, os.fsencode(lock_root), bucket, old, new, parents)))
    registry = FileRegistry(native_registry=NativeFileRegistry(Binding(), capacity=64))
    source = tmp_path/'source'
    source.write_text('old\n')
    registry.sync('scope', 0, {})
    read = registry.execute('scope', 0, 'read', 'read', {'file_path':str(source)})
    registry.sync('scope', 1, {'read-result': {'operation_id':'read','manifest':read['context_delivery']}})
    lock_path = lock_root/f'bucket-{_mutation_lock_bucket(file_cache_key(source)):03d}.lock'
    results, failures = [], []
    def execute():
        try:
            results.append(registry.execute('scope', 1, 'write', 'write', {'file_path':str(source),'content':'new\n'}))
        except BaseException as exc:
            failures.append(exc)
    caller = threading.Thread(target=execute)
    try:
        with lock_path.open('a+b') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            caller.start()
            try:
                deadline = time.monotonic()+5
                while True:
                    opened = 0
                    for fd in Path('/proc/self/fd').iterdir():
                        try:
                            opened += os.readlink(fd) == str(lock_path)
                        except OSError:
                            pass
                    if opened >= 2:
                        break
                    assert time.monotonic() < deadline and caller.is_alive(), failures
                    time.sleep(.001)
                assert not registry.cancel('scope', 'wrong')
                assert registry.cancel('scope', 'write')
                assert not registry.cancel('scope', 'write')
                assert caller.is_alive() and not results
            finally:
                fcntl.flock(lock, fcntl.LOCK_UN)
        caller.join(5)
        assert not caller.is_alive() and not failures
        result, = results
        assert result['structured']['error_code'] == 'FILE_CANCELLED'
        assert result['effect_receipt']['outcome'] == 'applied'
        assert result['structured']['applied'] and result['structured']['directory_synced']
        assert result['structured']['work_started'] and result['structured']['stage'] == 0
        assert not result.get('context_delivery') and source.read_text() == 'new\n'
        assert not registry.cancel('scope', 'write')
    finally:
        if caller.ident is not None:
            caller.join(5)
        registry.close()
        gate.close()
