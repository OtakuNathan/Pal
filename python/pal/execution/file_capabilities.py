from __future__ import annotations

from dataclasses import replace
from typing import Callable, TypeVar, cast
from pal.execution.contracts import CapabilityResult, ExecutionRuntimePort
from pal.execution.session_state import LogicalExecutionContext
from pal.shared.tool_protocol import ToolCallIR

from uuid import uuid4

from pal.execution.io_tool_models import (
    ExecutionFileCapabilitiesFileCapabilityMixinDeleteInput,
    ExecutionFileCapabilitiesFileCapabilityMixinDeleteOutput,
    ExecutionFileCapabilitiesFileCapabilityMixinEditInput,
    ExecutionFileCapabilitiesFileCapabilityMixinEditOutput,
    ExecutionFileCapabilitiesFileCapabilityMixinReadInput,
    ExecutionFileCapabilitiesFileCapabilityMixinReadOutput,
    ExecutionFileCapabilitiesFileCapabilityMixinStateInput,
    ExecutionFileCapabilitiesFileCapabilityMixinStateOutput,
    ExecutionFileCapabilitiesFileCapabilityMixinWriteInput,
    ExecutionFileCapabilitiesFileCapabilityMixinWriteOutput,
)
from pal.execution.tool_facade import NextToolHint, ToolGuidance

from pal.execution.file_edit import FileEditTool
from pal.execution.native_file_mutation import Mutation
from pal.execution.file_read import (
    FileReadTool,
    _prepare_read,
    SessionFileVisibilityCache,
)
from pal.execution.file_state import (
    FileState,
    resolve_file_path,
    FileStateCache,
    FileStateTool,
    SessionFileStateCache,
)
from pal.execution.file_write import FileWriteTool
from pal.execution.file_tool_contracts import _requested_blocks, _used_explicit_ranges, prepare_write_input, present_write
from pal.execution.file_edit_contracts import edit_batch_error, edit_error_result, prepare_edit_input, present_edit
from pal.execution.native_logical_state import NativeLogicalState
from pal.execution.facet_logical import FacetLogicalState
from pal.execution.path_delete import PathDeleteTool
from pal.execution.tool_facade import EffectOutcome, EffectReceipt, ToolRejectedError
from pal.execution.tool_semantics import (
    DIRECT_LOCAL_READ,
    DIRECT_LOCAL_WRITE,
    DIRECT_UNSAFE_LOCAL_WRITE,
    INDIRECT_LOCAL_READ,
    INDIRECT_LOCAL_WRITE,
)
from pal.shared import OPERATION_NAMESPACE, IntrospectionCall, IntrospectionResult, RuntimeStatus, capability_action


FILE_READ_GUIDANCE = ToolGuidance(
    search_domain="file",
    search_domain_description="Read, write and edit local files.",
    search_objects=('file', 'files'),
    search_terms=('local', 'text', 'source', 'code', 'config', 'configuration', 'show',),
    purpose=(
        "Read selected lines or multiple ranges from one UTF-8 file on target (default 0, local). "
        "Remote IDs and names use the run_shell resolver and require a compatible worker. "
        "When an unchanged marker is returned, reuse the earlier result."
    ),
    use_when=(
        "Reading local source, configuration, immutable output snapshots, or an artifact's supplied text_file.file_path. Use ranges for multiple "
        "blocks of the same file (for example scattered definitions found by rg) instead of "
        "several single-range calls; each block renders with its own header and truncation note. "
        "Search locates relevant code; before using edit_file, use read_file to deliver the affected ranges. "
        "Reuse valid delivered reads. Shell output and reads of output snapshots do not authorize edits to the original file."
    ),
    do_not_use_when=(
        "Binary files, images, or raw PDFs/audio. Use their extracted text_file path when supplied. Reading several different "
        "files at once (read_file reads one file per call; batch ranges apply within one file). "
        "offset and limit here count lines, not characters. "
        "Do not re-read an unchanged covered block after read_file returns an unchanged marker; "
        "use the earlier result unless the file changed or another range is needed."
    ),
    failure_next_steps=(
        "For READ_FAILED, check the path's permissions or existence with run_shell before retrying."
    ),
    next_tool_hints=(
        NextToolHint(
            name="edit_file",
            use_when="The affected source-file lines were delivered by read_file and a focused exact replacement is required; an output snapshot is not the source file.",
        ),
        NextToolHint(
            name="write_file",
            use_when="A new text file is needed, or a fully-read existing file must be replaced completely.",
        ),
    ),
)

FILE_EDIT_GUIDANCE = ToolGuidance(
    search_objects=('file', 'files'),
    search_terms=('local', 'text', 'source', 'code', 'replace', 'patch', 'modify', 'update',),
    purpose="Apply valid exact replacements to one target UTF-8 file and report any failed items.",
    use_when=(
        "Making a focused change to an existing text file whose affected lines were delivered by read_file and remain in the current logical "
        "context. Supply edits=[{old_string, new_string, replace_all?}]. All items match the original read snapshot; "
        "Overlapping items fail together; other valid items are applied. Each match must be unique unless that item requests replace_all=true. "
        "Every affected range must have been delivered and remain valid; reading the entire file is not required. "
        "Results identify applied indices and failed items; only failed items need further attention. "
        "Use separate calls for separate files."
    ),
    do_not_use_when=(
        "Creating a file or replacing its complete contents (use write_file)."
    ),
    failure_next_steps=(
        "For WRITE_FAILED the commit outcome is uncertain: read the current file before deciding whether to retry. "
        "Do not resubmit applied items."
    ),
)

FILE_WRITE_GUIDANCE = ToolGuidance(
    search_objects=('file', 'files'),
    search_terms=('local', 'text', 'source', 'code', 'create', 'save',),
    purpose="Write complete UTF-8 text content to a file on the selected target, creating it or replacing all of its contents.",
    use_when=(
        "Creating a text file, or intentionally replacing an existing file's complete contents after its complete "
        "current version has been read. Missing parent directories are created. target=0 is local; remote names and IDs use the same resolver as run_shell. Paths belong to that target."
    ),
    do_not_use_when=(
        "Focused changes to an existing file (use edit_file). Do not overwrite an existing file from a partial, "
        "retired, or stale read snapshot."
    ),
    failure_next_steps=(
        "For WRITE_FAILED the commit outcome is uncertain: read the current file before deciding whether to retry."
    ),
)

# OS failures may follow a partial commit. Explicit receipts take precedence
# for paths that already attempted another effect, such as parent creation.
_EFFECT_UNCERTAIN_CODES = frozenset({"WRITE_FAILED", "DELETE_FAILED"})

_READ_RECOVERY_HINTS = {
    "FILE_CANCELLED": "Inspect the original operation receipt. Cancellation does not undo an applied write; do not repeat applied edits.",
    "FILE_PLAN_FAILED": "No file mutation was submitted. Retry when the native file service is available.",
    "FILE_CONTEXT_CHANGED": "Repeat the read in the current execution context; the rejected result grants no file authority.",
    "FILE_NOT_FOUND": "Correct the path; use run_shell with rg --files or a bounded listing to locate the file.",
    "NOT_A_FILE": "The path is not a regular file; correct the path or list the directory with run_shell.",
    "INVALID_ARGUMENT": "offset and limit (including every ranges entry) must be positive integers.",
    "UNSUPPORTED_TEXT_ENCODING": "The file is not UTF-8 text; do not retry read_file. Use a supplied text_file path or a binary-aware workflow.",
}
_EDIT_RECOVERY_HINTS = {
    "READ_FAILED": "Inspect the path and permissions described in the error before retrying; no edits were applied.",
    "NOT_READ": "Read the affected lines with read_file, then retry the edits.",
    "PARTIAL_READ": "Read the line ranges listed in required_line_ranges, then retry the failed edits.",
    "STALE_FILE": "The read snapshot could not be confirmed. Resolve any reported read error, then read the current affected ranges and re-plan the edits; do not resend them unchanged.",
    "NOT_FOUND_MATCH": "Copy old_string exactly from the current read_file output without line numbers or notices. Preserve whitespace and line endings; encode CRLF as \\r\\n in JSON strings.",
    "MULTIPLE_MATCHES": "Add surrounding lines to old_string until it is unique; use replace_all=true only if every occurrence should change.",
    "OVERLAPPING_EDITS": "Merge the overlapping items into one edit.",
    "NO_CHANGE": "Make new_string differ from old_string, or drop the item.",
    "EMPTY_OLD_STRING": "old_string must contain the exact text to replace; use write_file to create a file.",
}
_WRITE_RECOVERY_HINTS = {
    "FILE_NOT_FOUND": "The file disappeared before validation. Check the intended path before deciding whether to create it.",
    "NOT_A_FILE": "The path is not a regular file; choose the intended file path.",
    "READ_FAILED": "Inspect the path and permissions described in the error before retrying; no file replacement was attempted.",
    "WRITE_FAILED": "Path validation failed before writing; correct the path using the reported cause.",
    "NOT_READ": "Read the complete current file with read_file before replacing it, or use edit_file for a focused change.",
    "PARTIAL_READ": "Only part of the file was read. Read the complete file before replacing it, or use edit_file for a focused change.",
    "STALE_FILE": "The read snapshot could not be confirmed. Resolve any reported read error, then read the complete current file and reassess before replacing it.",
    "PARENT_NOT_DIRECTORY": "A parent path component is not a directory; choose a different path.",
    "BINARY_CONTENT": "write_file accepts UTF-8 text only; do not resend the same content.",
    "CONTENT_TOO_LARGE": "The content exceeds the write limit; do not resend it unchanged.",
}
_DELETE_RECOVERY_HINTS = {
    "DELETE_FAILED": "Path validation failed before deletion; correct the path using the reported cause.",
    "READ_FAILED": "The file could not be read before deletion; inspect its permissions before deciding whether to retry.",
    "PATH_NOT_FOUND": "Nothing exists at this path. Verify the path only if you expected it to exist.",
    "DIRECTORY_REQUIRES_RECURSIVE": "Set recursive=true only if deleting the directory and all of its contents is intended.",
    "SHA256_NOT_SUPPORTED_FOR_DIRECTORY": "expected_sha256 checks files only; omit it only if deleting the whole directory is intended.",
    "SHA256_NOT_SUPPORTED_FOR_SYMLINK": "expected_sha256 checks regular files only; omit it only if deleting the symbolic link itself is intended. The target will be preserved.",
    "INVALID_SHA256": "Supply a 64-character hexadecimal SHA-256 digest from the intended file.",
    "UNSUPPORTED_PATH": "The path is not a regular file or directory; inspect its type before choosing an appropriate operation.",
    "SHA256_MISMATCH": "The file's content differs from expected_sha256. Inspect the file before deciding whether to delete it.",
    "UNSAFE_PATH": "This path is protected from deletion; do not delete it by other means.",
}


def _reject_pre_effect_failure(result: IntrospectionResult, hints: dict[str, str]) -> IntrospectionResult:
    """Report a refusal that happened before any effect as a rejected call."""

    if result.status == RuntimeStatus.OK:
        failed = (result.structured or {}).get("failed_edits") or ()
        recovery = " ".join(dict.fromkeys(hints[item["error_code"]] for item in failed
            if isinstance(item, dict) and item.get("error_code") in hints))
        if recovery:
            return replace(result, recovery_hint=" ".join(filter(None, (result.recovery_hint, recovery))))
        return result
    structured = dict(result.structured or {})
    error_code = str(structured.get("error_code") or structured.get("reason") or "invalid_request")
    if hints is _READ_RECOVERY_HINTS:
        return replace(result, effect_receipt=EffectReceipt(outcome=EffectOutcome.NONE),
                       recovery_hint=hints.get(error_code, FILE_READ_GUIDANCE.failure_next_steps))
    receipt = result.effect_receipt
    if receipt is not None and receipt.outcome in {EffectOutcome.APPLIED, EffectOutcome.UNKNOWN}:
        return replace(result, recovery_hint=result.recovery_hint or hints.get(error_code, ""))
    if error_code in _EFFECT_UNCERTAIN_CODES and result.status == RuntimeStatus.ERROR:
        return result
    failed_codes = [
        str(item.get("error_code") or "")
        for item in structured.get("failed_edits") or ()
        if isinstance(item, dict)
    ] or [error_code]
    recovery = " ".join(dict.fromkeys(hints[code] for code in failed_codes if code in hints))
    raise ToolRejectedError(
        str(result.llm_text or result.text),
        error_code=error_code,
        details=structured,
        recovery_hint=recovery,
    )


def get_file_state_cache() -> FileStateCache:
    """Return an isolated legacy cache for direct business-handler callers."""

    return FileStateCache()


FileTool = FileReadTool | FileEditTool | FileWriteTool


def _tool_capability_result(tool: FileTool | PathDeleteTool | FileStateTool, args: dict[str, object]) -> IntrospectionResult:
    return tool.invoke(dict(args))


T = TypeVar('T')


def _file_operation(call: IntrospectionCall, invoke: Callable[[], T]) -> T:
    runtime = cast(ExecutionRuntimePort, call.meta['execution_runtime'])
    backend = runtime.logical_state
    return backend.run_file_operation(invoke) if isinstance(backend, NativeLogicalState) else invoke()


def _file_tool_result(
    tool: FileTool,
    call: IntrospectionCall,
    *,
    defer_delivery: bool,
    context: LogicalExecutionContext,
    hints: dict[str, str],
) -> IntrospectionResult:
    return _file_operation(call, lambda: _file_tool_result_body(tool, call,
        defer_delivery=defer_delivery, context=context, hints=hints))


def _prepare_file_tool(tool: FileTool, call: IntrospectionCall, context: LogicalExecutionContext):
    if type(call.args.get("target", 0)) is not int or call.args.get("target", 0) != 0:
        raise ToolRejectedError("Remote file access requires the remote execution plugin.",
                                error_code="unsupported_target")
    call = replace(call, args={key: value for key, value in call.args.items() if key != "target"})
    runtime = cast(ExecutionRuntimePort, call.meta["execution_runtime"])
    snapshots = runtime.result_snapshots
    path = str(call.args.get("file_path") or "")
    ref = snapshots.lookup_path(path) if snapshots is not None and path else None
    if (snapshots is not None and path and snapshots.manages_path(path)
            and isinstance(tool, (FileEditTool, FileWriteTool))):
        raise ToolRejectedError("Output snapshots are immutable copies, not editable source files.", error_code="immutable_result_snapshot",
            recovery_hint="Read the original source file before editing it; output snapshots are retained evidence copies.")
    tool_call = call.meta.get("tool_call")
    delivery_id = tool_call.call_id if isinstance(tool_call, ToolCallIR) else uuid4().hex
    if ref is not None and snapshots is not None:
        snapshots.retain_delivery((ref,), lifetime=context.execution_lifetime_id, call_id=delivery_id)
    return call, runtime, snapshots, ref, delivery_id


def _complete_file_tool(result, prepared, *, defer_delivery: bool, hints: dict[str, str]):
    call, runtime, snapshots, ref, delivery_id = prepared
    result = _reject_pre_effect_failure(result, hints)
    result = replace(result, structured={**(result.structured or {}), "target": 0, "target_name": "local"})
    if ref is not None:
        return replace(result, context_delivery=None, snapshot_refs=(ref,))
    delivery = result.context_delivery
    if defer_delivery or delivery is None:
        return result
    direct_context_id = str(call.meta.get("direct_context_id") or "").strip()
    runtime.commit_tool_delivery(
        turn_id=direct_context_id, context_delivery=dict(delivery), result_id=f"direct:{uuid4().hex}",
    )
    return result



def _abort_file_tool(prepared, context: LogicalExecutionContext):
    _, _, snapshots, ref, delivery_id = prepared
    if ref is not None:
        snapshots.finish_delivery(lifetime=context.execution_lifetime_id, call_id=delivery_id)


def _file_tool_result_body(tool: FileTool, call: IntrospectionCall, *, defer_delivery: bool,
                           context: LogicalExecutionContext, hints: dict[str, str]) -> IntrospectionResult:
    prepared = _prepare_file_tool(tool, call, context)
    try:
        return _complete_file_tool(_tool_capability_result(tool, prepared[0].args), prepared,
            defer_delivery=defer_delivery, hints=hints)
    except BaseException:
        _abort_file_tool(prepared, context)
        raise


async def _file_tool_result_async(tool, call: IntrospectionCall, *, defer_delivery: bool,
                                  context: LogicalExecutionContext, hints: dict[str, str]) -> IntrospectionResult:
    prepared = _prepare_file_tool(tool, call, context)
    try:
        options = {"source_window": call.meta.get("source_window")} if isinstance(tool, _FacetReadTool) else {}
        result = await tool.ainvoke(dict(prepared[0].args), **options)
        return _complete_file_tool(result, prepared, defer_delivery=defer_delivery, hints=hints)
    except BaseException:
        _abort_file_tool(prepared, context)
        raise


def _session_file_tools(owner: object, call: IntrospectionCall):
    _ = owner
    turn_id = str(
        call.meta.get("turn_id")
        or call.meta.get("direct_context_id")
        or ""
    ).strip()
    runtime = cast(ExecutionRuntimePort | None, call.meta.get("execution_runtime"))
    if not turn_id:
        raise ToolRejectedError(
            "file tools require an explicit logical turn",
            error_code="missing_execution_lifetime",
        )
    if runtime is None:
        raise ToolRejectedError(
            "file tools require the ExecutionRuntime logical-state owner",
            error_code="missing_execution_runtime",
        )
    context = runtime.logical_context_for_turn(turn_id)
    backend = runtime.logical_state
    return (
        SessionFileStateCache(backend=backend, context=context,
            visible_result_ids=(runtime.execution_sessions.projected_visible_results(turn_id)
                if call.meta.get("turn_id") else None)),
        SessionFileVisibilityCache(backend=backend, context=context,
            visible_result_ids=(runtime.execution_sessions.visible_results(turn_id)
                if call.meta.get("turn_id") else None)),
        context,
        bool(str(call.meta.get("turn_id") or "").strip()),
    )


class _FacetReadTool(FileReadTool):
    async def ainvoke(self, args, **kwargs) -> CapabilityResult:
        self._check_native_visibility()
        if not isinstance(self.cache, SessionFileStateCache) or not isinstance(self.cache.backend, FacetLogicalState):
            raise RuntimeError("file read requires a mounted facet authority")
        prepared = _prepare_read(args)
        if isinstance(prepared, CapabilityResult):
            return prepared
        path, offset, limit = prepared
        window = kwargs.get("source_window")
        following = []
        if window is not None:
            for hint in window[2]:
                try:
                    candidate = _prepare_read(hint)
                except (ValueError, OSError, RuntimeError):
                    # A later invalid path cannot reject the current invocation.
                    break
                if isinstance(candidate, CapabilityResult):
                    break
                other, start, count = candidate
                following.append((other, start, _requested_blocks(hint, start, count), _used_explicit_ranges(hint)))
        return await self.cache.backend.read_view(
            window=window[:2] if window is not None else None, following=following,
            path=path, session=self.cache.context.execution_lifetime_id, offset=offset,
            blocks=_requested_blocks(args, offset, limit), multi=_used_explicit_ranges(args),
            defer=bool(self.defer_delivery), cache_visible=self.cache.visible_result_ids,
            display_visible=cast(SessionFileVisibilityCache, self.visibility_cache).visible_result_ids)


class _FacetWriteTool(FileWriteTool):
    async def ainvoke(self, args, **kwargs) -> CapabilityResult:
        prepared = prepare_write_input(args, resolve_file_path)
        if isinstance(prepared, CapabilityResult):
            return prepared
        path, content = prepared
        if not isinstance(self.cache, SessionFileStateCache) or not isinstance(self.cache.backend, FacetLogicalState):
            raise RuntimeError("file write requires a mounted facet authority")

        def render(result: Mutation) -> CapabilityResult:
            return present_write(path, result.plan.content, old_content="", created=result.created,
                                 parent_result_ids=result.parents, plan=result.plan)

        return await self.cache.backend.change(path, session=self.cache.context.execution_lifetime_id,
                                               visible=self.cache.visible_result_ids, content=content, present=render)


class _FacetEditTool(FileEditTool):
    async def ainvoke(self, args, **kwargs) -> CapabilityResult:
        prepared = prepare_edit_input(args)
        if isinstance(prepared, CapabilityResult):
            return prepared
        file_path, edits, failures = prepared
        try:
            path = resolve_file_path(file_path)
        except (OSError, ValueError) as exc:
            return edit_error_result(RuntimeStatus.ERROR, str(exc), error_code="READ_FAILED", file_path=file_path)
        if not isinstance(self.cache, SessionFileStateCache) or not isinstance(self.cache.backend, FacetLogicalState):
            raise RuntimeError("file edit requires a mounted facet authority")

        def render(result: Mutation) -> CapabilityResult:
            plan = result.plan
            failures.update(plan.errors(result.covered))
            if not plan.match_count:
                return edit_batch_error(file_path, failures)
            state = FileState(content="", mtime_ns=0, covered_ranges=result.covered, authority_result_ids=result.parents)
            return present_edit(file_path, path, edits, failures, state, "", plan.content, list(plan.applied), plan)

        return await self.cache.backend.change(path, session=self.cache.context.execution_lifetime_id,
                                               visible=self.cache.visible_result_ids, edits=edits, present=render)


class FileCapabilityMixin:
    async def _file_async(self, action, call):
        target = call.args.get("target", 0)
        if type(target) is int and target == 0:
            state, visibility, context, defer_delivery = _session_file_tools(self, call)
            if not isinstance(state.backend, (NativeLogicalState, FacetLogicalState)):
                return {"read": self.file_read, "edit": self.file_edit, "write": self.file_write}[action](call)
            if action == "read":
                reader = _FacetReadTool if isinstance(state.backend, FacetLogicalState) else FileReadTool
                tool = reader(cache=state, visibility_cache=visibility,
                    visibility_scope=context.execution_lifetime_id, defer_delivery=defer_delivery)
                hints = _READ_RECOVERY_HINTS
            elif action == "edit":
                editor = _FacetEditTool if isinstance(state.backend, FacetLogicalState) else FileEditTool
                tool = editor(cache=state)
                hints = _EDIT_RECOVERY_HINTS
            else:
                writer = _FacetWriteTool if isinstance(state.backend, FacetLogicalState) else FileWriteTool
                tool = writer(cache=state)
                hints = _WRITE_RECOVERY_HINTS
            return await _file_tool_result_async(tool, call, defer_delivery=defer_delivery, context=context, hints=hints)
        runtime = call.meta.get("execution_runtime")
        if runtime is None:
            raise ToolRejectedError("Remote file access requires the remote execution plugin.",
                                    error_code="unsupported_target")
        return await runtime.execute_remote_file_async(action, call)

    async def file_read_async(self, call: IntrospectionCall) -> IntrospectionResult:
        return await self._file_async("read", call)

    async def file_edit_async(self, call: IntrospectionCall) -> IntrospectionResult:
        return await self._file_async("edit", call)

    async def file_write_async(self, call: IntrospectionCall) -> IntrospectionResult:
        return await self._file_async("write", call)

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="module",
        family="file",
        action_name="read",
        async_handler_name="file_read_async",
        guidance=FILE_READ_GUIDANCE,
        aliases=("read_file",),
        InputModel=ExecutionFileCapabilitiesFileCapabilityMixinReadInput,
        OutputModel=ExecutionFileCapabilitiesFileCapabilityMixinReadOutput,
        execution=DIRECT_LOCAL_READ,
        metadata={"canonical_path": "op_file_read"},
    )
    def file_read(self, call: IntrospectionCall) -> IntrospectionResult:
        state, visibility, context, defer_delivery = _session_file_tools(self, call)
        return _file_tool_result(
            FileReadTool(
                cache=state,
                visibility_cache=visibility,
                visibility_scope=context.execution_lifetime_id,
                defer_delivery=defer_delivery,
            ),
            call,
            defer_delivery=defer_delivery,
            context=context,
            hints=_READ_RECOVERY_HINTS,
        )

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="module",
        family="file",
        action_name="edit",
        async_handler_name="file_edit_async",
        guidance=FILE_EDIT_GUIDANCE,
        aliases=("edit_file",),
        InputModel=ExecutionFileCapabilitiesFileCapabilityMixinEditInput,
        OutputModel=ExecutionFileCapabilitiesFileCapabilityMixinEditOutput,
        execution=DIRECT_UNSAFE_LOCAL_WRITE,
        metadata={"canonical_path": "op_file_edit"},
    )
    def file_edit(self, call: IntrospectionCall) -> IntrospectionResult:
        state, _, context, defer_delivery = _session_file_tools(self, call)
        return _file_tool_result(
            FileEditTool(cache=state),
            call,
            defer_delivery=defer_delivery,
            context=context,
            hints=_EDIT_RECOVERY_HINTS,
        )

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="module",
        family="file",
        action_name="write",
        async_handler_name="file_write_async",
        guidance=FILE_WRITE_GUIDANCE,
        aliases=("write_file",),
        InputModel=ExecutionFileCapabilitiesFileCapabilityMixinWriteInput,
        OutputModel=ExecutionFileCapabilitiesFileCapabilityMixinWriteOutput,
        execution=DIRECT_LOCAL_WRITE,
        metadata={"canonical_path": "op_file_write"},
    )
    def file_write(self, call: IntrospectionCall) -> IntrospectionResult:
        state, _, context, defer_delivery = _session_file_tools(self, call)
        return _file_tool_result(
            FileWriteTool(cache=state),
            call,
            defer_delivery=defer_delivery,
            context=context,
            hints=_WRITE_RECOVERY_HINTS,
        )

    def path_delete(self, call: IntrospectionCall) -> IntrospectionResult:
        runtime = cast(ExecutionRuntimePort | None, call.meta.get("execution_runtime"))
        snapshots = runtime.result_snapshots if runtime is not None else None
        path = str(call.args.get("file_path") or "")
        if snapshots is not None and path and snapshots.manages_path(path, include_parents=True, follow_final_symlink=False):
            raise ToolRejectedError("Output snapshots are retired with their context references.", error_code="immutable_result_snapshot",
                recovery_hint="Let snapshot retention retire these files; verify the intended source path if the task requires deleting a source.")
        return _reject_pre_effect_failure(_tool_capability_result(PathDeleteTool(), call.args), _DELETE_RECOVERY_HINTS)

    def file_state(self, call: IntrospectionCall) -> IntrospectionResult:
        state, _, _, _ = _session_file_tools(self, call)
        return _file_operation(call, lambda: _tool_capability_result(FileStateTool(cache=state), call.args))
