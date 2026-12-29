"""Export the authoritative file engine for standalone workers.

Only imports are rewritten. Algorithms, authorization and diagnostics remain
byte-for-byte source copies. --check detects either source or vendor drift.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
MODULES = ('file_read', 'file_edit', 'file_edit_contracts', 'file_write', 'file_state',
           'file_tool_contracts', 'session_state', 'file_registry', 'native_logical_state', 'native_file_registry',
           'native_file_commit', 'file_reference_locks', 'native_file_io', 'native_file_operations', 'native_file_read', 'native_file_text', 'native_file_mutation', 'native_file_async')
NATIVE = (
    'execution/logical_state.hpp', 'execution/logical_delivery.hpp',
    'execution/owner_cell.hpp', 'execution/logical_lifetime_phase.inc',
    'execution/logical_restore_phase.inc', 'detail/blocking_replies.hpp',
    'detail/lane_credits.hpp', 'detail/atomic/lane_credits.inc', 'detail/atomic/reply_permit.inc',
    'include/pal_native/transfer.hpp', 'include/pal_native/storage/owner.hpp',
    'include/pal_native/storage/scratch_list.hpp',
    'include/pal_native/bind_once.hpp', 'include/pal_native/static_flow.hpp',
    'include/pal_native/interop/ff/cancel/control.hpp',
    'include/pal_native/interop/uv/handle.hpp', 'include/pal_native/interop/octets/character.hpp',
    'execution/file_registry.hpp', 'execution/file_registry_phase.inc',
    'execution/file_commit.hpp', 'execution/file_commit_awaitable.hpp', 'execution/file_commit_phase.inc',
    'execution/file_cancellation.hpp', 'execution/file_backend_awaitable.hpp', 'execution/file_io.hpp', 'execution/file_io_awaitable.hpp', 'execution/file_io_phase.inc',
    'execution/file_text.hpp', 'execution/file_text_awaitable.hpp',
    'execution/file_execution.hpp', 'execution/file_execution_service.hpp', 'execution/file_execution_bindings.hpp',
    'execution/file_retained_slots.hpp', 'execution/file_execution_phase.inc', 'execution/file_notify_phase.inc',
    'execution/file_result_slot_phase.inc', 'execution/file_execution_owner_phase.inc',
    'spec/FileExecutionPhase.tla', 'spec/FileExecutionPhase.cfg', 'spec/FileNotifyPhase.tla', 'spec/FileNotifyPhase.cfg',
    'spec/FileResultSlotPhase.tla', 'spec/FileResultSlotPhase.cfg', 'spec/FileExecutionOwnerPhase.tla', 'spec/FileExecutionOwnerPhase.cfg',
    'spec/FileExecutionGuards.tla', 'spec/FileExecutionGuards.cfg', 'spec/FileExecutionEarlyFreeUnsafe.cfg', 'spec/FileExecutionLostEffectUnsafe.cfg',
    'execution/file_helper_intents.hpp', 'execution/file_buffer.hpp', 'execution/file_mutation_service.hpp', 'execution/file_mutation_phase.inc',
    'spec/FileMutationPhase.tla', 'spec/FileMutationPhase.cfg',
    'spec/FileMutationGuards.tla', 'spec/FileMutationGuards.cfg', 'spec/FileMutationHelperGuards.cfg', 'spec/FileMutationHelperUpgradeUnsafe.cfg', 'spec/FileMutationEarlyUnsafe.cfg',
    'spec/FileMutationEffectsUnsafe.cfg', 'spec/FileMutationRevisionUnsafe.cfg',
    'execution/file_read.hpp', 'execution/file_read_service.hpp', 'execution/file_read_phase.inc', 'edge/sha256_core.hpp',
    'execution/file_registry_scope.hpp', 'execution/lifecycle_gate.hpp', 'execution/registry_authority.hpp',
    'execution/gate_contract.hpp', 'execution/lifecycle_gate_phase.inc', 'execution/lifecycle_ticket_phase.inc', 'execution/mount_phase.inc',
    'live/execution_logical_converters.hpp', 'live/execution_logical.def',
    'live/execution_logical_methods.inc',
    'live/execution_file_registry_methods.inc',
    'live/execution_file_async_methods.inc', 'live/execution_file_async_converters.hpp',
    'live/execution_file_registry_converters.hpp',
    'live/execution_file_commit_converters.hpp',
    'live/execution_file_io_converters.hpp',
    'live/execution_file_read_converters.hpp', 'live/execution_file_text_converters.hpp',
    'live/execution_file_scope_import.def', 'live/execution_file_scope_binding.inc',
    'spec/LogicalLifetimePhase.tla', 'spec/LogicalLifetimePhase.cfg',
    'spec/LogicalLifetimeSafety.tla', 'spec/LogicalLifetimeSafety.cfg',
    'spec/LogicalRestorePhase.tla', 'spec/LogicalRestorePhase.cfg',
    'spec/LogicalRestoreSafety.tla', 'spec/LogicalRestoreSafety.cfg',
    'spec/FileRegistryPhase.tla', 'spec/FileRegistryPhase.cfg',
    'spec/FileRegistryGuards.tla', 'spec/FileRegistryGuards.cfg', 'spec/FileRegistryUnsafe.cfg',
    'spec/ExecutionGatePhase.tla', 'spec/ExecutionGatePhase.cfg',
    'spec/ExecutionGateTicket.tla', 'spec/ExecutionGateTicket.cfg',
    'spec/ExecutionMountPhase.tla', 'spec/ExecutionMountPhase.cfg',
    'spec/ExecutionGateSafety.tla', 'spec/ExecutionGateSafety.cfg',
    'spec/ExecutionGateTicketSafety.tla', 'spec/ExecutionGateTicketSafety.cfg',
    'spec/FileScopeLifetime.tla', 'spec/FileScopeLifetime.cfg', 'spec/FileScopeLifetimeUnsafe.cfg',
    'spec/FileScopeReceiptUnsafe.cfg',
    'spec/FileCommitPhase.tla', 'spec/FileCommitPhase.cfg',
    'spec/FileCommitGuards.tla', 'spec/FileCommitGuards.cfg', 'spec/FileCommitUnsafe.cfg',
    'spec/FileIoPhase.tla', 'spec/FileIoPhase.cfg', 'spec/FileIoGuards.tla', 'spec/FileIoGuards.cfg',
    'spec/FileIoJoinUnsafe.cfg', 'spec/FileIoPartialUnsafe.cfg',
    'spec/FileReadPhase.tla', 'spec/FileReadPhase.cfg', 'spec/FileReadGuards.tla', 'spec/FileReadGuards.cfg',
    'spec/FileReadRevisionUnsafe.cfg', 'spec/FileReadJoinUnsafe.cfg',
    'spec/FileReadFailureUnsafe.cfg',
    'spec/FileReadRetiredUnsafe.cfg',
    'spec/FileCancelGuards.tla', 'spec/FileCancelGuards.cfg', 'spec/FileCancelEarlyUnsafe.cfg', 'spec/FileCancelEffectsUnsafe.cfg',
)


def export(destination: Path, *, check: bool = False) -> None:
    sources = {f'{name}.py': ROOT / f'python/pal/execution/{name}.py' for name in MODULES}
    sources.update({'contracts.py': ROOT / 'python/pal/execution/file_core_contracts.py',
                    'diagnostics.py': ROOT / 'python/pal/foundation/diagnostics.py'})
    files = {'__init__.py': '"""Generated Pal file engine; see SOURCE.json. Do not edit."""\n'}
    files['LICENSE'] = (ROOT / 'LICENSE').read_text()
    hashes = {}
    for name, path in sources.items():
        source = path.read_text()
        hashes[str(path.relative_to(ROOT))] = hashlib.sha256(source.encode()).hexdigest()
        for module in MODULES:
            source = source.replace(f'from pal.execution.{module} import ', f'from .{module} import ')
        source = source.replace('from pal.execution.contracts import ', 'from .contracts import ')
        source = source.replace('from pal.execution.tool_facade import ', 'from .contracts import ')
        source = source.replace('from pal.shared import RuntimeStatus', 'from .contracts import RuntimeStatus')
        source = source.replace('from pal.shared.diagnostics import ', 'from .diagnostics import ')
        if 'from pal.' in source or 'import pal.' in source:
            raise ValueError(f'Unexpected Pal dependency in {path}')
        files[name] = source
    # Compile the exact same authorization reducer, Lease cell, Portal seam
    # and models as the resident. No worker-owned copy of file grant policy.
    native_sources = {name: ROOT / 'src' / name for name in NATIVE}
    native_sources['tests/logical_state_driver.cpp'] = ROOT / 'tests/isolated_demo/developer/logical_state_driver.cpp'
    native_sources['tests/file_registry_driver.cpp'] = ROOT / 'tests/isolated_demo/developer/file_registry_driver.cpp'
    native_sources['tests/file_commit_driver.cpp'] = ROOT / 'tests/isolated_demo/developer/file_commit_driver.cpp'
    native_sources['tests/file_io_driver.cpp'] = ROOT / 'tests/isolated_demo/developer/file_io_driver.cpp'
    native_sources['tests/file_text_driver.cpp'] = ROOT / 'tests/isolated_demo/developer/file_text_driver.cpp'
    native_sources['tests/file_retained_slots_driver.cpp'] = ROOT / 'tests/isolated_demo/developer/file_retained_slots_driver.cpp'
    native_sources['tests/file_execution_models.py'] = ROOT / 'tests/isolated_demo/developer/file_execution_models.py'
    native_sources['tests/file_mutation_models.py'] = ROOT / 'tests/isolated_demo/developer/file_mutation_models.py'
    native_sources['tests/file_mutation_driver.cpp'] = ROOT / 'tests/isolated_demo/developer/file_mutation_driver.cpp'
    native_sources['tests/file_read_driver.cpp'] = ROOT / 'tests/isolated_demo/developer/file_read_driver.cpp'
    native_sources['tests/file_registry_models.py'] = ROOT / 'tests/isolated_demo/developer/file_registry_models.py'
    native_sources['tests/file_scope_models.py'] = ROOT / 'tests/isolated_demo/developer/file_scope_models.py'
    native_sources['tests/file_commit_models.py'] = ROOT / 'tests/isolated_demo/developer/file_commit_models.py'
    native_sources['tests/file_io_models.py'] = ROOT / 'tests/isolated_demo/developer/file_io_models.py'
    native_sources['tests/file_cancel_models.py'] = ROOT / 'tests/isolated_demo/developer/file_cancel_models.py'
    native_sources['tests/file_read_models.py'] = ROOT / 'tests/isolated_demo/developer/file_read_models.py'
    for name, path in native_sources.items():
        source = path.read_text()
        hashes[str(path.relative_to(ROOT))] = hashlib.sha256(source.encode()).hexdigest()
        files['native/' + name] = source
    # Source hashes also identify an uncommitted development revision exactly.
    revision = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=ROOT, text=True).strip()
    manifest = {'pal_revision': revision, 'source_sha256': hashes}
    if check and (destination / 'SOURCE.json').exists():
        # A later unrelated Pal commit does not change the exported engine.
        manifest['pal_revision'] = json.loads((destination / 'SOURCE.json').read_text())['pal_revision']
    files['SOURCE.json'] = json.dumps(manifest, indent=2, sort_keys=True) + '\n'
    if check:
        changed = [name for name, text in files.items()
                   if not (destination / name).exists() or (destination / name).read_text() != text]
        if changed:
            raise SystemExit('File engine export differs: ' + ', '.join(changed))
        return
    destination.mkdir(parents=True, exist_ok=True)
    for name, text in files.items():
        target = destination / name
        target.parent.mkdir(parents=True, exist_ok=True)
        if not target.exists() or target.read_text() != text:
            target.write_text(text)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('destination', type=Path)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    export(args.destination, check=args.check)
