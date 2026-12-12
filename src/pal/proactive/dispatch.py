"""One durable scheduler action, independent of the resident event loop."""
from __future__ import annotations

from collections.abc import Callable
from typing import Any

from pal.foundation.diagnostics import exception_reason
from pal.proactive.repository import ProactiveRepositoryPort
from pal.shared.background_protocol import BackgroundWorkflowPort


DestinationResolver = Callable[[str, dict[str, Any] | None], dict[str, Any]]


async def dispatch_pending_run(
    repository: ProactiveRepositoryPort,
    backend: BackgroundWorkflowPort,
    resolve_destination: DestinationResolver,
) -> None:
    runs = repository.pending_background_runs()
    if not runs:
        return
    # Previously admitted work wins over queued occurrences.
    run = next((r for r in runs if r.status != "queued"), runs[0])
    try:
        if run.status == "dispatched":
            workflow_id = run.trigger_metadata["workflow_id"]
            if not isinstance(workflow_id, str) or not workflow_id.strip():
                raise ValueError("missing scheduled workflow identity")
            status = (await backend.scheduled_run_status(workflow_id)).get("workflow") or {}
            state = str(status.get("workflow_state") or "").lower()
            if state in {"completed", "cancelled", "rejected"}:
                delivery = status.get("delivery") or {}
                repository.set_background_state(run.proactive_run_id, state,
                    result=str(delivery.get("result_text") or state), error="")
            return
        dispatch = run.trigger_metadata.get("dispatch_request")
        if dispatch is None:
            if run.status != "queued":
                raise ValueError("missing frozen scheduled request")
            definition = run.trigger_metadata["definition"]
            if not isinstance(definition, dict):
                raise ValueError("invalid scheduled definition")
            route = {}
            channel_id = definition.get("out_channel_id")
            if channel_id and channel_id != "null":
                # Resolve once, before dispatch. Never silently drop a
                # configured destination or change it after an ambiguous ACK.
                try:
                    route = resolve_destination(channel_id, definition.get("out_reply_target") or None)
                    if not route:
                        raise ValueError("Missing resolved output destination")
                except Exception as exc:
                    repository.set_background_state(
                        run.proactive_run_id, "failed",
                        error=f"Proactive output channel {channel_id!r}: {exception_reason(exc)}",
                    )
                    return
            dispatch = {
                "run_id": run.proactive_run_id, "task_name": run.proactive_id,
                "goal": definition["goal"], "method": definition.get("method", ""),
                "skill_refs": definition.get("skill_refs", []),
                "delivery_binding": route, "discard_output": channel_id == "null",
            }
        if not isinstance(dispatch, dict) or dispatch.get("run_id") != run.proactive_run_id:
            raise ValueError("invalid scheduled request identity")
        dispatch = dict(dispatch)
        repository.set_background_state(run.proactive_run_id, "submitting", dispatch_request=dispatch)
        response = await backend.start_scheduled_run(dispatch)
        if response.get("status") == "busy":
            return
        if response.get("status") == "rejected":
            repository.set_background_state(run.proactive_run_id, "failed", error=str(response.get("error") or "workflow admission rejected"))
            return

        receipt = response.get("workflow_id")
        if not isinstance(receipt, str) or not receipt.strip():
            raise ValueError("missing scheduled workflow receipt")
        repository.set_background_state(run.proactive_run_id, "dispatched", workflow_id=receipt, error="")
    except Exception as exc:
        repository.set_background_state(run.proactive_run_id, "submitting" if run.status != "dispatched" else "dispatched",
                                            error=exception_reason(exc))
    return
