"""The shared service owns observation, authority, planning and physical effects."""
from pathlib import Path

import pytest

from pal.execution.file_registry import FileRegistry, FileRegistryError
from pal.execution.native_file_registry import NativeFileRegistry
from tests.test_native_file_text import binding  # noqa: F401
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_mutations_do_not_orchestrate_python_preimages(binding, tmp_path, monkeypatch):
    from pal.execution import file_state, native_file_text
    from pal.execution.native_logical_state import NativeLogicalState
    path = tmp_path/'source'
    path.write_bytes('one\ntwo\n'.encode())
    registry = FileRegistry(native_registry=NativeFileRegistry(binding, capacity=64))
    try:
        registry.sync('scope', 0, {})
        read = registry.execute('scope', 0, 'read', 'read', {'file_path':str(path)})
        registry.sync('scope', 1, {'seen':{'operation_id':'read','manifest':read['context_delivery']}})
        def forbidden(*args, **kwargs):
            raise AssertionError('Python must not observe, authorize, plan or coordinate the native mutation')
        for name in ('get_valid_state', '__contains__', 'mark_read'):
            monkeypatch.setattr(file_state.SessionFileStateCache, name, forbidden)
        for name in ('read_utf8_snapshot', 'atomic_compare_and_swap_utf8', 'content_digest'):
            monkeypatch.setattr(file_state, name, forbidden)
        for name in ('prepare_write', 'prepare_edit', 'remember'):
            monkeypatch.setattr(native_file_text, name, forbidden)
        for name in ('file_grant', 'file_text_plan', 'set_file_snapshot'):
            monkeypatch.setattr(NativeLogicalState, name, forbidden)
        edited = registry.execute('scope', 1, 'edit', 'edit', {'file_path':str(path), 'edits':[
            {'old_string':'two', 'new_string':'new'}, {'old_string':'absent','new_string':'failed'}]})
        assert edited['status'] == 'ok' and edited['structured']['applied_edit_indices'] == [0]
        registry.sync('scope', 2, {'seen':{'operation_id':'read','manifest':read['context_delivery']},
            'edited':{'operation_id':'edit','manifest':edited['context_delivery']}})
        written = registry.execute('scope', 2, 'write', 'write', {'file_path':str(path), 'content':'final\r\n尾😀'})
        assert written['status'] == 'ok' and path.read_bytes() == 'final\r\n尾😀'.encode()
    finally:
        registry.close()


def test_native_receipt_survives_result_conversion_and_rejects_replay(binding, tmp_path):
    class FailedPresentation:
        def __getattr__(self, name):
            return getattr(binding, name)
        def file_registry_mutation(self, request):
            code, result = binding.file_registry_mutation(request)
            assert code == 0 and result[3][3]
            raise MemoryError('injected after native completion, before result presentation')
    registry = FileRegistry(native_registry=NativeFileRegistry(FailedPresentation(), capacity=64))
    path = tmp_path/'new'/'source'
    try:
        registry.sync('scope', 0, {})
        result = registry.execute('scope', 0, 'write', 'write', {'file_path':str(path),'content':'applied'})
        assert path.read_text() == 'applied'
        assert result['structured']['error_code'] == 'FILE_PRESENTATION_FAILED'
        assert result['effect_receipt']['outcome'] == 'applied'
        assert result['structured']['directory_synced'] and result['structured']['work_started']
        code, retained = binding.file_registry_effect(('scope','write'))
        assert code == 0 and retained[3:5] == (True, True)
        assert binding.file_registry_effect(('other-scope','write')) == (0,None)
        assert binding.file_registry_effect(('scope','other-operation')) == (0,None)
        with pytest.raises(FileRegistryError, match='already executed'):
            registry.execute('scope', 0, 'write', 'write', {'file_path':str(path),'content':'replay'})
        registry.sync('scope', 1, {}, ('write',))
        assert binding.file_registry_effect(('scope','write')) == (code,retained)
        registry.sync('scope', 2, {})
        assert binding.file_registry_effect(('scope','write')) == (0,None)
        with pytest.raises(FileRegistryError, match='already executed'):
            registry.execute('scope', 2, 'write', 'write', {'file_path':str(path),'content':'replay'})
        assert path.read_text() == 'applied'
    finally:
        registry.close()
