"""Apply valid exact replacements against one authorized local UTF-8 snapshot.

Every edit matches the original content. All matches must have been read and
must remain current through the final content comparison and atomic write.
"""

from __future__ import annotations

import heapq
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, TYPE_CHECKING

from pal.execution.contracts import CapabilityResult
from pal.execution.file_edit_contracts import (
    ERR_NOT_READ,
    ERR_PARTIAL_READ,
    ERR_STALE_FILE,
    ERR_MULTIPLE_MATCHES,
    ERR_NOT_FOUND_MATCH,
    ERR_EMPTY_OLD_STRING,
    ERR_NO_CHANGE,
    EDIT_ERROR_MESSAGES as _ERROR_LLMS,
    validate_edit_input as _validate_edit,
    edit_error_result as _err,
    edit_failure_details as _failure_details,
    edit_batch_error as _batch_error,
    annotate_applied_edit_failure as _applied_failure,
    present_edit, prepare_edit_input as _prepare_edit,
    _match_offsets as _match_offsets, _line_range_for_match as _line_range_for_match,
    _post_edit_authority as _post_edit_authority, _subtract_line_ranges as _subtract_line_ranges,
    _merge_ranges as _merge_ranges, _unified_diff as _unified_diff,
)
from pal.execution.tool_facade import EffectOutcome, ToolExecutionError
from pal.execution.file_state import (
    FileContentChangedError,
    FileSnapshotReadError,
    FileStateCache,
    FileState,
    SessionFileStateCache,
    atomic_compare_and_swap_utf8,
    line_number_at_offset,
    line_range_for_offsets,
    resolve_file_path,
    text_line_starts,
)
from pal.execution.session_state import (
    FileDeliveryManifest,
    FileDeliverySpan,
    content_digest,
    count_text_lines,
)
from pal.shared import RuntimeStatus
from pal.shared.diagnostics import exception_reason


if TYPE_CHECKING:
    from pal.execution.file_edit_contracts import Plan


@dataclass
class FileEditTool:
    """Business handler for read-before-edit file mutations.

    Parameters
    ----------
    cache:
        Shared :class:`FileStateCache` instance.  The cache must be populated
        externally (e.g. by a file-read tool) *before* ``invoke`` is called.
    """

    cache: FileStateCache = field(default_factory=FileStateCache)

    def invoke(self, args: dict[str, Any]) -> CapabilityResult:
        prepared = _prepare_edit(args)
        if isinstance(prepared, CapabilityResult):
            return prepared
        file_path, edits, failures = prepared
        plan: Plan | None
        cached_state: FileState | None

        from pal.execution.native_logical_state import NativeLogicalState
        if isinstance(self.cache, SessionFileStateCache) and isinstance(self.cache.backend, NativeLogicalState):
            try:
                resolved = resolve_file_path(file_path)
            except (OSError, ValueError) as exc:
                return _err(RuntimeStatus.ERROR, str(exc), error_code='READ_FAILED', file_path=file_path)
            result = self.cache.backend.mutate_file(resolved, session=self.cache.context.execution_lifetime_id,
                edits=edits, visible=self.cache.visible_result_ids)
            if isinstance(result, CapabilityResult):
                return result
            plan = result.plan
            failures.update(plan.errors(result.covered))
            if not plan.match_count:
                return _batch_error(file_path, failures)
            cached_state = FileState(content='', mtime_ns=0, covered_ranges=result.covered, authority_result_ids=result.parents)
            return self._present(file_path, resolved, edits, failures, cached_state, '', plan.content, list(plan.applied), plan)

        # 1. Check that file has been read (cached).
        # Capture presence before get_valid(), because stale entries are
        # evicted as a side effect of validation.
        had_record = file_path in self.cache
        try:
            cached_state = self.cache.get_valid_state(file_path)
        except FileSnapshotReadError as exc:
            return _err(RuntimeStatus.ERROR, "Could not read the file before editing.\n" + exception_reason(exc),
                        error_code="READ_FAILED", file_path=file_path)
        if cached_state is None:
            if not had_record:
                return _err(
                    RuntimeStatus.FORBIDDEN,
                    _ERROR_LLMS[ERR_NOT_READ],
                    error_code=ERR_NOT_READ,
                    file_path=file_path,
                )
            else:
                return _err(
                    RuntimeStatus.FORBIDDEN,
                    _ERROR_LLMS[ERR_STALE_FILE],
                    error_code=ERR_STALE_FILE,
                    file_path=file_path,
                )
        else:
            cached_content = cached_state.content

        try:
            resolved = resolve_file_path(file_path)
        except OSError as exc:
            return _err(
                RuntimeStatus.ERROR,
                "Failed to resolve file before editing:\n" + exception_reason(exc),
                error_code="READ_FAILED",
                file_path=file_path,
            )

        from pal.execution.native_file_text import FilePlanError, prepare_edit, remember
        try:
            plan = prepare_edit(self.cache, resolved, cached_content, edits, cached_state)
        except FilePlanError as exc:
            return _err(RuntimeStatus.ERROR, str(exc), error_code="FILE_CANCELLED" if exc.cancellation else "FILE_PLAN_FAILED", file_path=str(resolved))
        if plan is not None:
            failures.update(plan.errors(cached_state.covered_ranges))
            if not plan.match_count:
                return _batch_error(file_path, failures)
            new_content = plan.content
            applied = list(plan.applied)
        else:
            # Resolve every replacement against the same pre-image before writing.
            replacements: list[tuple[int, int, str, int]] = []
            for index, edit in enumerate(edits):
                if index in failures:
                    continue
                matches = _plan_exact_edit(cached_content, cached_state, edit)
                if isinstance(matches, CapabilityResult):
                    failures[index] = matches
                    continue
                replacements.extend((start, end, edit["new_string"], index) for start, end in matches)
            replacements.sort(key=lambda item: (item[0], item[1]))
            for index, conflicts in _overlapping_edits(replacements).items():
                failures[index] = _err(RuntimeStatus.INVALID, "Overlapping edits were not applied.",
                    error_code="OVERLAPPING_EDITS", conflicting_edit_indices=sorted(conflicts),
                    conflicting_edit_index=min(conflicts))
            replacements = [item for item in replacements if item[3] not in failures]
            if not replacements:
                return _batch_error(file_path, failures)
            chunks: list[str] = []
            cursor = 0
            for start, end, replacement, _ in replacements:
                chunks.extend((cached_content[cursor:start], replacement))
                cursor = end
            chunks.append(cached_content[cursor:])
            new_content = "".join(chunks)
            if new_content == cached_content:
                for index in {item[3] for item in replacements}:
                    failures[index] = _err(RuntimeStatus.INVALID, "These edits together make no change.", error_code=ERR_NO_CHANGE)
                return _batch_error(file_path, failures)

            applied = sorted({item[3] for item in replacements})

        # 4. Commit only if the exact authorized pre-image is still current.
        try:
            atomic_compare_and_swap_utf8(
                resolved,
                expected_content=cached_content,
                new_content=new_content,
            )
        except ToolExecutionError as exc:
            self.cache.invalidate(file_path)
            _applied_failure(exc, applied, failures)
            raise
        except FileContentChangedError as exc:
            self.cache.invalidate(file_path)
            return _err(
                RuntimeStatus.FORBIDDEN,
                _ERROR_LLMS[ERR_STALE_FILE] + "\n" + exception_reason(exc),
                error_code=ERR_STALE_FILE,
                file_path=file_path,
            )
        except OSError as exc:
            self.cache.invalidate(file_path)
            return _err(
                RuntimeStatus.ERROR,
                "File write reported an error. Commit outcome is uncertain; read the current file before retrying.\n" + exception_reason(exc),
                error_code="WRITE_FAILED",
                file_path=file_path,
            )

        # 5. Record the new content; delivery below determines read authority.
        if plan is not None:
            assert isinstance(self.cache, SessionFileStateCache)
            remember(self.cache, resolved, plan)
        else:
            self.cache.mark_read(resolved, new_content)

        return self._present(file_path, resolved, edits, failures, cached_state, cached_content, new_content, applied, plan,
                             replacements if plan is None else ())

    _present = staticmethod(present_edit)

    async def ainvoke(self, args: dict[str, Any], **kwargs: Any) -> CapabilityResult:
        _ = kwargs
        from pal.execution.native_logical_state import NativeLogicalState
        if isinstance(self.cache, SessionFileStateCache) and isinstance(self.cache.backend, NativeLogicalState):
            return await self.cache.backend.ainvoke_file_tool('edit', args,
                session=self.cache.context.execution_lifetime_id, cache_visible=self.cache.visible_result_ids)
        return self.invoke(args)


# ------------------------------------------------------------------
# Module-level helpers
# ------------------------------------------------------------------


def _overlapping_edits(replacements) -> dict[int, set[int]]:
    active: list[tuple[int, int]] = []
    owners: dict[int, int] = {}
    conflicts: dict[int, set[int]] = {}
    for start, end, _, index in replacements:
        while active and active[0][0] <= start:
            _, owner = heapq.heappop(active)
            owners[owner] -= 1
            if not owners[owner]:
                del owners[owner]
        for owner in owners:
            conflicts.setdefault(index, set()).add(owner)
            conflicts.setdefault(owner, set()).add(index)
        heapq.heappush(active, (end, index))
        owners[index] = owners.get(index, 0) + 1
    return conflicts


def _plan_exact_edit(content, state, edit):
    """Internal single-edit planner. Never mutates a file or its read authority."""
    matches = _match_offsets(content, edit["old_string"])
    if not matches:
        return _err(RuntimeStatus.ERROR, _ERROR_LLMS[ERR_NOT_FOUND_MATCH], error_code=ERR_NOT_FOUND_MATCH)
    if len(matches) > 1 and not edit.get("replace_all", False):
        return _err(RuntimeStatus.ERROR, _ERROR_LLMS[ERR_MULTIPLE_MATCHES],
                    error_code=ERR_MULTIPLE_MATCHES, match_count=len(matches))
    ranges = tuple(_line_range_for_match(content, start, end) for start, end in matches)
    if not all(state.covers_lines(start, end) for start, end in ranges):
        return _err(RuntimeStatus.FORBIDDEN, _ERROR_LLMS[ERR_PARTIAL_READ], error_code=ERR_PARTIAL_READ,
                    required_line_ranges=[list(item) for item in ranges],
                    covered_line_ranges=[list(item) for item in state.covered_ranges])
    return matches
