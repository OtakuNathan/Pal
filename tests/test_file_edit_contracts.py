"""The two file-text adapters share passive input and error contracts."""
from __future__ import annotations

import pytest

from pal.execution import file_edit, file_edit_contracts, native_file_text
from pal.shared import RuntimeStatus


@pytest.mark.parametrize("edit,code", [
    (None, "INVALID_EDIT"),
    ({"old_string": "a"}, "INVALID_EDIT"),
    ({"old_string": "a", "new_string": "b", "replace_all": "true"}, "INVALID_EDIT"),
    ({"old_string": "", "new_string": "b"}, "EMPTY_OLD_STRING"),
    ({"old_string": "a", "new_string": "a"}, "NO_CHANGE"),
    ({"old_string": "a", "new_string": "b"}, None),
])
def test_shared_validation_identity_and_behavior(edit, code):
    assert file_edit._validate_edit is file_edit_contracts.validate_edit_input
    assert native_file_text.validate_edit_input is file_edit_contracts.validate_edit_input
    result = file_edit_contracts.validate_edit_input(edit)
    assert (result[0] if result else None) == code


def test_shared_failure_value_does_not_invent_commit_extent():
    assert file_edit._err is file_edit_contracts.edit_error_result
    assert file_edit._ERROR_LLMS is file_edit_contracts.EDIT_ERROR_MESSAGES
    assert native_file_text.edit_error_result is file_edit_contracts.edit_error_result
    refused = file_edit_contracts.edit_error_result(RuntimeStatus.FORBIDDEN, "refused", error_code="PARTIAL_READ")
    assert refused.structured == {"error_code": "PARTIAL_READ", "applied_edit_indices": []}
    uncertain = file_edit_contracts.edit_error_result(RuntimeStatus.ERROR, "durability failed", error_code="WRITE_FAILED")
    assert uncertain.structured == {"error_code": "WRITE_FAILED"}
