"""Public Manager queries. Role gateways have no access to this dispatch table."""
from __future__ import annotations

from collections.abc import Callable, Mapping
from dataclasses import dataclass
from typing import TYPE_CHECKING, Any

from pal.bunshin.contracts import WorkflowRequestRejected

if TYPE_CHECKING:
    from pal.bunshin.service import BunshinWorkflowService


WORKFLOW_QUERIES = frozenset({
    "search_task_ledger", "resolve_task_selector", "resolve_task_workflow_selector",
    "resolve_artifact_name", "external_product_workflow",
})


def apply_workflow_query(
    service: BunshinWorkflowService, method: str, data: dict[str, Any],
) -> dict[str, Any]:
    actor = data.get("actor")
    if not isinstance(actor, str) or not actor.strip():
        raise ValueError("missing workflow actor")
    try:
        if method == "search_task_ledger":
            payload = service.search_task_ledger(data)
        elif method == "resolve_task_selector":
            payload = {"task_id": service.resolve_task_selector(selector=data["selector"], actor=actor)}
        elif method == "resolve_task_workflow_selector":
            if type(data["include_terminal"]) is not bool or type(data["include_restarting"]) is not bool:
                raise ValueError("invalid workflow selection flags")
            task, workflow = service.resolve_task_workflow_selector(
                selector=data["selector"], actor=actor, include_terminal=data["include_terminal"],
                include_restarting=data["include_restarting"],
            )
            payload = {"task_id": task, "workflow_id": workflow}
        elif method == "resolve_artifact_name":
            payload = service.resolve_artifact_name(name=data["name"], actor=actor)
        elif method == "external_product_workflow":
            payload = {"workflow_id": service.external_product_workflow(
                target=data["target"], node_run_id=data["node_run_id"], actor=actor,
            )}
        else:
            raise ValueError("unknown public workflow query")
    except ValueError as exc:
        return {"status": "rejected", "error": str(exc),
                **({"public_reason": str(exc)} if isinstance(exc, WorkflowRequestRejected) else {})}
    return {"status": "resolved", "result": payload}


def _identity(value: object, *, optional: bool = False) -> str:
    if not isinstance(value, str) or "\0" in value or (not value.strip() and not (optional and value == "")):
        raise RuntimeError("invalid Manager identity")
    return value


@dataclass(frozen=True)
class ManagerWorkflowQueries:
    request: Callable[[str, dict[str, Any]], dict[str, Any]]

    def _query(self, method: str, params: dict[str, Any]) -> dict[str, Any]:
        reply = self.request(method, params)
        if reply.get("status") == "rejected" and isinstance(reply.get("error"), str):
            public_reason = reply.get("public_reason")
            hints = {
                "resolve_task_selector": "task could not be resolved; use search_bunshin_tasks to find its exact title",
                "resolve_task_workflow_selector": "task or workflow could not be resolved; check the Task title and current workflow state",
                "resolve_artifact_name": "artifact could not be resolved; use the exact submitted artifact name",
                "external_product_workflow": "target or node_run_id could not be resolved to an active workflow",
            }
            if method in hints:
                raise WorkflowRequestRejected(public_reason if isinstance(public_reason, str) and public_reason else hints[method])
            raise ValueError(reply["error"])
        if reply.get("status") != "resolved" or not isinstance(reply.get("result"), dict):
            raise RuntimeError("invalid Manager query receipt")
        return reply["result"]

    def search_task_ledger(self, request: Mapping[str, Any]) -> dict[str, Any]:
        result = self._query("search_task_ledger", dict(request))
        if result.get("status") != "ok" or not isinstance(result.get("tasks"), list):
            raise RuntimeError("invalid Manager task search")
        return result

    def resolve_task_selector(self, *, selector: str, actor: str) -> str:
        result = self._query("resolve_task_selector", dict(selector=selector, actor=actor))
        return _identity(result.get("task_id"))

    def resolve_task_workflow_selector(
        self, *, selector: str, actor: str, include_terminal: bool, include_restarting: bool = False,
    ) -> tuple[str, str]:
        result = self._query("resolve_task_workflow_selector", dict(
            selector=selector, actor=actor, include_terminal=include_terminal, include_restarting=include_restarting,
        ))
        return _identity(result.get("task_id")), _identity(result.get("workflow_id"), optional=True)

    def resolve_artifact_name(self, *, name: str, actor: str) -> dict[str, Any]:
        result = self._query("resolve_artifact_name", dict(name=name, actor=actor))
        digest = _identity(result.get("sha256"))
        if (len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest)
                or type(result.get("byte_size")) is not int or result["byte_size"] < 0
                or type(result.get("durable")) is not bool):
            raise RuntimeError("invalid Manager artifact reference")
        for field in ("artifact_type", "schema_version", "media_type"):
            _identity(result.get(field))
        return result

    def external_product_workflow(self, *, target: str, node_run_id: str, actor: str) -> str:
        result = self._query("external_product_workflow", dict(target=target, node_run_id=node_run_id, actor=actor))
        return _identity(result.get("workflow_id"))

    def task_status(self, task_id: str, *, workflow_id: str = "", view: str = "status") -> dict[str, Any]:
        result = self.request("task_status", dict(task_id=task_id, workflow_id=workflow_id, view=view))
        if result.get("status") == "not_found":
            return result
        workflow = result.get("workflow")
        if (result.get("status") != "ok" or not isinstance(result.get("task"), dict)
                or (workflow_id and (not isinstance(workflow, dict) or workflow.get("workflow_id") != workflow_id))
                or (not workflow_id and workflow is not None)):
            raise RuntimeError("invalid Manager task status")
        return result
