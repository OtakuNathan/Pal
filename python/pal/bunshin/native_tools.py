"""Native tool facet provider for a Bunshin role's own authoring and submission protocol.

The role resident is the ordinary common resident on a private root; no Bunshin
RPC lives in the C++ kernel. This provider mounts the workflow capabilities
the Manager's pack granted to the role—checklist updates, review findings,
contract/review/candidate/verification submission, and workspace artifact
writes—directly on the resident's tool surface. Every submission goes over the
Manager's assignment-scoped role gateway socket mounted into the sandbox, so
the Manager's own validation, compilation and durable receipt remain the sole
authority.
"""
from __future__ import annotations

from collections.abc import Awaitable, Callable, Mapping
import inspect
import json
import os
from pathlib import Path
from types import SimpleNamespace
from typing import Any, cast

from pydantic import ValidationError

from pal.bunshin.candidate_builder import candidate_builder_tool_result, is_candidate_builder_capability
from pal.bunshin.contract_submission import CONTRACT_SUBMIT_CAPABILITY, contract_submit_tool_result
from pal.bunshin.ipc import ROLE_GATEWAY_TOKEN_ENV
from pal.bunshin.review_findings import is_review_finding_capability, review_finding_tool_result
from pal.bunshin.review_submission import REVIEW_SUBMIT_CAPABILITY, review_submit_tool_result
from pal.bunshin.scoped_execution import _WORKFLOW_EFFECTS, _WORKSPACE_TOOL_SPECS, _scoped_workspace_tool_spec
from pal.bunshin.swe_verification import is_swe_verification_capability, swe_verification_tool_result
from pal.bunshin.work_items import UPDATE_CHECKLIST_CAPABILITY, update_checklist_tool_result
from pal.bunshin.workspace_tools import _workspace_tool_result
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import (
    FacetApprovalPolicy,
    FacetReceipt,
    FacetToolDescriptor,
    FacetToolHandler,
    FacetToolOutcome,
    FacetToolSession,
)
from pal.plugins_builtin.native_tool_support import mount_native_tool_provider
from pal.shared import BunshinInvocationPack, ToolExecutionResult
from pal.execution.tool_facade import render_invalid_arguments
from pal.shared.tool_outcomes import EffectOutcome, RetryDirective
from pal.shared.tool_protocol import new_tool_call


ROLE_PACK_FILENAME = "role_pack.json"
PROVIDER_ID = "bunshin.role"


def write_role_pack(role_root: Path, pack: BunshinInvocationPack, *, manager_runtime_root: Path) -> Path:
    """Write the attempt's bound pack and Manager root into the role's private root."""
    path = Path(role_root) / ROLE_PACK_FILENAME
    payload = {
        "manager_runtime_root": str(Path(manager_runtime_root).expanduser().resolve()),
        "pack": pack.to_dict(),
    }
    path.write_text(json.dumps(payload, ensure_ascii=False, sort_keys=True), encoding="utf-8")
    return path


def _read_role_pack(role_root: Path) -> tuple[BunshinInvocationPack, Path]:
    path = Path(role_root) / ROLE_PACK_FILENAME
    if not path.is_file():
        raise ValueError(f"bunshin.native_tools: missing {ROLE_PACK_FILENAME} under {role_root}")
    raw = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(raw, dict) or not isinstance(raw.get("pack"), dict):
        raise ValueError(f"bunshin.native_tools: invalid {ROLE_PACK_FILENAME} under {role_root}")
    manager_root = str(raw.get("manager_runtime_root") or "").strip()
    if not manager_root:
        raise ValueError(f"bunshin.native_tools: missing manager_runtime_root in {path}")
    return BunshinInvocationPack.from_dict(raw["pack"]), Path(manager_root)


def _role_workspace(pack: BunshinInvocationPack, manager_runtime_root: Path) -> dict[str, Any]:
    workspace = dict(pack.workspace or {})
    binding = dict((pack.metadata or {}).get("bunshin") or {})
    binding.update(dict(workspace.get("bunshin") or {}))
    workspace.update(
        runtime_root=str(manager_runtime_root),
        invocation_id=pack.invocation_id,
        bunshin=binding,
    )
    return workspace


def _format_guidance(guidance: Mapping[str, Any]) -> str:
    parts: list[str] = []
    for label, key in (
        ("Purpose", "purpose"),
        ("Use when", "use_when"),
        ("Do not use when", "do_not_use_when"),
    ):
        text = str(guidance.get(key) or "").strip()
        if text:
            parts.append(f"{label}: {text}")
    return "\n".join(parts)


def _outcome_from_result(result: ToolExecutionResult) -> FacetToolOutcome:
    content = str(result.llm_text or result.text or "").strip()
    structured = dict(result.structured) if isinstance(result.structured, Mapping) else None
    if not content and structured is not None:
        content = json.dumps(structured, ensure_ascii=False, sort_keys=True)
    status = "ok" if result.ok else (result.status or "error")
    invocation = result.invocation_result
    receipt = None
    metadata: dict[str, Any] = {}
    if invocation is not None:
        content = invocation.llm_text
        receipt = FacetReceipt(invocation.kind, invocation.effect, None if invocation.kind == "complete" else invocation.retry)
        if invocation.recovery_hint:
            metadata["recovery"] = invocation.recovery_hint
        if invocation.kind != "complete":
            metadata["code"] = invocation.error_code
            if invocation.public_error:
                metadata["error"] = invocation.public_error
            if invocation.public_returncode is not None:
                metadata["returncode"] = invocation.public_returncode
    return FacetToolOutcome(
        ok=bool(result.ok),
        content=content or ("ok" if result.ok else "role tool failed"),
        structured=structured,
        status=status,
        receipt=receipt,
        affordances=tuple(invocation.affordances) if invocation is not None else (),
        model_metadata=metadata,
        provider_id=PROVIDER_ID,
    )


def _dispatch_role_tool(
    name: str,
    args: dict[str, Any],
    call_id: str,
    workspace: dict[str, Any],
    produced_artifacts: list[dict[str, Any]],
) -> FacetToolOutcome | Awaitable[FacetToolOutcome]:
    tool_call = new_tool_call(name=name, args=args, call_id=call_id or None)
    result: Any
    if name == UPDATE_CHECKLIST_CAPABILITY:
        result = update_checklist_tool_result(tool_call, workspace)
    elif name == CONTRACT_SUBMIT_CAPABILITY:
        result = contract_submit_tool_result(tool_call, workspace)
    elif name == REVIEW_SUBMIT_CAPABILITY:
        result = review_submit_tool_result(tool_call, workspace)
    elif is_review_finding_capability(name):
        review_finding = cast(Callable[[Any, dict[str, Any]], Any], review_finding_tool_result)
        result = review_finding(tool_call, workspace)
    elif is_candidate_builder_capability(name):
        result = candidate_builder_tool_result(tool_call, workspace, produced_artifacts)
    elif is_swe_verification_capability(name):
        result = swe_verification_tool_result(tool_call, workspace, produced_artifacts)
    elif name in {"op_bunshin_artifact_write", "op_bunshin_artifact_edit"}:
        result = _workspace_tool_result(tool_call, workspace)
    else:
        return FacetToolOutcome(
            ok=False,
            status="rejected",
            content=f"role workflow capability {name!r} is not supported on the native role facet yet",
            structured={"error_code": "unsupported_role_capability", "capability": name},
            receipt=FacetReceipt("rejected", EffectOutcome.NOT_STARTED, RetryDirective.DO_NOT_RETRY),
            model_metadata={"recovery": "Report the unsupported capability to the Manager. Do not retry this call."},
            provider_id=PROVIDER_ID,
        )
    if inspect.isawaitable(result):
        async def finish() -> FacetToolOutcome:
            return _role_outcome(name, await result)

        return finish()
    return _role_outcome(name, result)


def _role_outcome(name: str, result: Any) -> FacetToolOutcome:
    if not isinstance(result, ToolExecutionResult):
        return FacetToolOutcome(
            ok=False,
            status="error",
            content=f"role workflow capability {name!r} returned an unexpected result type",
            structured={"error_code": "unexpected_result_type", "capability": name},
            receipt=FacetReceipt("failed", EffectOutcome.UNKNOWN, RetryDirective.RECONCILE_FIRST),
            model_metadata={"recovery": "Ask the Manager to verify the operation state before resubmitting."},
            provider_id=PROVIDER_ID,
        )
    return _outcome_from_result(result)


PAL_TOOL_FACET_API = 3


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    """Mount the role's allowed Bunshin workflow capabilities for one role root."""
    _ = set_approval_policy
    pack, manager_runtime_root = _read_role_pack(runtime_root)
    workspace = _role_workspace(pack, manager_runtime_root)
    produced_artifacts: list[dict[str, Any]] = []
    allowed = tuple(dict.fromkeys(str(name) for name in pack.allowed_capabilities if str(name) in _WORKSPACE_TOOL_SPECS))
    search_records: dict[str, Mapping[str, Any]] = {}

    for canonical in allowed:
        spec = _scoped_workspace_tool_spec(canonical, _WORKSPACE_TOOL_SPECS[canonical], workspace=workspace)
        alias = str(spec.get("alias") or "").strip()
        input_model = spec["InputModel"]
        guidance = dict(spec.get("guidance") or {})
        purpose = str(guidance.get("purpose") or f"Bunshin role workflow tool {alias}.").strip()
        description = _format_guidance(guidance) or purpose
        search_objects = tuple(str(item) for item in (guidance.get("search_objects") or ()) if str(item).strip())
        search_terms = tuple(str(item) for item in (guidance.get("search_terms") or search_objects) if str(item).strip())
        descriptor = FacetToolDescriptor(
            is_parallel_safe=False, alias=alias,
            canonical=canonical,
            description=description,
            input_schema=input_model.model_json_schema(mode="validation", union_format="primitive_type_array"),
            mode="direct",
            domain="workflow",
            namespace="operation", family="workflow", module_id="workflow_scoped",
            summary=purpose,
            provider_id=PROVIDER_ID,
        )
        effect = _WORKFLOW_EFFECTS[canonical].value
        mutating = effect in {"local_write", "external_write", "control"}
        search_records[alias] = {
            "domain": "workflow",
            "use_when": guidance.get("use_when") or purpose,
            "do_not_use_when": guidance.get("do_not_use_when") or "Only within this role's assigned task.",
            "execution": {"effect_kind": effect, "retry_policy": spec.get("retry_policy")
                          or ("reconcile_first" if mutating else "automatic")},
            "examples": spec.get("examples") or (),
            "purpose": purpose,
            "search_objects": search_objects,
            "search_terms": search_terms,
        }

        def make_handler(cap_name: str, model_cls: Any, contract: FacetToolDescriptor) -> FacetToolHandler:
            def handler(args: dict[str, Any], context: dict[str, Any]) -> FacetToolOutcome | Awaitable[FacetToolOutcome]:
                try:
                    validated = model_cls.model_validate(dict(args or {}))
                except ValidationError as exc:
                    return FacetToolOutcome(
                        ok=False,
                        status="rejected",
                        content=render_invalid_arguments(contract.alias, exc, contract.input_schema),
                        receipt=FacetReceipt("rejected", EffectOutcome.NOT_STARTED, RetryDirective.CORRECT_INPUT),
                        model_metadata={"recovery": "Correct the listed fields and resubmit the request."},
                        structured={"error_code": "invalid_arguments", "capability": cap_name},
                        provider_id=PROVIDER_ID,
                    )
                normalized = validated.model_dump(mode="python", exclude_none=True)
                return _dispatch_role_tool(
                    cap_name,
                    normalized,
                    str(context.get("call_id") or ""),
                    workspace,
                    produced_artifacts,
                )

            return handler

        register(descriptor, make_handler(canonical, input_model, descriptor))

    sessions: list[FacetToolSession] = []

    def close() -> None:
        for session in reversed(sessions):
            if session.close is not None:
                session.close()

    allowed_caps = {str(name) for name in pack.allowed_capabilities}
    if (
        allowed_caps & {"op_browser_read", "op_web_search"}
        and os.environ.get("PAL_BUNSHIN_WEB_BROKER") == "1"
        and str(os.environ.get(ROLE_GATEWAY_TOKEN_ENV) or "").strip()
    ):
        from pal.bunshin.paths import role_run_id
        from pal.bunshin.web_broker import BunshinBrokerWebClient

        broker = BunshinBrokerWebClient(manager_runtime_root, role_run_id(pack.invocation_id))
        try:
            if "op_browser_read" in allowed_caps:
                from pal.web_fetch.capabilities import WebFetchIntrospectionProvider

                session = mount_native_tool_provider(
                    register,
                    WebFetchIntrospectionProvider(service=cast(Any, SimpleNamespace()), read_delegate=broker.read),
                    module_id="web_fetch",
                    lifecycle_scope=MODULE_TIER_DETACHABLE,
                    detachable=True,
                    actions=("read_browser_page",),
                )
                sessions.append(session)
                search_records.update(session.search_records)
            if "op_web_search" in allowed_caps:
                from pal.web_search.capabilities import WebSearchIntrospectionProvider

                session = mount_native_tool_provider(
                    register,
                    WebSearchIntrospectionProvider(service=cast(Any, SimpleNamespace(list_providers=lambda: [])), query_delegate=broker.search),
                    module_id="web_search",
                    lifecycle_scope=MODULE_TIER_DETACHABLE,
                    detachable=True,
                    actions=("search_web",),
                )
                sessions.append(session)
                search_records.update(session.search_records)
        except BaseException:
            close()
            raise

    return FacetToolSession(close=close if sessions else None, search_records=search_records)
