"""Low-friction whole-file create-or-overwrite tool for UTF-8 text files."""

from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from pal.execution.contracts import CapabilityResult
from pal.execution.tool_facade import EffectOutcome, EffectReceipt
from pal.execution.file_state import (
    FileContentChangedError,
    FileSnapshotReadError,
    FileState,
    FileStateCache,
    SessionFileStateCache,
    atomic_compare_and_swap_utf8,
    file_exists,
    file_is_dir,
    file_is_file,
    make_file_parents,
    resolve_file_path,
)
from pal.shared import RuntimeStatus
from pal.shared.diagnostics import exception_reason
from pal.execution.file_tool_contracts import (
    MAX_CONTENT_BYTES as MAX_CONTENT_BYTES,
    ERR_FILE_NOT_FOUND as ERR_FILE_NOT_FOUND,
    ERR_MISSING_CONTENT as ERR_MISSING_CONTENT,
    ERR_MISSING_FILE_PATH as ERR_MISSING_FILE_PATH,
    ERR_NOT_A_FILE as ERR_NOT_A_FILE,
    ERR_NOT_READ as ERR_NOT_READ,
    ERR_PARTIAL_READ as ERR_PARTIAL_READ,
    ERR_PARENT_DIR_NOT_FOUND as ERR_PARENT_DIR_NOT_FOUND,
    ERR_PARENT_NOT_DIRECTORY as ERR_PARENT_NOT_DIRECTORY,
    ERR_STALE_FILE as ERR_STALE_FILE,
    ERR_BINARY_CONTENT as ERR_BINARY_CONTENT,
    ERR_CONTENT_TOO_LARGE as ERR_CONTENT_TOO_LARGE,
    ERR_WRITE_FAILED as ERR_WRITE_FAILED,
    ERR_READ_FAILED as ERR_READ_FAILED,
    ERR_FILE_CANCELLED as ERR_FILE_CANCELLED,
    FILE_WRITE_ERROR_MESSAGES as _ERROR_LLMS, file_write_error_result as _err,
    validate_write_content as _validate_content, present_write as _ok, prepare_write_input,
)


@dataclass
class FileWriteTool:
    """Create a missing file or replace a fully-read existing file."""

    cache: FileStateCache = field(default_factory=FileStateCache)
    def invoke(self, args: dict[str, Any]) -> CapabilityResult:
        prepared = _prepare_write(args)
        if isinstance(prepared, CapabilityResult):
            return prepared
        resolved, content = prepared

        from pal.execution.native_logical_state import NativeLogicalState
        if isinstance(self.cache, SessionFileStateCache) and isinstance(self.cache.backend, NativeLogicalState):
            result = self.cache.backend.mutate_file(resolved, session=self.cache.context.execution_lifetime_id,
                content=content, visible=self.cache.visible_result_ids)
            if isinstance(result, CapabilityResult):
                return result
            return _ok(resolved, result.plan.content, old_content='', created=result.created, parent_result_ids=result.parents, plan=result.plan)

        if file_exists(resolved):
            return self._overwrite(resolved, content)
        return self._create(resolved, content)

    async def ainvoke(self, args: dict[str, Any], **kwargs: Any) -> CapabilityResult:
        _ = kwargs
        from pal.execution.native_logical_state import NativeLogicalState
        if isinstance(self.cache, SessionFileStateCache) and isinstance(self.cache.backend, NativeLogicalState):
            return await self.cache.backend.ainvoke_file_tool('write', args,
                session=self.cache.context.execution_lifetime_id, cache_visible=self.cache.visible_result_ids)
        return self.invoke(args)

    def _create(self, resolved: Path, content: str) -> CapabilityResult:
        if file_exists(resolved):
            return self._overwrite(resolved, content)
        from pal.execution.native_file_text import FilePlanError, prepare_write, remember
        try:
            plan = prepare_write(self.cache, resolved, "", content)
        except FilePlanError as exc:
            return _err(RuntimeStatus.ERROR, ERR_FILE_CANCELLED if exc.cancellation else ERR_WRITE_FAILED,
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED) if exc.cancellation else None,
                file_path=str(resolved), details=str(exc))
        parent = resolved.parent
        parent_creation_attempted = not file_exists(parent)
        if parent_creation_attempted:
            try:
                make_file_parents(parent)
            except OSError as exc:
                return _err(RuntimeStatus.ERROR, ERR_WRITE_FAILED, file_path=str(resolved), details=exception_reason(exc),
                            effect_receipt=_parent_creation_receipt(parent, True))
        if not file_is_dir(parent):
            return _err(RuntimeStatus.INVALID, ERR_PARENT_NOT_DIRECTORY, file_path=str(resolved),
                        effect_receipt=_parent_creation_receipt(parent, parent_creation_attempted))

        try:
            atomic_compare_and_swap_utf8(
                resolved,
                expected_content=None,
                new_content=content,
                create_parents=True,
            )
        except FileContentChangedError as exc:
            return _err(RuntimeStatus.FORBIDDEN, ERR_STALE_FILE, file_path=str(resolved),
                        details=exception_reason(exc),
                        effect_receipt=_parent_creation_receipt(parent, parent_creation_attempted))
        except OSError as exc:
            return _err(RuntimeStatus.ERROR, ERR_WRITE_FAILED, file_path=str(resolved), details=exception_reason(exc), commit_uncertain=True)

        if plan is not None:
            assert isinstance(self.cache, SessionFileStateCache)
            remember(self.cache, resolved, plan)
        else:
            self.cache.mark_read(resolved, content)
        return _ok(
            resolved,
            content,
            old_content="",
            created=True,
            parent_result_ids=(),
            plan=plan,
        )

    def _overwrite(self, resolved: Path, content: str) -> CapabilityResult:
        cached = self._require_current_snapshot(resolved)
        if isinstance(cached, CapabilityResult):
            return cached

        from pal.execution.native_file_text import FilePlanError, prepare_write, remember
        try:
            plan = prepare_write(self.cache, resolved, cached.content, content)
        except FilePlanError as exc:
            return _err(RuntimeStatus.ERROR, ERR_FILE_CANCELLED if exc.cancellation else ERR_WRITE_FAILED,
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED) if exc.cancellation else None,
                file_path=str(resolved), details=str(exc))
        try:
            atomic_compare_and_swap_utf8(
                resolved,
                expected_content=cached.content,
                new_content=content,
            )
        except FileContentChangedError as exc:
            self.cache.invalidate(resolved)
            return _err(RuntimeStatus.FORBIDDEN, ERR_STALE_FILE, file_path=str(resolved), details=exception_reason(exc))
        except OSError as exc:
            return _err(RuntimeStatus.ERROR, ERR_WRITE_FAILED, file_path=str(resolved), details=exception_reason(exc), commit_uncertain=True)

        if plan is not None:
            assert isinstance(self.cache, SessionFileStateCache)
            remember(self.cache, resolved, plan)
        else:
            self.cache.mark_read(resolved, content)
        return _ok(
            resolved,
            content,
            old_content=cached.content,
            created=False,
            parent_result_ids=cached.authority_result_ids,
            plan=plan,
        )

    def _require_current_snapshot(self, resolved: Path) -> FileState | CapabilityResult:
        if not file_exists(resolved):
            return _err(RuntimeStatus.ERROR, ERR_FILE_NOT_FOUND, file_path=str(resolved))
        if not file_is_file(resolved):
            return _err(RuntimeStatus.ERROR, ERR_NOT_A_FILE, file_path=str(resolved))

        had_record = resolved in self.cache
        try:
            cached_state = self.cache.get_valid_state(resolved)
        except FileSnapshotReadError as exc:
            return _err(RuntimeStatus.ERROR, ERR_READ_FAILED, file_path=str(resolved), details=exception_reason(exc))
        if cached_state is None:
            if not had_record:
                return _err(RuntimeStatus.FORBIDDEN, ERR_NOT_READ, file_path=str(resolved))
            return _err(RuntimeStatus.FORBIDDEN, ERR_STALE_FILE, file_path=str(resolved))
        if not cached_state.full_view:
            return _err(RuntimeStatus.FORBIDDEN, ERR_PARTIAL_READ, file_path=str(resolved))
        return cached_state


def _parent_creation_receipt(parent: Path, attempted: bool) -> EffectReceipt | None:
    return (EffectReceipt(outcome=EffectOutcome.UNKNOWN, receipt={"parent_creation_attempted": str(parent)})
            if attempted else None)


def _prepare_write(args: dict[str, Any]) -> tuple[Path, str] | CapabilityResult:
    return prepare_write_input(args, resolve_file_path)
