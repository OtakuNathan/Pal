"""Run the existing shared file contracts through the resident's FF registry."""
import inspect

import pytest

from pal.execution.file_registry import FileRegistry
from pal.execution.native_file_registry import NativeFileRegistry
from pal.foundation.native_lifecycle_gate import native_lifecycle_gate
from tests import test_file_registry as contracts
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize('contract', [
    contracts.test_post_commit_failure_delivers_applied_and_failed_edit_receipts,
    contracts.test_pending_ack_partial_visibility_and_terminal_retirement,
    contracts.test_ack_duplicates_conflicts_and_multiple_references,
    contracts.test_partial_line_and_forged_proof_cannot_authorize,
    contracts.test_external_changes_and_scope_closure,
    contracts.test_request_projection_suspends_grants_without_retiring_results,
], ids=lambda fn: fn.__name__)
def test_existing_file_contract_on_native_registry(native_module, contract, tmp_path, monkeypatch):
    if not getattr(native_module, 'EXECUTION_FILE_REGISTRY_ENABLED', False):
        pytest.skip('native shared file registry required')
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    registry = FileRegistry(native_registry=NativeFileRegistry(gate.native_transport, capacity=4096))
    monkeypatch.setattr(contracts, 'FileRegistry', lambda: registry)
    try:
        args = {'tmp_path': tmp_path}
        if 'monkeypatch' in inspect.signature(contract).parameters:
            args['monkeypatch'] = monkeypatch
        contract(**args)
        assert not registry.scopes
        assert registry.lock is None
    finally:
        registry.close()
        gate.close()


def test_registry_cleanup_after_its_owner_has_joined(native_module):
    if not getattr(native_module, 'EXECUTION_FILE_REGISTRY_ENABLED', False):
        pytest.skip('native shared file registry required')
    gate = native_lifecycle_gate(native_module, registry=True, workers=True)
    registry = FileRegistry(native_registry=NativeFileRegistry(gate.native_transport, capacity=1))
    try:
        registry.sync('scope', 0, {})
        registry.close()
    finally:
        gate.close()
    registry.close()
