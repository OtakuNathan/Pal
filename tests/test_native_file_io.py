"""Real native registry observations with Python filesystem calls forbidden."""
from pathlib import Path

from pal.execution.file_registry import FileRegistry
from pal.execution.file_state import native_file_observation_port
from pal.execution.native_file_registry import NativeFileRegistry
from pal.execution.native_logical_state import native_logical_state
from pal.execution.file_capabilities import FileCapabilityMixin
from pal.execution.runtime import ExecutionRuntime
from pal.shared import IntrospectionCall
from pal.foundation.native_lifecycle_gate import native_lifecycle_gate
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_real_file_round_uses_native_read_stat_and_mkdir(native_module, tmp_path, monkeypatch):
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    # The native registry transacts each operation through begin/finish; a
    # read is a native read view (read and stat) and an edit or create is a
    # native mutation. The retired IO-mode request is no longer on this path.
    calls = []
    class Observed:
        def __getattr__(self, name):
            target = getattr(gate.native_transport, name)
            def observed(*args, **kwargs):
                calls.append(name)
                return target(*args, **kwargs)
            return observed
    registry = FileRegistry(native_registry=NativeFileRegistry(Observed(), capacity=64))
    source = tmp_path / 'source'
    source.write_bytes('\ufeffold\r\n'.encode())
    try:
        registry.sync('scope', 0, {})
        def forbidden(*args, **kwargs):
            raise AssertionError('modern file handler used Python file open')
        with monkeypatch.context() as patch:
            patch.setattr(Path, 'open', forbidden)
            read = registry.execute('scope', 0, 'read', 'read', {'file_path': str(source)})
            assert read['status'] == 'ok'
            registry.sync('scope', 1, {'read': {'operation_id': 'read', 'manifest': read['context_delivery']}})
            edited = registry.execute('scope', 1, 'edit', 'edit', {'file_path': str(source),
                'edits': [{'old_string': 'old', 'new_string': 'new'}]})
            assert edited['status'] == 'ok'
            created = registry.execute('scope', 1, 'create', 'write', {'file_path': str(tmp_path / 'nested' / 'new'), 'content': 'created\r\n'})
            assert created['status'] == 'ok'
        assert source.read_bytes() == '\ufeffnew\r\n'.encode()
        assert (tmp_path / 'nested' / 'new').read_bytes() == b'created\r\n'
        assert calls.count('file_registry_begin') == 3 and calls.count('file_registry_finish') == 3
        assert calls.count('file_registry_read_view') == 1 and calls.count('file_registry_mutation') == 2
        assert 'file_registry_io' not in calls
        assert native_file_observation_port.get() is None
    finally:
        registry.close()
        gate.close()


def test_invalid_utf8_does_not_deliver_snapshot_or_leave_port(native_module, tmp_path):
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    registry = FileRegistry(native_registry=NativeFileRegistry(gate.native_transport, capacity=64))
    path = tmp_path / 'binary'
    path.write_bytes(b'valid-prefix\r\n\xed\xa0\x80')
    try:
        registry.sync('scope', 0, {})
        result = registry.execute('scope', 0, 'read', 'read', {'file_path': str(path)})
        assert result['status'] == 'error'
        assert result['structured']['error_code'] == 'UNSUPPORTED_TEXT_ENCODING'
        assert not result.get('context_delivery')
        assert native_file_observation_port.get() is None
        path.write_bytes(b'valid\r\n')
        assert registry.execute('scope', 0, 'retry', 'read', {'file_path': str(path)})['status'] == 'ok'
    finally:
        registry.close()
        gate.close()


def test_resident_local_capability_uses_same_native_file_scope(native_module, tmp_path, monkeypatch):
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    backend = native_logical_state(native_module, gate)
    runtime = ExecutionRuntime(runtime_root=tmp_path / 'runtime', logical_state=backend)
    runtime.begin_tool_result_turn(turn_id='turn', scope_key='scope', input_id='input')
    path = tmp_path / 'local'
    path.write_bytes(b'old\r\n')
    tool = FileCapabilityMixin()
    def call(name, args):
        return IntrospectionCall(name=name, args=args, meta={'direct_context_id': 'turn', 'execution_runtime': runtime})
    try:
        with monkeypatch.context() as patch:
            def forbidden(*args, **kwargs):
                raise AssertionError('native resident file tool used Python file open')
            patch.setattr(Path, 'open', forbidden)
            assert tool.file_read(call('op_file_read', {'file_path': str(path)})).status == 'ok'
            assert tool.file_edit(call('op_file_edit', {'file_path': str(path),
                'edits': [{'old_string': 'old', 'new_string': 'new'}]})).status == 'ok'
            assert tool.file_write(call('op_file_write', {'file_path': str(tmp_path / 'nested' / 'new'), 'content': 'created\r\n'})).status == 'ok'
        assert path.read_bytes() == b'new\r\n'
        assert (tmp_path / 'nested' / 'new').read_bytes() == b'created\r\n'
        assert native_file_observation_port.get() is None
    finally:
        runtime.shutdown()
        backend.close()
        gate.close()
