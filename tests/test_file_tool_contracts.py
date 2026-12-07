"""Shared file value contracts do not import or invoke their service owners."""
from __future__ import annotations

import pytest

from pal.execution import (
    file_edit, file_edit_contracts, file_read, file_registry, file_tool_contracts, file_write,
    native_file_async, native_file_commit, native_file_io, native_file_mutation, native_file_operations,
    native_file_read, native_file_registry, native_logical_state,
)
from pal.execution.tool_facade import EffectOutcome, EffectReceipt, ToolExecutionError
from pal.shared import RuntimeStatus


def test_native_adapters_use_one_passive_receipt_contract():
    contract = file_tool_contracts
    for owner in (native_logical_state, native_file_async, native_file_commit, native_file_io,
                  native_file_mutation, native_file_operations, native_file_read, native_file_registry):
        assert owner._status is contract._status
    assert native_logical_state.LogicalCode is native_file_registry.LogicalCode is contract.LogicalCode
    assert file_registry.FileRegistryError is native_file_registry.FileRegistryError is contract.FileRegistryError
    assert file_registry._fingerprint is native_file_registry._fingerprint is contract._fingerprint
    assert file_registry._capability_payload is native_file_async._capability_payload is contract._capability_payload
    assert file_registry._execution_error is native_file_async._execution_error is contract._execution_error
    assert file_read._result is native_file_read._result is contract.file_read_result
    assert file_write._err is native_file_mutation._err is contract.file_write_error_result
    assert file_edit._applied_failure is native_file_mutation._applied_failure is file_edit_contracts.annotate_applied_edit_failure
    assert file_edit._batch_error is file_edit_contracts.edit_batch_error


def test_receipt_bounds_and_status_rejection_preserve_types():
    contract = file_tool_contracts
    assert contract._line(-(1 << 63)) == -(1 << 63)
    assert contract._line((1 << 63) - 1) == (1 << 63) - 1
    assert contract._turn((1 << 64) - 1) == (1 << 64) - 1
    for value in (-1, 1 << 64):
        with pytest.raises(ValueError, match="turn counter"):
            contract._turn(value)
    for value in (-(1 << 63) - 1, 1 << 63):
        with pytest.raises(ValueError, match="line counter"):
            contract._line(value)
    with pytest.raises(contract.NativeLogicalError) as refusal:
        contract._status("fixture", contract.LogicalCode.RETIRED)
    assert refusal.value.operation == "fixture" and refusal.value.code is contract.LogicalCode.RETIRED
    assert contract._status("fixture", contract.LogicalCode.MISSING, contract.LogicalCode.MISSING) is contract.LogicalCode.MISSING
    with pytest.raises(RuntimeError, match="unknown native logical execution status"):
        contract._status("fixture", 999)
    with pytest.raises(RuntimeError, match="no acceptance"):
        contract._accepted("fixture", (0, False))


def test_pure_result_presentation_preserves_extent_and_legacy_values():
    contract = file_tool_contracts
    refusal = file_read._result(RuntimeStatus.ERROR, "fixture", error_code="FILE_NOT_FOUND")
    uncertain = file_write._err(RuntimeStatus.ERROR, "WRITE_FAILED", details="fixture", commit_uncertain=True,
                                effect_receipt=EffectReceipt(outcome=EffectOutcome.UNKNOWN))
    failed = file_edit._err(RuntimeStatus.INVALID, "invalid", error_code="INVALID_EDIT")
    batch = file_edit._batch_error("example.txt", {2: failed, 0: failed})
    assert contract._capability_payload(refusal)["effect_receipt"] is None
    assert contract._capability_payload(uncertain)["effect_receipt"]["outcome"] == EffectOutcome.UNKNOWN
    assert batch.structured["applied_edit_indices"] == []
    for extent in (EffectOutcome.UNKNOWN, EffectOutcome.APPLIED):
        error = ToolExecutionError("fixture", effect_receipt=EffectReceipt(outcome=extent))
        file_edit_contracts.annotate_applied_edit_failure(error, [1], {2: failed})
        assert ("applied_edit_indices" in error.details) == (extent is EffectOutcome.APPLIED)
        assert contract._execution_error(error)["effect_receipt"]["outcome"] == extent

    import os
    if legacy_root := os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT"):
        import json
        import subprocess
        import sys
        from pathlib import Path
        legacy = Path(legacy_root).resolve()
        program = """
import json, sys
from pathlib import Path
from pal.execution import file_read, file_write, file_registry, file_edit
from pal.execution.tool_facade import EffectOutcome, EffectReceipt
from pal.shared import RuntimeStatus
assert Path(file_read.__file__).resolve().is_relative_to(Path(sys.argv[1]) / "src")
def view(result):
    return {key: getattr(result, key) for key in ("status", "text", "llm_text", "structured", "context_delivery")}
refusal = file_read._result(RuntimeStatus.ERROR, "fixture", error_code="FILE_NOT_FOUND")
uncertain = file_write._err(RuntimeStatus.ERROR, "WRITE_FAILED", details="fixture", commit_uncertain=True,
                           effect_receipt=EffectReceipt(outcome=EffectOutcome.UNKNOWN))
failed = file_edit._err(RuntimeStatus.INVALID, "invalid", error_code="INVALID_EDIT")
batch = file_edit._batch_error("example.txt", {2: failed, 0: failed})
print(json.dumps([view(refusal),view(uncertain),view(batch),file_registry._fingerprint({"b":1,"a":2})]))
"""
        oracle = subprocess.run([sys.executable, "-c", program, str(legacy)], cwd=legacy,
            env={**os.environ, "PYTHONPATH": os.pathsep.join((str(legacy / "src"), str(legacy)))},
            text=True, capture_output=True, check=True, timeout=10)
        values = [{key: getattr(result, key) for key in ("status", "text", "llm_text", "structured", "context_delivery")}
                  for result in (refusal, uncertain, batch)]
        values.append(contract._fingerprint({"b":1,"a":2}))
        assert json.loads(json.dumps(values)) == json.loads(oracle.stdout)
