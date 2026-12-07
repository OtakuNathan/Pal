"""Shared file-edit input and failure value contracts.

No file access, planning, authorization or mutation is performed here.
Portable and native text adapters consume the same existing definitions.
"""
from __future__ import annotations

from typing import Any
import json

from pal.execution.contracts import CapabilityResult
from pal.execution.tool_facade import EffectOutcome, ToolExecutionError


# Error codes
ERR_NOT_READ = "NOT_READ"
ERR_PARTIAL_READ = "PARTIAL_READ"
ERR_STALE_FILE = "STALE_FILE"
ERR_MULTIPLE_MATCHES = "MULTIPLE_MATCHES"
ERR_NOT_FOUND_MATCH = "NOT_FOUND_MATCH"
ERR_EMPTY_OLD_STRING = "EMPTY_OLD_STRING"
ERR_NO_CHANGE = "NO_CHANGE"

# LLM-friendly short descriptions for each error code
EDIT_ERROR_MESSAGES: dict[str, str] = {
    ERR_NOT_READ: "File has not been read yet. Read it first before editing.",
    ERR_PARTIAL_READ: "The requested edit is outside the line ranges already read. Read the exact affected range before editing.",
    ERR_STALE_FILE: "The current file version could not be confirmed against the read snapshot. Read it again before editing.",
    ERR_MULTIPLE_MATCHES: "old_string appears multiple times in the file. Provide more context to uniquely identify the match.",
    ERR_NOT_FOUND_MATCH: "old_string was not found in the file.",
    ERR_EMPTY_OLD_STRING: "old_string must not be empty.",
    ERR_NO_CHANGE: "new_string must be different from old_string.",
}


def validate_edit_input(edit: Any) -> tuple[str, str] | None:
    if not isinstance(edit, dict) or set(edit) - {"old_string", "new_string", "replace_all"}:
        return "INVALID_EDIT", "Expected old_string, new_string and optional replace_all."
    if not isinstance(edit.get("old_string"), str):
        return "INVALID_EDIT", "old_string must be a string"
    if not isinstance(edit.get("new_string"), str):
        return "INVALID_EDIT", "new_string must be a string"
    if not isinstance(edit.get("replace_all", False), bool):
        return "INVALID_EDIT", "replace_all must be a boolean"
    if not edit["old_string"]:
        return ERR_EMPTY_OLD_STRING, EDIT_ERROR_MESSAGES[ERR_EMPTY_OLD_STRING]
    if edit["old_string"] == edit["new_string"]:
        return ERR_NO_CHANGE, EDIT_ERROR_MESSAGES[ERR_NO_CHANGE]
    return None


def edit_error_result(status: str, text: str, *, reason: str = "", **structured: Any) -> CapabilityResult:
    payload: dict[str, Any] = {"reason": reason} if reason else {}
    payload.update(structured)
    # A durability error can occur after os.replace has already committed.
    if payload.get("error_code") != "WRITE_FAILED":
        payload.setdefault("applied_edit_indices", [])
    return CapabilityResult(status=status, text=text, llm_text=text, structured=payload)


def edit_failure_details(failures: dict[int, CapabilityResult]) -> list[dict[str, Any]]:
    return [{**{key: value for key, value in (result.structured or {}).items() if key != "applied_edit_indices"},
             "edit_index": index, "message": result.llm_text}
            for index, result in sorted(failures.items())]


def edit_batch_error(file_path: str, failures: dict[int, CapabilityResult]) -> CapabilityResult:
    first_index = min(failures)
    first = failures[first_index]
    details = edit_failure_details(failures)
    return edit_error_result(first.status, "No edits applied.\n" + json.dumps(details, ensure_ascii=False),
                **{**dict(first.structured or {}), "file_path": file_path, "edit_index": first_index,
                   "applied_edit_indices": [], "failed_edits": details})


def annotate_applied_edit_failure(exc: ToolExecutionError, applied: list[int], failures: dict[int, CapabilityResult]) -> None:
    if exc.effect_receipt is not None and exc.effect_receipt.outcome == EffectOutcome.APPLIED:
        exc.details.update(applied_edit_indices=applied,
                           failed_edits=edit_failure_details(failures))
        exc.public_reason += "\n" + json.dumps({
            "applied_edit_indices": exc.details["applied_edit_indices"],
            "failed_edits": [{"edit_index": item["edit_index"], "error_code": item["error_code"]}
                             for item in exc.details["failed_edits"]],
        }, separators=(",", ":"))
