"""Shared file value contracts do not import or invoke their service owners."""
from __future__ import annotations

import pytest

from pal.execution import (
    file_edit, file_edit_contracts, file_read, file_registry, file_state, file_tool_contracts, file_write,
    native_file_async, native_file_commit, native_file_io, native_file_mutation, native_file_operations,
    native_file_read, native_file_registry, native_file_text, native_logical_state,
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
    assert native_file_registry._policy is native_file_async._policy is contract._policy
    assert native_file_registry._delivery is native_file_async._delivery is contract._delivery
    assert native_file_registry.retained_failure is native_file_async.retained_failure is contract.retained_failure
    assert file_read._requested_blocks is native_file_async._requested_blocks is contract._requested_blocks
    assert file_read.FileReadTool._validate_requested_blocks is contract.validate_read_blocks
    assert file_write._ok is native_file_async.present_write is contract.present_write
    assert file_edit._prepare_edit is file_edit_contracts.prepare_edit_input
    assert file_edit.FileEditTool._present is file_edit_contracts.present_edit
    assert native_file_mutation.Plan is native_file_text.Plan is file_edit_contracts.Plan
    assert native_file_operations.NativeTextBinding is native_file_text.NativeTextBinding is file_edit_contracts.NativeTextBinding
    assert file_state.line_range_for_offsets is contract.line_range_for_offsets
    assert file_state.line_number_at_offset is contract.line_number_at_offset
    assert file_state.text_line_starts is contract.text_line_starts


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


def test_shared_read_write_input_contracts_use_only_the_existing_resolver():
    from pathlib import Path
    from pal.execution.contracts import CapabilityResult

    calls = []

    def resolve(text: str) -> Path:
        calls.append(text)
        return Path("/detached-fixture") / text

    contract = file_tool_contracts
    assert isinstance(contract.prepare_read_input({"file_path": "example", "offset": 0}, resolve), CapabilityResult)
    assert isinstance(contract.prepare_read_input({"file_path": "example", "ranges": [{"offset": -1}]}, resolve), CapabilityResult)
    assert isinstance(contract.prepare_write_input({"file_path": "example"}, resolve), CapabilityResult)
    assert isinstance(contract.prepare_write_input({"file_path": "example", "content": "\x00"}, resolve), CapabilityResult)
    assert not calls

    assert contract.prepare_read_input({"file_path": " example ", "offset": "2", "limit": 4}, resolve) == (Path("/detached-fixture/example"), 2, 4)
    assert contract.prepare_write_input({"file_path": "example", "content": "pure text"}, resolve) == (Path("/detached-fixture/example"), "pure text")
    assert calls == ["example", "example"]


def test_detached_plan_and_presentation_do_not_require_file_owner(monkeypatch):
    import hashlib
    from pathlib import Path

    text = "new\n"
    before = "old\n"
    plan = file_edit_contracts.decode_plan((
        0, 0, text.encode(), b"fixture patch", hashlib.sha256(before.encode()).hexdigest(),
        hashlib.sha256(text.encode()).hexdigest(), 1, 1, (0,), ((0, 0, (), (), ()),),
        ((1, 1),), (), 0,
    ))
    state = file_state.FileState(before, 0, authority_result_ids=("prior",))

    def forbidden(*args, **kwargs):
        pytest.fail("detached native plan was recomputed by the passive presenter")

    for name in ("_unified_diff", "_post_edit_authority", "content_digest", "count_text_lines"):
        monkeypatch.setattr(file_edit_contracts, name, forbidden)
    for name in ("content_digest", "count_text_lines"):
        monkeypatch.setattr(file_tool_contracts, name, forbidden)

    result = file_edit_contracts.present_edit("example", Path("/detached-fixture/example"),
        [{"old_string": "old", "new_string": "new"}], {}, state, before, text, [0], plan)
    assert result.structured["patch"] == "fixture patch"
    assert result.structured["applied_edit_indices"] == [0]
    assert result.context_delivery["parent_result_ids"] == ["prior"]
    write = file_tool_contracts.present_write(Path("/detached-fixture/example"), text, old_content=before,
        created=False, parent_result_ids=("prior",), plan=plan)
    assert write.structured["patch"] == "fixture patch"
    assert write.context_delivery["parent_result_ids"] == ["prior"]
