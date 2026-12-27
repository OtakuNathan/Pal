"""Shared file-edit input, detached plan and presentation value contracts.

No file access, authorization admission, or mutation is performed here.
Portable and native text adapters consume the same existing definitions.
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import difflib
from typing import Any, Protocol, TypeAlias, TYPE_CHECKING
import json

from pal.execution.contracts import CapabilityResult
from pal.execution.tool_facade import EffectOutcome, ToolExecutionError
from pal.shared import RuntimeStatus
from pal.execution.file_tool_contracts import line_range_for_offsets, line_number_at_offset, text_line_starts
from pal.execution.session_state import FileDeliveryManifest, FileDeliverySpan, content_digest, count_text_lines

if TYPE_CHECKING:
    from pal.execution.file_state import FileState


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
    ERR_STALE_FILE: "File changed during editing. Inspect the current text and re-plan.",
    ERR_MULTIPLE_MATCHES: "old_string appears multiple times in the file. Provide more context to uniquely identify the match.",
    ERR_NOT_FOUND_MATCH: "old_string was not found in the file.",
    ERR_EMPTY_OLD_STRING: "old_string must not be empty.",
    ERR_NO_CHANGE: "new_string must be different from old_string.",
}


def edit_location_hint(edit: dict[str, Any]) -> str:
    line = edit.get("line_hint")
    return f" Check around line {line} with read_file and include unique context." if line else ""


def validate_edit_input(edit: Any) -> tuple[str, str] | None:
    if not isinstance(edit, dict) or set(edit) - {"old_string", "new_string", "replace_all", "line_hint"}:
        return "INVALID_EDIT", "Expected old_string, new_string and optional replace_all or line_hint."
    if not isinstance(edit.get("old_string"), str):
        return "INVALID_EDIT", "old_string must be a string"
    if not isinstance(edit.get("new_string"), str):
        return "INVALID_EDIT", "new_string must be a string"
    if not isinstance(edit.get("replace_all", False), bool):
        return "INVALID_EDIT", "replace_all must be a boolean"
    hint = edit.get("line_hint")
    if hint is not None and (type(hint) is not int or not 1 <= hint <= 2**63 - 1):
        return "INVALID_EDIT", "line_hint must be a positive line number"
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


Ranges: TypeAlias = tuple[tuple[int, int], ...]
EditWire: TypeAlias = tuple[bytes, bytes, bool, bool]
Request: TypeAlias = tuple[int, str, bytes, bytes, bool, Ranges, tuple[EditWire, ...]]
Failure: TypeAlias = tuple[int, int, Ranges, Ranges, tuple[int, ...]]
Reply: TypeAlias = tuple[int, int, bytes, bytes, str, str, int, int, tuple[int, ...], tuple[Failure, ...], Ranges, Ranges, int]


class NativeTextBinding(Protocol):
    def file_registry_text(self, request: Request) -> tuple[int, Reply | None]: ...


class FilePlanError(RuntimeError):
    """A refused text plan has performed no file effect."""
    def __init__(self, message: str, *, cancellation: int = 0):
        super().__init__(message)
        self.cancellation = cancellation


@dataclass(frozen=True)
class Plan:
    content: str
    patch: str
    before_digest: str
    digest: str
    total_lines: int
    match_count: int
    applied: tuple[int, ...]
    failures: tuple[Failure, ...]
    standalone: Ranges
    inherited: Ranges

    def errors(self, covered: Ranges, edits: list[Any] | None = None) -> dict[int, CapabilityResult]:
        result = {}
        codes = ('', 'NOT_FOUND_MATCH', 'MULTIPLE_MATCHES', 'PARTIAL_READ', 'OVERLAPPING_EDITS', 'NO_CHANGE')
        statuses = ('', RuntimeStatus.ERROR, RuntimeStatus.ERROR, RuntimeStatus.FORBIDDEN, RuntimeStatus.INVALID, RuntimeStatus.INVALID)
        for index, (kind, count, required, _, conflicts) in enumerate(self.failures):
            if not kind:
                continue
            if kind not in range(1, len(codes)):
                raise RuntimeError('unknown native edit plan error')
            code = codes[kind]
            fields: dict[str, Any] = {'error_code': code}
            if kind == 2:
                fields['match_count'] = count
            if kind == 3:
                fields.update(required_line_ranges=[list(r) for r in required], covered_line_ranges=[list(r) for r in covered])
            if kind == 4:
                fields.update(conflicting_edit_indices=list(conflicts), conflicting_edit_index=min(conflicts))
            text = ('Overlapping edits were not applied.' if kind == 4 else
                    'These edits together make no change.' if kind == 5 else EDIT_ERROR_MESSAGES[code])
            if kind in (1, 2) and edits:
                text += edit_location_hint(edits[index])
            result[index] = edit_error_result(statuses[kind], text, **fields)
        return result



def decode_plan(value: Reply) -> Plan:
    stage, error, content, patch, before_digest, digest, total, matches, applied, failures, standalone, inherited, cancellation = value
    if stage or error or cancellation:
        raise FilePlanError('File mutation plan cancelled.' if cancellation else f'native file mutation planning failed (stage={stage}, error={error})', cancellation=cancellation)
    return Plan(content.decode('utf-8'), patch.decode('utf-8'), before_digest, digest, total, matches, applied, failures, standalone, inherited)


# Existing portable presentation helpers; consume supplied snapshots only.
def _match_offsets(content: str, search: str) -> tuple[tuple[int, int], ...]:
    matches: list[tuple[int, int]] = []
    cursor = 0
    while True:
        start = content.find(search, cursor)
        if start < 0:
            return tuple(matches)
        end = start + len(search)
        matches.append((start, end))
        cursor = start + 1


def _line_range_for_match(
    content: str,
    start_offset: int,
    end_offset: int,
) -> tuple[int, int]:
    return line_range_for_offsets(content, start_offset, end_offset)


def _post_edit_authority(
    *,
    old_content: str,
    new_content: str,
    replacements: tuple[tuple[int, int, str], ...],
    covered_ranges: tuple[tuple[int, int], ...],
) -> tuple[tuple[tuple[int, int], ...], tuple[tuple[int, int], ...]]:
    """Return exact post-image ranges and transformed unchanged inheritance."""

    old_affected = tuple(
        line_range_for_offsets(old_content, start, end)
        for start, end, _ in replacements
    )
    new_affected: list[tuple[int, int]] = []
    delta = 0
    deltas: list[tuple[int, int]] = []
    for start, end, replacement in replacements:
        new_start = start + delta
        new_end = new_start + len(replacement)
        a, b = old_affected[len(deltas)]
        if any(left <= a and right >= b for left, right in covered_ranges):
            new_affected.append(line_range_for_offsets(new_content, new_start, new_end))
        delta_change = len(replacement) - (end - start)
        delta += delta_change
        deltas.append((end, delta_change))

    inherited: list[tuple[int, int]] = []
    old_starts = text_line_starts(old_content)
    for fragment_start, fragment_end in _subtract_line_ranges(
        covered_ranges,
        old_affected,
    ):
        if not old_starts or fragment_start > len(old_starts):
            continue
        old_offset = old_starts[fragment_start - 1]
        shifted_offset = old_offset + sum(
            change for match_end, change in deltas if match_end <= old_offset
        )
        new_start_line = line_number_at_offset(new_content, shifted_offset)
        inherited.append(
            (new_start_line, new_start_line + (fragment_end - fragment_start))
        )
    return _merge_ranges(new_affected), _merge_ranges(inherited)


def _subtract_line_ranges(
    sources: tuple[tuple[int, int], ...],
    removed: tuple[tuple[int, int], ...],
) -> tuple[tuple[int, int], ...]:
    remaining: list[tuple[int, int]] = []
    for source_start, source_end in _merge_ranges(sources):
        cursor = source_start
        for remove_start, remove_end in _merge_ranges(removed):
            if remove_end < cursor or remove_start > source_end:
                continue
            if remove_start > cursor:
                remaining.append((cursor, min(source_end, remove_start - 1)))
            cursor = max(cursor, remove_end + 1)
            if cursor > source_end:
                break
        if cursor <= source_end:
            remaining.append((cursor, source_end))
    return tuple(remaining)


def _merge_ranges(
    ranges: tuple[tuple[int, int], ...] | list[tuple[int, int]],
) -> tuple[tuple[int, int], ...]:
    merged: list[tuple[int, int]] = []
    for start, end in sorted(
        (max(1, int(start)), max(1, int(end)))
        for start, end in ranges
        if int(end) >= int(start)
    ):
        if not merged or start > merged[-1][1] + 1:
            merged.append((start, end))
        else:
            merged[-1] = (merged[-1][0], max(merged[-1][1], end))
    return tuple(merged)


def _unified_diff(file_path: str, old: str, new: str, context: int = 3) -> str:
    """Return a unified diff string between *old* and *new* content."""
    old_lines = old.splitlines(keepends=True)
    new_lines = new.splitlines(keepends=True)
    diff = difflib.unified_diff(old_lines, new_lines, fromfile=file_path, tofile=file_path, n=context)
    return "".join(diff)


def present_edit(file_path: str, resolved: Path, edits: list[Any], failures: dict[int, CapabilityResult],
             cached_state: FileState, cached_content: str, new_content: str, applied: list[int],
             plan: Plan | None, replacements: Any = ()) -> CapabilityResult:
    # 6. Generate unified diff patch.
    patch = plan.patch if plan is not None else _unified_diff(str(resolved), cached_content, new_content)
    failed = edit_failure_details(failures)
    for item in failed:
        # Locations from validation refer to the pre-image. Supply current
        # match locations after successful edits have shifted the file.
        for key in ("required_line_ranges", "covered_line_ranges", "match_count"):
            if key in item:
                item["original_" + key] = item.pop(key)
        edit = edits[item["edit_index"]]
        if isinstance(edit, dict) and isinstance(edit.get("old_string"), str) and edit["old_string"]:
            item["current_match_line_ranges"] = ([list(r) for r in plan.failures[item["edit_index"]][3]] if plan is not None else
                [list(_line_range_for_match(new_content, start, end)) for start, end in _match_offsets(new_content, edit["old_string"])])
    report = json.dumps({"applied_edit_indices": applied, "failed_edits": failed}, ensure_ascii=False) + "\n"
    recovery_hint = ""
    if failed:
        failed_indices = ", ".join(str(item["edit_index"]) for item in failed)
        subject = f"edits {failed_indices} failed and were" if len(failed) > 1 else f"edit {failed_indices} failed and was"
        codes = ", ".join(dict.fromkeys(str(item.get("error_code") or "unknown") for item in failed))
        report = f"Applied {len(applied)} of {len(edits)} edits; {subject} not applied ({codes}; see failed_edits).\n" + report
        recovery_hint = (
            f"Only the failed edits ({failed_indices}) need attention; do not resubmit applied edits. "
            "Use current_match_line_ranges and the patch below to re-plan them."
        )
    llm_text = report + patch
    if plan is not None:
        standalone_ranges, inherited_ranges = plan.standalone, plan.inherited
    else:
        standalone_ranges, inherited_ranges = _post_edit_authority(
            old_content=cached_content,
            new_content=new_content,
            replacements=tuple((start, end, text) for start, end, text, _ in replacements),
            covered_ranges=(
                ((1, count_text_lines(cached_content)),)
                if cached_state.full_view and count_text_lines(cached_content) > 0
                else cached_state.covered_ranges
            ),
        )
    proof_length = max(1, len(patch))
    manifest = FileDeliveryManifest(
        file_key=str(resolved),
        digest=plan.digest if plan is not None else content_digest(new_content),
        total_lines=plan.total_lines if plan is not None else count_text_lines(new_content),
        spans=tuple(
            FileDeliverySpan(
                start_offset=len(report),
                end_offset=len(report) + proof_length,
                start_line=start_line,
                end_line=end_line,
                visible_start_in_line=0,
                visible_end_in_line=proof_length,
                line_length=proof_length,
            )
            for start_line, end_line in standalone_ranges
        ),
        empty_file=(new_content == ""),
        operation="edit",
        before_digest=plan.before_digest if plan is not None else content_digest(cached_content),
        inherited_ranges=inherited_ranges,
        parent_result_ids=cached_state.authority_result_ids,
    )

    return CapabilityResult(
        status=RuntimeStatus.OK,
        text=llm_text,
        llm_text=llm_text,
        structured={
            "file_path": str(resolved),
            "patch": patch,
            "match_count": plan.match_count if plan is not None else len(replacements),
            "edit_count": len(applied),
            "applied_edit_indices": applied,
            "failed_edits": failed,
        },
        recovery_hint=recovery_hint,
        context_delivery=manifest.to_dict(),
    )


def prepare_edit_input(args: dict[str, Any]) -> tuple[str, list[Any], dict[int, CapabilityResult]] | CapabilityResult:
    file_path = str(args.get("file_path") or "").strip()
    edits = args.get("edits")
    if not file_path:
        return edit_error_result(RuntimeStatus.INVALID, "file_path is required", reason="missing_file_path")
    if set(args) - {"file_path", "edits"} or not isinstance(edits, list) or not edits:
        return edit_error_result(RuntimeStatus.INVALID, "Provide file_path and a nonempty edits array.", reason="bad_edits")
    failures: dict[int, CapabilityResult] = {}
    for index, edit in enumerate(edits):
        invalid = validate_edit_input(edit)
        if invalid is not None:
            failures[index] = edit_error_result(RuntimeStatus.INVALID, invalid[1], error_code=invalid[0])
    if len(failures) == len(edits):
        return edit_batch_error(file_path, failures)
    return file_path, edits, failures
