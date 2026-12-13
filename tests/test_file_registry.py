"""The same authorization engine is exported to standalone remote workers."""
from tests.core_factory import build_core
import copy
import os
import pytest

from pal.execution.file_registry import FileRegistry, FileRegistryError
from pal.execution.session_state import FileDeliveryManifest


def test_backend_factory_retires_replaced_and_rejected_candidates(tmp_path):
    from pal.execution.session_state import InMemoryLogicalExecutionState
    created = []
    class Backend(InMemoryLogicalExecutionState):
        closed = False
        def __init__(self):
            super().__init__()
            created.append(self)
        def close(self):
            self.closed = True
            super().close()
    registry = FileRegistry(backend_factory=Backend)
    registry.sync('scope', 0, {})
    assert len(created) == 2 and created[0].closed and not created[1].closed
    path = tmp_path / 'source.txt'
    path.write_text('visible\n')
    result = registry.execute('scope', 0, 'read', 'read', {'file_path': str(path)})
    with pytest.raises(FileRegistryError):
        registry.sync('scope', 1, {'forged': {'operation_id': 'missing', 'manifest': result['context_delivery']}})
    assert created[-1].closed and not created[1].closed
    assert registry.scopes['scope'].revision == 0
    registry.sync('scope', 1, {'result': {'operation_id': 'read', 'manifest': result['context_delivery']}})
    assert created[1].closed and not created[-1].closed
    registry.close()
    assert not registry.scopes and all(value.closed for value in created)
    with pytest.raises(FileRegistryError):
        registry.sync('new-scope', 0, {})


def test_close_retains_failed_backend_for_explicit_cleanup():
    from pal.execution.session_state import InMemoryLogicalExecutionState
    class Backend(InMemoryLogicalExecutionState):
        refuse = False
        def close(self):
            if self.refuse:
                raise RuntimeError('retirement unconfirmed')
            super().close()
    registry = FileRegistry(backend_factory=Backend)
    registry.sync('scope', 0, {})
    backend = registry.scopes['scope'].backend
    backend.refuse = True
    with pytest.raises(RuntimeError, match='retirement unconfirmed'):
        registry.close()
    assert registry.scopes['scope'].backend is backend
    with pytest.raises(FileRegistryError):
        registry.sync('scope', 1, {})
    backend.refuse = False
    registry.close()
    assert not registry.scopes


@pytest.mark.skipif(os.name == 'nt', reason='Directory fsync is not available on Windows')
def test_post_commit_failure_delivers_applied_and_failed_edit_receipts(tmp_path, monkeypatch):
    import stat
    from pal.execution import file_state

    path = tmp_path / 'source.txt'
    path.write_text('first\nsecond\n')
    registry = FileRegistry()
    registry.sync('scope', 0, {})
    read = registry.execute('scope', 0, 'read', 'read', {'file_path': str(path)})
    registry.sync('scope', 1, {'read-result': {'operation_id': 'read', 'manifest': read['context_delivery']}})
    fsync = os.fsync
    def fail_directory_sync(fd):
        if stat.S_ISDIR(os.fstat(fd).st_mode):
            raise OSError('directory durability failed')
        return fsync(fd)
    monkeypatch.setattr(file_state.os, 'fsync', fail_directory_sync)
    # Exercise the protected host commit-port contract. Native backends must
    # preserve that port; their actual fsync failures have standalone native
    # fault injection instead of relying on this Python syscall patch.
    token = file_state.file_commit_port.set(lambda target, **values:
        file_state._atomic_compare_and_swap_locked(target, **values, create_parents=False))
    try:
        result = registry.execute('scope', 1, 'edit', 'edit', {'file_path': str(path), 'edits': [
            {'old_string': 'first', 'new_string': 'changed'},
            {'old_string': 'missing', 'new_string': 'unused'},
        ]})
    finally:
        file_state.file_commit_port.reset(token)
    assert result['status'] == 'error'
    assert path.read_text() == 'changed\nsecond\n'
    assert result['effect_receipt']['outcome'] == 'applied'
    assert 'directory durability failed' in result['llm_text']
    assert '"applied_edit_indices":[0]' in result['llm_text']
    assert '"edit_index":1' in result['llm_text']
    assert 'Traceback' not in result['llm_text']
    assert result['text'] == result['llm_text']
    assert result['recovery_hint']


@pytest.mark.parametrize('target', [0, 5, 'surface', '5'])
def test_file_and_shell_target_inputs_preserve_exact_identity(target):
    from pal.execution import generated_tool_models as models
    cases = ((models.ExecutionFileCapabilitiesFileCapabilityMixinReadInput, {'file_path': 'a'}),
        (models.ExecutionFileCapabilitiesFileCapabilityMixinEditInput, {'file_path': 'a', 'edits': [{'old_string': 'a', 'new_string': 'b'}]}),
        (models.ExecutionFileCapabilitiesFileCapabilityMixinWriteInput, {'file_path': 'a', 'content': 'b'}),
        (models.ExecutionShellExecShellExecCapabilityMixinShellInput, {'cmd': 'true'}))
    for model, args in cases:
        parsed = model.model_validate({**args, 'target': target})
        assert parsed.target == target and type(parsed.target) is type(target)


@pytest.mark.parametrize('target', [True, -1, 1.5, '', None])
def test_target_inputs_reject_coercion(target):
    from pydantic import ValidationError
    from pal.execution.generated_tool_models import ExecutionFileCapabilitiesFileCapabilityMixinReadInput
    with pytest.raises(ValidationError):
        ExecutionFileCapabilitiesFileCapabilityMixinReadInput.model_validate({'file_path': 'a', 'target': target})


def test_pending_ack_partial_visibility_and_terminal_retirement(tmp_path):
    path = tmp_path / 'source.txt'
    path.write_text('first\nsecond\nthird\n')
    registry = FileRegistry()
    registry.sync('scope', 0, {}, ['read'])
    read = registry.execute('scope', 0, 'read', 'read', {'file_path': str(path), 'limit': 2})
    edit = {'file_path': str(path), 'edits': [{'old_string': 'first', 'new_string': 'changed'}]}
    assert registry.execute('scope', 0, 'unacked', 'edit', edit)['status'] != 'ok'
    live = {'result': {'operation_id': 'read', 'manifest': read['context_delivery']}}
    registry.sync('scope', 1, live)
    assert registry.execute('scope', 1, 'unseen', 'edit', {
        'file_path': str(path), 'edits': [{'old_string': 'third', 'new_string': 'secret'}]})['status'] != 'ok'
    assert registry.execute('scope', 1, 'whole', 'write', {'file_path': str(path), 'content': 'whole'})['status'] != 'ok'
    registry.sync('scope', 2, {})
    with pytest.raises(FileRegistryError):
        registry.sync('scope', 1, live)
    with pytest.raises(FileRegistryError):
        registry.sync('scope', 3, live)
    assert registry.execute('scope', 2, 'retired', 'edit', edit)['status'] != 'ok'
    with pytest.raises(FileRegistryError):
        registry.sync('scope', 3, {}, pending=['read'])
    assert path.read_text() == 'first\nsecond\nthird\n'


def test_ack_duplicates_conflicts_and_multiple_references(tmp_path):
    path = tmp_path / 'source.txt'
    path.write_text('first\nsecond\n')
    registry = FileRegistry()
    registry.sync('scope', 0, {}, ['read'])
    read = registry.execute('scope', 0, 'read', 'read', {'file_path': str(path)})
    item = {'operation_id': 'read', 'manifest': read['context_delivery']}
    live = {'one': item, 'two': item}
    assert registry.sync('scope', 1, live) == registry.sync('scope', 1, live)
    with pytest.raises(FileRegistryError):
        registry.sync('scope', 1, {})
    registry.sync('scope', 2, {'two': item})
    result = registry.execute('scope', 2, 'write', 'edit', {'file_path': str(path),
        'edits': [{'old_string': 'first', 'new_string': 'updated'}]})
    assert result['status'] == 'ok', result
    assert path.read_text() == 'updated\nsecond\n'


def test_partial_line_and_forged_proof_cannot_authorize(tmp_path):
    path = tmp_path / 'source.txt'
    path.write_text('a sufficiently long source line\n')
    registry = FileRegistry()
    registry.sync('scope', 0, {}, ['read'])
    read = registry.execute('scope', 0, 'read', 'read', {'file_path': str(path)})
    original = FileDeliveryManifest.from_dict(read['context_delivery'])
    span = original.spans[0]
    partial = original.slice(span.start_offset, span.end_offset - 2)
    item = {'operation_id': 'read', 'manifest': partial.to_dict()}
    registry.sync('scope', 1, {'partial': item})
    result = registry.execute('scope', 1, 'edit', 'edit', {'file_path': str(path),
        'edits': [{'old_string': 'sufficiently', 'new_string': 'very'}]})
    assert result['status'] != 'ok'
    forged = copy.deepcopy(item)
    forged['manifest']['spans'][0]['visible_end_in_line'] += 100
    with pytest.raises(FileRegistryError):
        registry.sync('scope', 2, {'forged': forged})


def test_external_changes_and_scope_closure(tmp_path):
    path = tmp_path / 'source.txt'
    path.write_bytes(b'\xef\xbb\xbfhello\r\nworld\r\n')
    registry = FileRegistry()
    registry.sync('scope', 0, {}, ['read'])
    read = registry.execute('scope', 0, 'read', 'read', {'file_path': str(path)})
    registry.sync('scope', 1, {'r': {'operation_id': 'read', 'manifest': read['context_delivery']}})
    path.write_bytes(b'\xef\xbb\xbfexternal\r\nworld\r\n')
    assert registry.execute('scope', 1, 'edit', 'edit', {'file_path': str(path),
        'edits': [{'old_string': 'world', 'new_string': 'changed'}]})['status'] != 'ok'
    registry.sync('scope', 2, {}, closed=True)
    assert registry.sync('scope', 2, {}, closed=True) == {'revision': 2}
    with pytest.raises(FileRegistryError):
        registry.execute('scope', 2, 'read2', 'read', {'file_path': str(path)})


def test_request_projection_suspends_grants_without_retiring_results(tmp_path):
    path = tmp_path / 'source.txt'
    path.write_text('first\nsecond\n')
    registry = FileRegistry()
    registry.sync('scope', 0, {}, ['read'])
    read = registry.execute('scope', 0, 'read', 'read', {'file_path': str(path)})
    live = {'result': {'operation_id': 'read', 'manifest': read['context_delivery']}}
    edit = {'file_path': str(path), 'edits': [{'old_string': 'first', 'new_string': 'changed'}]}
    registry.sync('scope', 1, live, visible=[])
    assert registry.execute('scope', 1, 'hidden-edit', 'edit', edit)['status'] != 'ok'
    assert registry.execute('scope', 1, 'hidden-write', 'write', {
        'file_path': str(path), 'content': 'unseen'})['status'] != 'ok'
    assert path.read_text() == 'first\nsecond\n'
    registry.sync('scope', 2, live, visible=['result'])
    assert registry.execute('scope', 2, 'visible-edit', 'edit', edit)['status'] == 'ok'


def test_local_file_tools_use_the_current_request_projection(tmp_path):
    from types import SimpleNamespace
    from tests.legacy_host.runtime import PalCore
    from pal.execution import register_with_core
    from pal.shared.tool_protocol import new_tool_call
    path = tmp_path / 'source.txt'
    path.write_text('first\nsecond\n')
    core = build_core()
    register_with_core(core.context)
    core.publish_module_capabilities('execution')
    runtime = core.context.execution_runtime
    try:
        read = runtime.execute_tool(new_tool_call(name='read_file', args={'file_path': str(path)}), turn_id='turn')
        assert read.ok, read.llm_text
        runtime.commit_tool_delivery(turn_id='turn', context_delivery=read.context_delivery, result_id='read')
        runtime.prepare_model_context(None, SimpleNamespace(turn_id='turn'), context_view=SimpleNamespace(turns={}))
        edit = {'file_path': str(path), 'edits': [{'old_string': 'first', 'new_string': 'changed'}]}
        assert not runtime.execute_tool(new_tool_call(name='edit_file', args=edit), turn_id='turn').ok
        runtime.prepare_model_context(None, SimpleNamespace(turn_id='turn'),
            context_view=SimpleNamespace(turns={'turn': SimpleNamespace(tool_results={'read': 'message'})}))
        assert runtime.execute_tool(new_tool_call(name='edit_file', args=edit), turn_id='turn').ok
    finally:
        core.close()
