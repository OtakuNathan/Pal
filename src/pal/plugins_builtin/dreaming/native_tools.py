"""Human Dreaming controls on the installed resident route."""
from __future__ import annotations

from collections.abc import Callable
from contextlib import nullcontext
from dataclasses import asdict
from datetime import datetime, timezone
import math
import json
from pathlib import Path

from pal.control.contracts import ControlAction, ControlCommandInvocation, ControlCommandSpec
from pal.core.control_action_registry import ControlActionSpec
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetDeadline, FacetDestinations, FacetToolSession
from pal.memory.dreaming.catalog import DreamingCatalog, DreamingConfigurationError
from pal.memory.dreaming.contracts import DreamingConfig
from pal.memory.dreaming.failure_reminders import reconcile_failure_reminders
from pal.plugins.native_controls import TextControlAction, deadline_changed, reply, review_receipt
from pal.plugins_builtin.native_service_guard import check_service_root
from pal.plugins_builtin.native_tool_support import FacetRegister
from pal.shared.proactive_protocol import SILENT_ONCE_SCHEDULER, SilentOnceSchedulerPort


def register_service_native_tools(register: FacetRegister, root: Path, set_approval_policy: Callable[[FacetApprovalPolicy], None],
                                  *, enabling: bool = False) -> FacetToolSession:
    check_service_root(root, "dreaming", enabling=enabling)

    catalog = DreamingCatalog(root)
    # Bootstrap has recovered the Memory fence. A reload retires the prior
    # generation before opening this service, so no live run belongs to it.
    catalog.recover_interrupted()

    def review_action(argv: list[str], config: dict, *, preview: bool = False) -> TextControlAction:
        endpoints = (config["endpoint_id"] or None,)
        if config["review_endpoint_id"] and config["review_endpoint_id"] != endpoints[0]:
            endpoints += (config["review_endpoint_id"],)
        return TextControlAction("memory_dreaming", "dreaming", args={"argv": argv, "config": config},
                                 text_endpoints=endpoints, text_run=preview, review_request=not preview)

    def review_wake() -> int | TextControlAction:
        config, due = catalog.schedule()
        if due is None:
            return 0
        seconds = (due - datetime.now(timezone.utc)).total_seconds()
        if seconds > 0:
            return min(2**31 - 1, math.ceil(seconds * 1000))
        return review_action(["scheduled"], config)

    def command(invocation: ControlCommandInvocation) -> ControlAction:
        argv = list(invocation.argv) or ["status"]
        args: dict[str, object] = {"argv": argv}
        manual = argv == ["start"] or (argv[0] == "resume" and len(argv) <= 2)
        if manual or argv == ["start", "--dry-run"]:
            return review_action(argv, catalog.inspect("config"), preview=not manual)
        if argv[0] == "configure":
            raw = invocation.raw_text.split(None, 2)
            material = raw[2] if len(raw) == 3 else " ".join(argv[1:])
            args["material"] = material
            try:
                queries = catalog.endpoint_queries(json.loads(material))
            except json.JSONDecodeError:
                queries = ()
            if queries:
                return TextControlAction("memory_dreaming", "dreaming", args=args, text_endpoints=queries)
        return ControlAction("memory_dreaming", "dreaming", args=args)

    async def execute(action: ControlAction) -> None:
        argv = action.args["argv"] or ["status"]
        operation = argv[0]
        if isinstance(action, TextControlAction) and action.review_request:
            if action.reservation is None:
                if action.args["config"] != catalog.inspect("config"):
                    raise RuntimeError("Dreaming configuration changed during admission")
                if operation == "scheduled":
                    due = catalog.claim_due(datetime.now(timezone.utc), expected=action.args["config"])
                    if due.run_id is None:
                        return
                    result = {"status": "reserved", "run_id": due.run_id}
                else:
                    result = catalog.reserve_manual(resume=operation == "resume", run_id=argv[1] if len(argv) > 1 else None)
                if result["status"] != "reserved":
                    await reply(action, json.dumps(result, ensure_ascii=False, indent=2))
                    return
                attempt = catalog.scheduled_input(result["run_id"])
                review_receipt(action, {"run": attempt.run_id, "source": attempt.source, "stamp": attempt.updated_at})
                return
            run, source, stamp = (action.reservation[key] for key in ("run", "source", "stamp"))
            if action.review_failure is not None:
                catalog.handoff_failed(run, source, stamp, action.review_failure)
                return
            if action.model is None or not action.review_profile:
                raise RuntimeError("missing Dreaming review authority")
            from pal.plugins_builtin.dreaming.candidate import prepare
            profile = json.loads(action.review_profile)
            profile[5] = tuple(profile[5])
            reviewed = await prepare(root, run, action.model, action.session, tuple(profile), expected=(source, stamp))
            review_receipt(action, asdict(reviewed) if reviewed else None)
            return
        if argv == ["start", "--dry-run"]:
            if not isinstance(action, TextControlAction) or action.model is None:
                raise RuntimeError("missing isolated model session")
            from pal.plugins_builtin.dreaming.preview import preview
            receipt = await preview(root, DreamingConfig(**action.args["config"]), action.model, action.session)
            await reply(action, json.dumps(receipt, ensure_ascii=False, indent=2))
            return
        if operation in {"configure", "enable", "disable"}:
            try:
                changes = json.loads(action.args["material"]) if operation == "configure" else {"enabled": operation == "enable"}
            except json.JSONDecodeError as exc:
                await reply(action, f"Invalid dreaming configuration: {exc}")
                return
            try:
                enabled = frozenset(item.endpoint_id for item in action.captures) if isinstance(action, TextControlAction) else frozenset()
                result = catalog.configure(changes, enabled=enabled)
                deadline_changed(action)
            except DreamingConfigurationError as exc:
                await reply(action, f"Invalid dreaming configuration: {exc}")
                return
        elif operation in {"status", "report", "config"}:
            result = catalog.inspect(operation, argv[1] if len(argv) > 1 else None)
        else:
            await reply(action, "Dreaming execution is unavailable on this host. No run was started.")
            return
        if operation != "config" and result["enabled"]:
            result["scheduler_ready"] = True
        await reply(action, json.dumps(result, ensure_ascii=False, indent=2))

    async def reconcile(scheduler: SilentOnceSchedulerPort, routes: FacetDestinations) -> int:
        # Pending failure receipts survive disabled automatic runs and reload.
        reconcile_failure_reminders(catalog, scheduler, service_ready=True)
        return 0

    return FacetToolSession(
        review_wake=review_wake,
        deadline=FacetDeadline(SILENT_ONCE_SCHEDULER, reconcile, nullcontext),
        control_commands=(ControlCommandSpec(name="dreaming", handler=command,
            description="Inspect or configure memory duplicate consolidation.",
            usage="/dreaming status | report [run_id] | start [--dry-run] | resume [run_id] | config | configure <JSON> | enable | disable"),),
        control_action_handlers={"memory_dreaming": ControlActionSpec(execute, allow_during_maintenance=True)},
    )
