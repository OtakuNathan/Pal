"""Exact read-view parity, including character offsets and delivered visibility."""
from __future__ import annotations

import hashlib
import random
from types import SimpleNamespace

import pytest

from pal.execution.file_registry import FileRegistry
from pal.execution.native_file_registry import NativeFileRegistry
from pal.execution.native_file_read import read_view
from pal.execution.native_logical_state import LogicalCode
from pal.execution.session_state import FileDeliveryManifest
from pal.foundation.native_lifecycle_gate import native_lifecycle_gate
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def registries(native_module):
    assert native_module.EXECUTION_FILE_READ_ENABLED == 1
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    values = (FileRegistry(), FileRegistry(native_registry=NativeFileRegistry(gate.native_transport, capacity=4096)))
    try:
        for registry in values:
            registry.sync('scope', 0, {})
        yield values
    finally:
        for registry in values:
            registry.close()
        gate.close()


TEXTS = ('', 'abc', '\ufeff', '\ufeff你好\r\n😀\rthree\n',
         'a\vb\fc\x1cd\x1de\x1ef\x85g\u2028h\u2029', 'a\r\nb\nc\r',
         'x' * 65535 + '😀\r\n' + '尾\0\n')
OPTIONS = ({}, {'offset': 2, 'limit': 1},
    {'ranges': [{'offset': 3, 'limit': 2}, {'offset': 1, 'limit': 1}, {'offset': 90, 'limit': 3}]},
    {'offset': 10**100, 'limit': 10**120}, {'ranges': [{'offset': 1, 'limit': 10**100}, {'offset': 2, 'limit': 1}]})


@pytest.mark.parametrize('text', TEXTS, ids=('empty', 'ascii', 'bom-only', 'unicode', 'boundaries', 'endings', 'chunk-and-nul'))
@pytest.mark.parametrize('options', OPTIONS)
def test_native_read_matches_reference(registries, tmp_path, text, options):
    path = tmp_path / 'source'
    path.write_bytes(text.encode())
    args = {'file_path': str(path), **options}
    actual = [registry.execute('scope', 0, 'read', 'read', args) for registry in registries]
    assert actual[0] == actual[1]
    if delivery := actual[1].get('context_delivery'):
        assert delivery['digest'] == hashlib.sha256(text.encode()).hexdigest()


def test_ack_partial_visibility_retirement_and_changed_content(registries, tmp_path):
    path = tmp_path / 'source'
    path.write_bytes('\ufeff第一\r\n😀 second\nthird\u2028fourth\r'.encode())
    first = [registry.execute('scope', 0, 'read', 'read', {'file_path': str(path)}) for registry in registries]
    assert first[0] == first[1]
    proof = FileDeliveryManifest.from_dict(first[0]['context_delivery'])
    first_span = proof.spans[0]
    delivered = proof.slice(0, first_span.end_offset).to_dict()
    for registry in registries:
        registry.sync('scope', 1, {'partial': {'operation_id': 'read', 'manifest': delivered}})
    for i, options in enumerate(({'ranges': [{'offset': 1, 'limit': 1}, {'offset': 3, 'limit': 1}]},
                                {'offset': 1, 'limit': 1}, {'offset': 2, 'limit': 10})):
        results = [registry.execute('scope', 1, f'next-{i}', 'read', {'file_path': str(path), **options}) for registry in registries]
        assert results[0] == results[1]
    path.write_bytes(b'changed\r\n')
    results = [registry.execute('scope', 1, 'changed', 'read', {'file_path': str(path)}) for registry in registries]
    assert results[0] == results[1]
    for registry in registries:
        registry.sync('scope', 2, {})
    results = [registry.execute('scope', 2, 'retired', 'read', {'file_path': str(path)}) for registry in registries]
    assert results[0] == results[1]


def test_seeded_unicode_and_range_shapes(registries, tmp_path):
    rng = random.Random(20261206)
    path = tmp_path / 'source'
    symbols = ['a', '中', '😀', '\ufeff', '\0', '\r\n', '\r', '\n', '\v', '\x1c', '\x85', '\u2028', '\u2029']
    for i in range(100):
        path.write_bytes(''.join(rng.choice(symbols) for _ in range(rng.randrange(1, 80))).encode())
        args = {'file_path': str(path), 'ranges': [{'offset': rng.randrange(1, 30), 'limit': rng.randrange(1, 20)} for _ in range(rng.randrange(1, 6))]}
        results = [registry.execute('scope', 0, str(i), 'read', args) for registry in registries]
        assert results[0] == results[1], i


def test_revision_refusal_is_a_read_error_without_delivery(tmp_path):
    class Changed:
        def file_registry_read_view(self, request):
            return LogicalCode.STALE, None
    result = read_view(Changed(), 1, tmp_path / 'source', session='scope', offset=1, blocks=((1, 20),),
        multi=False, defer=True, cache_visible=None, display_visible=None)
    assert result.status == 'error'
    assert result.structured['error_code'] == 'FILE_CONTEXT_CHANGED'
    assert result.context_delivery is None


def test_native_read_does_not_use_reference_renderer(registries, tmp_path, monkeypatch):
    import pal.execution.file_read as reference
    path = tmp_path / 'source'
    path.write_bytes('\ufeff你好\r\n😀\n'.encode())
    args = {'file_path': str(path), 'ranges': [{'offset': 1, 'limit': 1}, {'offset': 2, 'limit': 1}]}
    expected = registries[0].execute('scope', 0, 'read', 'read', args)
    def forbidden(*args, **kwargs):
        raise AssertionError('native read entered the Python reference renderer')
    monkeypatch.setattr(reference, 'hashlib', SimpleNamespace(sha256=forbidden))
    monkeypatch.setattr(reference, '_blocks_cover_full_file', forbidden)
    assert registries[1].execute('scope', 0, 'read', 'read', args) == expected
