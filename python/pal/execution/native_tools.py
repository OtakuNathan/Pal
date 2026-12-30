"""Native tool facet provider for execution's local file and shell tools.

Mounts ``read_file``, ``edit_file``, ``write_file``, and ``run_shell`` on the
native Portal tool facet without constructing ``MainContext`` or
``ExecutionRuntime``. One Portal file authority is owned per opened
runtime root, bound to the facet session's active turn scope, and file read or
mutation authority is granted only when the C++ kernel commits the result into
the conversation via the delivery handle.

When the opened root belongs to a Bunshin native role (carries ``role_pack.json``),
only the execution capabilities granted by the pack's ``allowed_capabilities``
are published, and file edits/writes honor the pack's workspace write scopes
and mounted file editor.
"""
from __future__ import annotations

from collections.abc import Callable, Mapping
from contextlib import nullcontext
from dataclasses import dataclass, field, replace
import json
from pathlib import Path
from typing import Any, Protocol, TypeVar, cast
from uuid import uuid4

from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION
from pal.execution.inspection_contract import execution_inspection
from pal.execution.contracts import CapabilityResult
from pal.execution.file_capabilities import FileCapabilityMixin
from pal.execution.facet_logical import FacetLogicalState
from pal.execution.facet_process import ProcessFactory, installed_process, run_local
from pal.execution.native_tool_facet import (
    FacetApprovalPolicy,
    FacetDeliveryHandle,
    FacetToolDescriptor,
    FacetToolHandler,
    FacetToolSession,
    turn_scope,
)
from pal.execution.session_state import (
    DEFAULT_RESULT_RETENTION_USER_TURNS,
    LogicalExecutionContext,
)
from pal.execution.shell_exec import ShellExecCapabilityMixin
from pal.execution.tool_facade import ToolRejectedError
from pal.plugins_builtin.native_tool_support import mount_native_tool_provider
from pal.shared import (
    INTROSPECTION_NAMESPACE,
    OPERATION_NAMESPACE,
    CapabilityActionBlueprint,
    IntrospectionCall,
    IntrospectionResult,
    capability_node,
)


NATIVE_EXECUTION_ALIASES = ("inspect_execution_state", "read_file", "edit_file", "write_file", "run_shell")
_ALIAS_BY_CANONICAL: dict[str, str] = {
    "op_file_read": "read_file",
    "op_file_edit": "edit_file",
    "op_file_write": "write_file",
    "op_exec_shell": "run_shell",
}
_ROLE_PACK_FILENAME = "role_pack.json"


class _FacetExecutionSessions:
    """All committed deliveries in this facet session's logical state are visible."""

    @staticmethod
    def projected_visible_results(turn_id: str) -> frozenset[str] | None:
        _ = turn_id
        return None

    @staticmethod
    def visible_results(turn_id: str) -> frozenset[str] | None:
        _ = turn_id
        return None


@dataclass
class _FacetExecutionRuntime:
    """Minimal ExecutionRuntimePort for file and shell tools on one facet session."""

    runtime_root: Path
    logical_state: FacetLogicalState = field(default_factory=FacetLogicalState)
    result_snapshots: Any = None
    execution_sessions: _FacetExecutionSessions = field(default_factory=_FacetExecutionSessions)
    scope: str = ""

    def logical_context_for_turn(self, turn_id: str) -> LogicalExecutionContext:
        resolved_scope = turn_scope(str(self.runtime_root), turn_id)
        if resolved_scope is None:
            raise ToolRejectedError(
                "file tools require an active turn on this session",
                error_code="missing_execution_lifetime",
            )
        self.scope = resolved_scope
        return self.logical_state.begin_turn(
            turn_id=turn_id,
            execution_lifetime_id=resolved_scope,
            input_id=turn_id,
            retention_user_turns=DEFAULT_RESULT_RETENTION_USER_TURNS,
        )

    def commit_tool_delivery(
        self,
        *,
        turn_id: str,
        context_delivery: Mapping[str, Any],
        result_id: str,
    ) -> None:
        resolved_scope = turn_scope(str(self.runtime_root), turn_id) or self.scope
        if not resolved_scope:
            return
        self.logical_state.record_delivery(
            execution_lifetime_id=resolved_scope,
            delivery={**dict(context_delivery), "result_id": result_id},
        )


def _load_role_pack_constraints(runtime_root: Path) -> tuple[tuple[str, ...] | None, dict[str, Any] | None]:
    """Read optional role_pack.json from a Bunshin role root without importing pal.bunshin."""
    path = Path(runtime_root) / _ROLE_PACK_FILENAME
    if not path.is_file():
        return None, None
    raw = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(raw, dict) or not isinstance(raw.get("pack"), dict):
        raise ValueError(f"execution.native_tools: invalid {_ROLE_PACK_FILENAME} under {runtime_root}")
    pack = raw["pack"]
    allowed = tuple(
        _ALIAS_BY_CANONICAL[name]
        for name in dict.fromkeys(str(item) for item in list(pack.get("allowed_capabilities") or ()))
        if name in _ALIAS_BY_CANONICAL
    )
    workspace = dict(pack.get("workspace") or {}) if isinstance(pack.get("workspace"), dict) else {}
    if (pack.get("metadata") or {}).get("skill_review"):
        workspace["skill_review"] = True
    return allowed, workspace


def _workspace_write_guard(workspace: Mapping[str, Any] | None, file_path: str) -> Any:
    """Enforce Bunshin workspace write scopes and mounted-editor commits when bound to a role workspace."""
    if not workspace or not file_path:
        return nullcontext()
    repo_raw = str(
        workspace.get("repo_path")
        or workspace.get("workspace_path")
        or workspace.get("task_repo_path")
        or workspace.get("target_repo_path")
        or ""
    ).strip()
    if not repo_raw:
        return nullcontext()
    repo_root = Path(repo_raw).expanduser().resolve()
    candidate = Path(file_path).expanduser()
    target = candidate.resolve() if candidate.is_absolute() else (repo_root / candidate).resolve()
    if workspace.get("verification_scratch_only"):
        from pal.bunshin.verification_report import VERIFICATION_REPORT_FILENAME

        scratch = workspace.get("review_scratch_dir")
        bound = workspace.get("verification_report_path")
        if scratch and bound and candidate == Path(bound) == Path(scratch) / VERIFICATION_REPORT_FILENAME:
            if target != candidate or not target.is_file():
                raise ToolRejectedError(
                    f"Verification report path changed or missing: {file_path}",
                    error_code="report_path_changed",
                    details={"file_path": str(target), "reason": "report_path_changed"},
                )
            return nullcontext()
    if not target.is_relative_to(repo_root):
        raise ToolRejectedError(
            f"Path {file_path!r} is outside the role's workspace.",
            error_code="path_outside_workspace",
            details={"file_path": str(target), "reason": "path_outside_workspace"},
        )
    from pal.bunshin.permissions import coder_file_commit, workspace_write_denial

    policy_mode = str(dict(workspace.get("workspace_policy") or {}).get("mode") or "").strip().lower()
    relative = target.relative_to(repo_root).as_posix()
    if policy_mode == "read_only_repo":
        raise ToolRejectedError(
            f"Path {relative!r} is in a read-only role workspace.",
            error_code="read_only_repo",
            details={"file_path": str(target), "relative_path": relative, "reason": "read_only_repo"},
        )
    denial = workspace_write_denial(workspace, relative)
    if denial is not None:
        raise ToolRejectedError(
            f"Path {relative!r} is outside the role's allowed write scope ({denial}).",
            error_code=denial,
            details={"file_path": str(target), "relative_path": relative, "reason": denial},
        )
    return coder_file_commit(workspace, target)


_F = TypeVar("_F", bound=Callable[..., Any])


class _DeclaredAction(Protocol):
    __capability_action_blueprints__: list[CapabilityActionBlueprint]


def _inherit_action(source: Callable[..., Any]) -> Callable[[_F], _F]:
    """Copy @capability_action blueprints onto a thin override without changing its type."""
    def decorate(fn: _F) -> _F:
        declared = cast(_DeclaredAction, source).__capability_action_blueprints__
        if not declared:
            raise ValueError("native override requires a declared capability action")
        cast(_DeclaredAction, fn).__capability_action_blueprints__ = list(declared)
        return fn

    return decorate


@capability_node(
    namespace=OPERATION_NAMESPACE,
    scope="module",
    kind="module",
    source="builtin:execution",
    target_kind="module",
)
@capability_node(
    namespace=INTROSPECTION_NAMESPACE,
    scope="module",
    kind="module",
    source="builtin:execution",
    target_kind="module",
)
@dataclass
class _NativeExecutionProvider(FileCapabilityMixin, ShellExecCapabilityMixin):
    runtime: _FacetExecutionRuntime
    process: ProcessFactory | None = None
    workspace: dict[str, Any] | None = None

    def _with_runtime(self, call: IntrospectionCall) -> IntrospectionCall:
        return replace(call, meta={**dict(call.meta), "execution_runtime": self.runtime})

    @execution_inspection
    def show(self, call: IntrospectionCall) -> IntrospectionResult:
        # Only the native owner sees the final merged, frozen registry.
        raise ToolRejectedError("Execution inspection requires the native registry owner.",
                                error_code="missing_registry_owner")

    def _require_local_file(self, call: IntrospectionCall) -> None:
        if (self.workspace or {}).get("skill_review"):
            paths = {"SKILL.md"}
            if call.name in ("read_file", "op_file_read"):
                paths.add("/pal/references/task/task.yaml")
            if call.args.get("file_path") not in paths:
                raise ToolRejectedError("Review is limited to SKILL.md and the read-only task ledger.",
                                        error_code="outside_review_scope")
        target = call.args.get("target", 0)
        if type(target) is not int or target != 0:
            raise ToolRejectedError("Remote file access requires the remote execution plugin.",
                                    error_code="unsupported_target")

    @_inherit_action(FileCapabilityMixin.file_read)
    def file_read(self, call: IntrospectionCall) -> IntrospectionResult:
        raise ToolRejectedError("Mounted execution requires asynchronous dispatch.", error_code="async_dispatch_required")

    async def file_read_async(self, call: IntrospectionCall) -> IntrospectionResult:
        self._require_local_file(call)
        return await super().file_read_async(self._with_runtime(call))

    @_inherit_action(FileCapabilityMixin.file_edit)
    def file_edit(self, call: IntrospectionCall) -> IntrospectionResult:
        raise ToolRejectedError("Mounted execution requires asynchronous dispatch.", error_code="async_dispatch_required")

    async def file_edit_async(self, call: IntrospectionCall) -> IntrospectionResult:
        self._require_local_file(call)
        with _workspace_write_guard(self.workspace, str(call.args.get("file_path") or "")):
            return await super().file_edit_async(self._with_runtime(call))

    @_inherit_action(FileCapabilityMixin.file_write)
    def file_write(self, call: IntrospectionCall) -> IntrospectionResult:
        raise ToolRejectedError("Mounted execution requires asynchronous dispatch.", error_code="async_dispatch_required")

    async def file_write_async(self, call: IntrospectionCall) -> IntrospectionResult:
        self._require_local_file(call)
        with _workspace_write_guard(self.workspace, str(call.args.get("file_path") or "")):
            return await super().file_write_async(self._with_runtime(call))

    @_inherit_action(ShellExecCapabilityMixin.shell)
    def shell(self, call: IntrospectionCall) -> IntrospectionResult:
        raise ToolRejectedError("Mounted execution requires asynchronous dispatch.", error_code="async_dispatch_required")

    async def shell_async(self, call: IntrospectionCall) -> IntrospectionResult:
        if self.process is None:
            raise ToolRejectedError("Local process capability unavailable.", error_code="missing_process_owner")
        return await run_local(self.process, dict(call.args))


def _file_delivery_custody(runtime: _FacetExecutionRuntime, *, invalidate_on_abort: bool) -> Callable[[CapabilityResult], FacetDeliveryHandle | None]:
    def custody(result: CapabilityResult) -> FacetDeliveryHandle | None:
        delivery = result.context_delivery
        if not isinstance(delivery, Mapping) or not runtime.scope:
            return None
        scope = runtime.scope
        payload = dict(delivery)
        file_key = str(payload.get("file_key") or "")

        def commit() -> bool:
            runtime.logical_state.record_delivery(
                execution_lifetime_id=scope,
                delivery={**payload, "result_id": f"facet:{uuid4().hex}"},
            )
            return True

        def abort() -> None:
            # Never commit unseen delivery authority. For a write that already touched disk,
            # invalidate any optimistic mutation snapshot so later edits must reconcile/re-read.
            if invalidate_on_abort and file_key:
                runtime.logical_state.invalidate_file(execution_lifetime_id=scope, file_key=file_key)

        return FacetDeliveryHandle(commit=commit, abort=abort)

    return custody


def _shell_custody(_result: CapabilityResult) -> FacetDeliveryHandle:
    # A shell command's OS side effects cannot be rolled back; its custody is reconcile_first.
    return FacetDeliveryHandle(commit=lambda: True, abort=lambda: None)


PAL_TOOL_FACET_API = 3


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    """Mount execution's local file and shell tools for one runtime root."""
    _ = set_approval_policy
    allowed, workspace = _load_role_pack_constraints(runtime_root)
    actions = NATIVE_EXECUTION_ALIASES if allowed is None else allowed
    return _mount_execution(register, runtime_root, actions, workspace)


def bind_local_file_tools(register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
                          runtime_root: Path) -> FacetToolSession:
    """Bind one file authority behind a host provider's existing aliases."""
    allowed, workspace = _load_role_pack_constraints(runtime_root)
    actions = tuple(alias for alias in ("read_file", "edit_file", "write_file")
                    if allowed is None or alias in allowed)
    return _mount_execution(register, runtime_root, actions, workspace)


def _mount_execution(register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
                     runtime_root: Path, actions: tuple[str, ...], workspace: dict[str, Any] | None) -> FacetToolSession:
    if not actions:
        return FacetToolSession(close=None)
    runtime = _FacetExecutionRuntime(runtime_root=Path(runtime_root))
    provider = _NativeExecutionProvider(runtime=runtime, workspace=workspace,
                                        process=installed_process() if "run_shell" in actions else None)
    all_custody: dict[str, Callable[[CapabilityResult], FacetDeliveryHandle | None]] = {
        "read_file": _file_delivery_custody(runtime, invalidate_on_abort=False),
        "edit_file": _file_delivery_custody(runtime, invalidate_on_abort=True),
        "write_file": _file_delivery_custody(runtime, invalidate_on_abort=True),
        "run_shell": _shell_custody,
    }
    selected_custody = {alias: all_custody[alias] for alias in actions if alias in all_custody}

    def publish(descriptor: FacetToolDescriptor, handler: FacetToolHandler) -> None:
        if descriptor.alias == "inspect_execution_state":
            descriptor = replace(descriptor, inspect_registry=True)
        register(descriptor, handler)

    session = mount_native_tool_provider(
        publish,
        provider,
        module_id="execution",
        lifecycle_scope=MODULE_TIER_CORE_FOUNDATION,
        detachable=False,
        actions=actions,
        run_coroutines=True,
        custody=selected_custody,
    )

    def close() -> None:
        if session.close is not None:
            session.close()
        runtime.logical_state.close()

    return FacetToolSession(close=close, search_records=session.search_records)
