"""Human-only Dreaming inspection on the installed control route."""
from __future__ import annotations

from contextlib import closing
from dataclasses import asdict
import json
from pathlib import Path
import sqlite3
from typing import Any

from pal.control.contracts import ControlAction, ControlCommandInvocation, ControlCommandSpec
from pal.core.control_action_registry import ControlActionSpec
from pal.execution.native_tool_facet import FacetToolSession
from pal.memory.dreaming.contracts import DreamingConfig
from pal.plugins.native_controls import reply


def _inspect(root: Path, operation: str, run_id: str | None) -> dict[str, Any]:
    # Pin the configuration, head and report to one read snapshot even during
    # generation publication. This reader must never initialize the catalogue.
    uri = (root / "memory/archive.sqlite3").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(uri, uri=True)) as db:
        db.row_factory = sqlite3.Row
        db.execute("BEGIN")
        settings = dict(db.execute("SELECT key, value FROM memory_settings WHERE key IN ('dreaming_config','dreaming_next_due')"))
        config = (DreamingConfig(**json.loads(settings["dreaming_config"])) if "dreaming_config" in settings
                  else DreamingConfig.load(root))
        if operation == "config":
            return asdict(config)
        head = db.execute("SELECT generation_id FROM memory_head WHERE singleton=1").fetchone()
        if head is None:
            raise RuntimeError("missing committed memory generation")
        row = (db.execute("SELECT * FROM dreaming_runs WHERE run_id=?", (run_id,)).fetchone() if run_id
               else db.execute("SELECT * FROM dreaming_runs ORDER BY created_at DESC LIMIT 1").fetchone())
        current = {"enabled": config.enabled, "current_configuration": asdict(config),
                   "next_due": settings.get("dreaming_next_due") if config.enabled else None,
                   "active_run_id": None, "active_configuration": None}
        if row is None:
            return {**current, "status": "not_found" if run_id else "idle", "generation_id": head[0]}
        return {**current, **{key: row[key] for key in ("run_id", "status", "source_generation", "created_at", "updated_at")},
                "configuration": json.loads(row["config_json"]), "report": json.loads(row["report_json"]), "generation_id": head[0]}


def register_native_tools(register: Any, root: Path, set_approval_policy: Any) -> FacetToolSession:
    def command(invocation: ControlCommandInvocation) -> ControlAction:
        return ControlAction("memory_dreaming", "dreaming", args={"argv": list(invocation.argv)})

    async def execute(action: ControlAction) -> None:
        argv = action.args["argv"] or ["status"]
        if argv[0] not in {"status", "report", "config"}:
            await reply(action, "Dreaming is read-only on this host. Use /dreaming status | report [run_id] | config.")
            return
        result = _inspect(root, argv[0], argv[1] if len(argv) > 1 else None)
        await reply(action, json.dumps(result, ensure_ascii=False, indent=2))

    return FacetToolSession(
        control_commands=(ControlCommandSpec(name="dreaming", handler=command,
            description="Inspect memory duplicate consolidation.", usage="/dreaming status | report [run_id] | config"),),
        control_action_handlers={"memory_dreaming": ControlActionSpec(execute, allow_during_maintenance=True)},
    )
