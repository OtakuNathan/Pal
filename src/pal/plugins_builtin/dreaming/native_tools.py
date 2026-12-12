"""Human Dreaming controls on the installed resident route."""
from __future__ import annotations

from collections.abc import Callable
from contextlib import closing, nullcontext
import json
from pathlib import Path
import sqlite3

from pal.control.contracts import ControlAction, ControlCommandInvocation, ControlCommandSpec
from pal.core.control_action_registry import ControlActionSpec
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetDeadline, FacetDestinations, FacetToolSession
from pal.memory.dreaming.catalog import DreamingCatalog, DreamingConfigurationError
from pal.memory.dreaming.failure_reminders import reconcile_failure_reminders
from pal.plugins.native_controls import reply
from pal.plugins_builtin.native_service_guard import check_service_root
from pal.plugins_builtin.native_tool_support import FacetRegister
from pal.shared.proactive_protocol import SILENT_ONCE_SCHEDULER, SilentOnceSchedulerPort


def register_service_native_tools(register: FacetRegister, root: Path, set_approval_policy: Callable[[FacetApprovalPolicy], None],
                                  *, enabling: bool = False) -> FacetToolSession:
    check_service_root(root, "dreaming", enabling=enabling)

    def enabled_endpoints() -> set[str]:
        # Configuration validation only. The model owner captures and binds the
        # actual endpoint at run admission, never from this list.
        with closing(sqlite3.connect((root / "pal.sqlite3").as_uri() + "?mode=ro", uri=True)) as db:
            return {row[0] for row in db.execute("SELECT endpoint_id FROM llm_endpoints WHERE enabled=1")}

    catalog = DreamingCatalog(root, enabled_endpoints)
    # Bootstrap has recovered the Memory fence. A reload retires the prior
    # generation before opening this service, so no live run belongs to it.
    catalog.recover_interrupted()

    def command(invocation: ControlCommandInvocation) -> ControlAction:
        return ControlAction("memory_dreaming", "dreaming", args={"argv": list(invocation.argv), "raw_text": invocation.raw_text})

    async def execute(action: ControlAction) -> None:
        argv = action.args["argv"] or ["status"]
        operation = argv[0]
        if operation in {"configure", "enable", "disable"}:
            try:
                raw = action.args["raw_text"].split(None, 2)
                material = raw[2] if len(raw) == 3 else " ".join(argv[1:])
                changes = json.loads(material) if operation == "configure" else {"enabled": operation == "enable"}
            except json.JSONDecodeError as exc:
                await reply(action, f"Invalid dreaming configuration: {exc}")
                return
            try:
                result = catalog.configure(changes)
            except DreamingConfigurationError as exc:
                await reply(action, f"Invalid dreaming configuration: {exc}")
                return
        elif operation in {"status", "report", "config"}:
            result = catalog.inspect(operation, argv[1] if len(argv) > 1 else None)
        else:
            await reply(action, "Dreaming execution is unavailable on this host. No run was started.")
            return
        if operation != "config" and result["enabled"]:
            result["scheduler_ready"] = False
            result["scheduler_diagnostic"] = "Schedule saved. Automatic execution is unavailable on this host."
        await reply(action, json.dumps(result, ensure_ascii=False, indent=2))

    async def reconcile(scheduler: SilentOnceSchedulerPort, routes: FacetDestinations) -> int:
        # Pending failure receipts survive disabled automatic runs and reload.
        reconcile_failure_reminders(catalog, scheduler, service_ready=True)
        return 0

    return FacetToolSession(
        deadline=FacetDeadline(SILENT_ONCE_SCHEDULER, reconcile, nullcontext),
        control_commands=(ControlCommandSpec(name="dreaming", handler=command,
            description="Inspect or configure memory duplicate consolidation.",
            usage="/dreaming status | report [run_id] | config | configure <JSON> | enable | disable"),),
        control_action_handlers={"memory_dreaming": ControlActionSpec(execute, allow_during_maintenance=True)},
    )
