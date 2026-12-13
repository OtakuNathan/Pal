"""Native text planning must preserve exact patches, edit failures and proof ranges."""
from __future__ import annotations

import difflib
import hashlib
import random
from types import SimpleNamespace

import pytest

from pal.execution.file_registry import FileRegistry
from pal.execution.native_file_registry import NativeFileRegistry
from pal.execution.session_state import FileDeliveryManifest
from pal.foundation.native_lifecycle_gate import native_lifecycle_gate
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def binding(native_module):
    assert native_module.EXECUTION_FILE_TEXT_ENABLED == 1
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    try:
        yield gate.native_transport
    finally:
        gate.close()


def summary(binding, before, after):
    result = None
    def invoke():
        nonlocal result
        code, result = binding.file_registry_text((0, '源.txt', before.encode(), after.encode(), False, (), ()))
        assert code == 0
    assert binding.file_registry_scope(invoke) == (0, True)
    assert result is not None and result[:2] == (0, 0)
    assert result[2].decode() == after
    assert result[3].decode() == ''.join(difflib.unified_diff(before.splitlines(keepends=True), after.splitlines(keepends=True),
        fromfile='源.txt', tofile='源.txt', n=3))
    assert result[4:7] == (hashlib.sha256(before.encode()).hexdigest(), hashlib.sha256(after.encode()).hexdigest(), len(after.splitlines()))


@pytest.mark.parametrize('before,after', [('', ''), ('', '中😀'), ('abc', ''), ('a\n', 'b\n'),
    ('a\r\nb\r', 'a\r\nc\r'), ('\ufeffa\u2028b\x85c\v', '\ufeffa\u2028中\x85c\v'),
    ('a\nb\na\nc\n', 'a\nc\na\nb\n'), ('a\n'*210+'old\n', 'a\n'*210+'new\n'),
    ('old\n'+'a\n'*210, 'new\n'+'a\n'*210), ('\0\n', '\0😀\n')])
def test_native_summary_exact(binding, before, after):
    summary(binding, before, after)


def test_seeded_diff_ties_and_popular_lines(binding):
    rng = random.Random(260612)
    symbols = ('a\n', 'b\n', '中😀\r\n', '\x85', '\r', '\v', '\u2028', 'x')
    for _ in range(250):
        before = ''.join(rng.choice(symbols) for _ in range(rng.randrange(60)))
        after = ''.join(rng.choice(symbols) for _ in range(rng.randrange(60)))
        summary(binding, before, after)
    for _ in range(25):
        before = ['repeat\n']*rng.randrange(198, 240)
        after = before.copy()
        for target in (before, after):
            for _ in range(7):
                target[rng.randrange(len(target))] = rng.choice(('other\n', '末😀\r\n', 'repeat\n'))
        summary(binding, ''.join(before), ''.join(after))


@pytest.mark.parametrize('content,edits,read_options', [
    ('one\ntwo\nthree\n', [{'old_string':'two','new_string':'中😀\nnew'}], {}),
    ('aaa\nend', [{'old_string':'aa','new_string':'x','replace_all':True}], {}),
    ('one\ntwo\nthree\n', [{'old_string':'one','new_string':'two'}, {'old_string':'two','new_string':'one'}], {}),
    ('one\ntwo\nthree\n', [{'old_string':'one\n','new_string':''}, {'old_string':'three','new_string':'third'}], {'offset':1,'limit':1}),
    ('\ufeffa\r\nb\u2028c\x85d', [{'old_string':'b','new_string':'😀\n中'}, {'old_string':'missing','new_string':'x'}], {}),
    ('x\nx\ny\n', [{'old_string':'x','new_string':'z'}, {'old_string':'y','new_string':'q'}], {}),
    ('abc\ndef\nghi', [{'old_string':'bc\nd','new_string':'x'}, {'old_string':'abc','new_string':'q'}, {'old_string':'ghi','new_string':'尾'}], {}),
    ('abc\ndef\n', [{'old_string':'abc','new_string':2}, {'old_string':'def','new_string':'尾'}], {}),
    ('a\nb\nc\n', [{'old_string':'b\n','new_string':''}], {'offset':2,'limit':1}),
])
def test_registry_edit_parity(binding, tmp_path, content, edits, read_options):
    path = tmp_path/'source'
    values = (FileRegistry(), FileRegistry(native_registry=NativeFileRegistry(binding, capacity=64)))
    results = []
    try:
        for registry in values:
            path.write_bytes(content.encode())
            registry.sync('scope', 0, {})
            read = registry.execute('scope', 0, 'read', 'read', {'file_path':str(path), **read_options})
            registry.sync('scope', 1, {'read-result': {'operation_id':'read', 'manifest':read['context_delivery']}})
            result = registry.execute('scope', 1, 'edit', 'edit', {'file_path':str(path),'edits':edits})
            results.append((result,path.read_bytes()))
        assert results[0] == results[1]
    finally:
        for registry in values:
            registry.close()


@pytest.mark.parametrize('before,after', [(None, '你好\r\n😀\n'), ('old\n', ''), ('a\n'*205+'end\n','a\n'*205+'new\n')])
def test_registry_write_parity(binding, tmp_path, before, after):
    path = tmp_path/'parent'/'source'
    values = (FileRegistry(), FileRegistry(native_registry=NativeFileRegistry(binding, capacity=64)))
    results = []
    try:
        for registry in values:
            if path.exists(): path.unlink()
            if path.parent.exists(): path.parent.rmdir()
            registry.sync('scope', 0, {})
            revision = 0
            if before is not None:
                path.parent.mkdir(); path.write_bytes(before.encode())
                read = registry.execute('scope', 0, 'read', 'read', {'file_path':str(path)})
                registry.sync('scope', 1, {'read-result': {'operation_id':'read','manifest':read['context_delivery']}})
                revision = 1
            result = registry.execute('scope', revision, 'write', 'write', {'file_path':str(path),'content':after})
            results.append((result,path.read_bytes()))
        assert results[0] == results[1]
    finally:
        for registry in values: registry.close()


def test_seeded_edit_authority_and_failures(binding, tmp_path):
    rng = random.Random(61226)
    path = tmp_path/'source'
    values = (FileRegistry(capacity=2048), FileRegistry(native_registry=NativeFileRegistry(binding, capacity=2048)))
    try:
        for n in range(120):
            content = ''.join(rng.choice(('a', 'b', '中', '😀', '\n', '\r\n', '\x85', '\u2028')) for _ in range(rng.randrange(2, 70)))
            edits = []
            for _ in range(rng.randrange(1, 7)):
                a = rng.randrange(len(content))
                b = rng.randrange(a+1, min(len(content), a+8)+1)
                edits.append({'old_string': content[a:b], 'new_string': rng.choice(('', 'a', '尾😀', '\n', '中\r\n末')), 'replace_all': rng.choice((True, False))})
            options = {} if n % 3 else {'offset':rng.randrange(1, 5), 'limit':rng.randrange(1, 4)}
            actual = []
            for registry in values:
                path.write_bytes(content.encode())
                scope = str(n)
                registry.sync(scope, 0, {})
                read = registry.execute(scope, 0, 'read', 'read', {'file_path':str(path), **options})
                manifest = read.get('context_delivery')
                registry.sync(scope, 1, {'read-result': {'operation_id':'read','manifest':manifest}} if manifest else {})
                result = registry.execute(scope, 1, 'edit', 'edit', {'file_path':str(path),'edits':edits})
                actual.append((result,path.read_bytes()))
            assert actual[0] == actual[1], (n, content, edits, actual)
    finally:
        for registry in values: registry.close()


def test_modern_mutations_do_not_call_reference_algorithms(binding, tmp_path, monkeypatch):
    from pal.execution import file_edit, file_edit_contracts, file_tool_contracts
    path = tmp_path/'source'
    registry = FileRegistry(native_registry=NativeFileRegistry(binding, capacity=64))
    def forbidden(*args, **kwargs):
        pytest.fail('modern mutation used reference text planning')
    try:
        path.write_bytes(b'one\ntwo\nthree\n')
        registry.sync('scope', 0, {})
        read = registry.execute('scope', 0, 'read', 'read', {'file_path':str(path)})
        registry.sync('scope', 1, {'read-result': {'operation_id':'read','manifest':read['context_delivery']}})
        for name in ('_plan_exact_edit', '_match_offsets', '_post_edit_authority', '_unified_diff', 'content_digest', 'count_text_lines'):
            monkeypatch.setattr(file_edit, name, forbidden)
        for name in ('_match_offsets', '_post_edit_authority', '_unified_diff', 'content_digest', 'count_text_lines'):
            monkeypatch.setattr(file_edit_contracts, name, forbidden)
        for name in ('content_digest', 'count_text_lines'):
            monkeypatch.setattr(file_tool_contracts, name, forbidden)
        monkeypatch.setattr(file_tool_contracts, 'difflib', SimpleNamespace(unified_diff=forbidden))
        edited = registry.execute('scope', 1, 'edit', 'edit', {'file_path':str(path), 'edits':[
            {'old_string':'two','new_string':'中😀\nnew'}, {'old_string':'absent','new_string':'x'}]})
        assert edited['status'] == 'ok' and edited['structured']['applied_edit_indices'] == [0]
        registry.sync('scope', 2, {'read-result': {'operation_id':'read','manifest':read['context_delivery']},
            'edit-result': {'operation_id':'edit','manifest':edited['context_delivery']}})
        written = registry.execute('scope', 2, 'write', 'write', {'file_path':str(path), 'content':'final\r\n尾'})
        assert written['status'] == 'ok' and path.read_bytes() == 'final\r\n尾'.encode()
    finally:
        registry.close()


def test_plan_refusal_has_no_file_or_parent_effect(binding, tmp_path):
    path = tmp_path/'not-created'/'source'
    class InvalidInput:
        def __getattr__(self, name):
            return getattr(binding, name)
        def file_registry_mutation(self, request):
            store, authority, observation, text, commit = request
            mode, name, before, _, full, covered, edits = text
            return binding.file_registry_mutation((store, authority, observation,
                (mode, name, before, b'\xc0\xaf', full, covered, edits), commit))
    registry = FileRegistry(native_registry=NativeFileRegistry(InvalidInput(), capacity=64))
    try:
        registry.sync('scope', 0, {})
        result = registry.execute('scope', 0, 'write', 'write', {'file_path':str(path),'content':'new'})
        assert result['status'] == 'error' and not path.parent.exists()
        assert not result.get('context_delivery') and not result.get('effect_receipt')
    finally:
        registry.close()
