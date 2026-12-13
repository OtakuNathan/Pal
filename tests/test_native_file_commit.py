"""Public effect semantics for native CAS receipts, including late failures."""
import errno
from pathlib import Path

import pytest

from pal.execution.file_state import FileContentChangedError
from pal.execution.native_file_commit import CommitRequest, CommitResult, CommitStage, NativeFileCommit
from pal.execution.tool_facade import EffectOutcome, RetryDirective, ToolExecutionError


class Binding:
    def __init__(self, result: CommitResult):
        self.result = result
        self.request: CommitRequest | None = None

    def file_registry_commit(self, request: CommitRequest) -> tuple[int, CommitResult]:
        self.request = request
        return 0, self.result


@pytest.mark.parametrize(('stage', 'synced', 'code'), [
    (CommitStage.DIRECTORY_OPEN, False, 'DURABILITY_FAILED'),
    (CommitStage.DIRECTORY_SYNC, False, 'DURABILITY_FAILED'),
    (CommitStage.DIRECTORY_CLOSE, True, 'DIRECTORY_CLOSE_FAILED'),
    (CommitStage.LOCK_RELEASE, True, 'FILE_COMMIT_CLEANUP_FAILED'),
    (CommitStage.ALLOCATION, True, 'FILE_COMMIT_CLEANUP_FAILED'),
])
def test_late_failure_keeps_applied_receipt(tmp_path, stage, synced, code):
    binding = Binding((stage, -errno.EIO, 0, True, synced, 0, True, 'EIO'))
    port = NativeFileCommit(binding)
    with pytest.raises(ToolExecutionError) as caught:
        port(tmp_path / 'file', expected_content='old', new_content='new')
    error = caught.value
    assert error.error_code == code
    assert error.retry == RetryDirective.DO_NOT_RETRY
    assert error.effect_receipt.outcome == EffectOutcome.APPLIED
    assert error.details['directory_synced'] is synced


@pytest.mark.parametrize('stage', [CommitStage.APPEARED, CommitStage.DISAPPEARED, CommitStage.CHANGED, CommitStage.UNREADABLE])
def test_revalidation_failure_is_a_stale_preimage(tmp_path, stage):
    port = NativeFileCommit(Binding((stage, 0, 0, False, False, 0, True, '')))
    with pytest.raises(FileContentChangedError):
        port(tmp_path / 'file', expected_content='old', new_content='new')


def test_precommit_io_error_remains_oserror(tmp_path):
    port = NativeFileCommit(Binding((CommitStage.TEMPORARY_WRITE, -errno.ENOSPC, 0, False, False, 0, True, 'ENOSPC')))
    with pytest.raises(OSError) as caught:
        port(tmp_path / 'file', expected_content='old', new_content='new')
    assert caught.value.errno == errno.ENOSPC
    assert not isinstance(caught.value, ToolExecutionError)


def test_byte_port_preserves_bom_newlines_and_nulls(tmp_path):
    binding = Binding((CommitStage.OK, 0, 0, True, True, 0, True, ''))
    port = NativeFileCommit(binding)
    path = tmp_path / '名字'
    port(path, expected_content='\ufeff中\r\n\0', new_content='new\r\n', create_parents=True)
    assert binding.request is not None
    actual_path, _, bucket, old, new, parents = binding.request
    assert Path(actual_path.decode()) == path
    assert old == '\ufeff中\r\n\0'.encode()
    assert new == b'new\r\n' and parents and 0 <= bucket < 256


@pytest.mark.parametrize('applied,started,synced,kind', [(False,False,False,1),(False,True,False,1),(True,True,False,1),(True,True,True,2)])
def test_ff_cancellation_preserves_physical_effects(tmp_path, applied, started, synced, kind):
    port = NativeFileCommit(Binding((CommitStage.OK if applied else CommitStage.CANCELLED,
        0 if applied else -errno.ECANCELED, 0, applied, synced, kind, started, '' if applied else 'ECANCELED')))
    with pytest.raises(ToolExecutionError) as caught:
        port(tmp_path/'file', expected_content='old', new_content='new')
    error = caught.value
    assert error.error_code == 'FILE_CANCELLED'
    assert error.effect_receipt.outcome == (EffectOutcome.APPLIED if applied else EffectOutcome.UNKNOWN if started else EffectOutcome.NOT_STARTED)
    assert error.details['directory_synced'] == synced and error.details['work_started'] == started
    assert error.details['applied'] == applied and error.details['cancellation'] == kind
    assert error.retry == (RetryDirective.DO_NOT_RETRY if applied else RetryDirective.RECONCILE_FIRST if started else RetryDirective.SAFE)
