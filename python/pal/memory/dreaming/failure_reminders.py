"""Dreaming's durable failure-to-silent-turn policy."""
from __future__ import annotations

from collections.abc import Callable, Iterable, Mapping
from contextlib import AbstractContextManager
from dataclasses import asdict
import json
import sqlite3
from typing import Protocol

from pal.foundation.diagnostics import exception_report
from pal.memory.dreaming.contracts import DreamingFailureNotice


class ReminderCatalog(Protocol):
    def connection(self, *, write: bool = False) -> AbstractContextManager[sqlite3.Connection]: ...


class ReminderScheduler(Protocol):
    """An optional binding can be absent during plugin replacement."""

    def ensure_silent_once(self, *, proactive_id: str, goal: str, method: str) -> str | None: ...


def reminder_request(notice: DreamingFailureNotice) -> dict[str, str]:
    identity = f"memory-dreaming-failure-{notice.run_id}"
    return dict(
        proactive_id=identity,
        goal="Record this dreaming failure as a pending user notice in shared L1.",
        method=(
            "The user has NOT been notified. Produce a short handoff note, in the user's "
            "language, for the next ordinary user conversation to mention before answering "
            "their message. Include the run id, failure summary and diagnostic log path. "
            "These are facts at the time of failure, not a claim about the current runtime. "
            "Output is intentionally discarded by the null channel; your turn remains in L1. "
            "Do not call tools, send a message, retry dreaming or change configuration. "
            "Do not claim the user has already been told. Failure facts: "
            + json.dumps(asdict(notice), ensure_ascii=False)
        ),
    )


def schedule_failure_reminder(host: ReminderScheduler, notice: DreamingFailureNotice) -> str | None:
    arguments = reminder_request(notice)
    identity = arguments["proactive_id"]
    receipt = host.ensure_silent_once(**arguments)
    if receipt is not None and receipt != identity:
        raise ValueError("Silent task receipt does not match the Dreaming failure")
    return receipt


def reconcile_failure_reminders(
    storage: ReminderCatalog, scheduler: ReminderScheduler, *, service_ready: bool,
) -> None:
    """Call the scheduler outside the catalogue transaction, then settle only that report."""
    with storage.connection() as db:
        rows = db.execute(
            "SELECT run_id,status,report_json FROM dreaming_runs "
            "WHERE json_extract(report_json,'$.failure_reminder.scheduled')=0"
        ).fetchall()

    def project(run_id: str, status: str, prior: str, result: str) -> bool:
        with storage.connection(write=True) as db:
            return db.execute(
                "UPDATE dreaming_runs SET report_json=? WHERE run_id=? AND status=? AND report_json=?",
                (result, run_id, status, prior),
            ).rowcount == 1

    deliver_failure_reminders(rows, project, scheduler, service_ready=service_ready)


def pending_reminders(rows: Iterable[Mapping[str, str]], *, service_ready: bool):
    for row in rows:
        report = json.loads(row["report_json"])
        error = str(report.get("background_error") or report.get("post_publish_error")
                    or report.get("error") or "Dreaming failed")
        summary = next((line.strip() for line in reversed(error.splitlines()) if line.strip()), "Dreaming failed")
        notice = DreamingFailureNotice(
            run_id=row["run_id"], failed_at=report["failed_at"],
            error=summary[:1024], log_path=report["failure_log"],
            published=row["status"] == "completed", service_ready=service_ready,
        )
        yield row, report, notice


def deliver_failure_reminders(rows: Iterable[Mapping[str, str]], project: Callable[[str, str, str, str], bool],
                              scheduler: ReminderScheduler, *, service_ready: bool) -> None:
    for row, report, notice in pending_reminders(rows, service_ready=service_ready):
        try:
            task_id = schedule_failure_reminder(scheduler, notice)
        except Exception as exc:
            report["failure_reminder_error"] = exception_report(exc)
        else:
            if task_id is None:
                continue
            report["failure_reminder"] = {"scheduled": True, "proactive_id": task_id}
            report.pop("failure_reminder_error", None)
        # A later recovery can already have acknowledged this run. Never
        # replace its receipt or diagnostics with an older call's outcome.
        project(row["run_id"], row["status"], row["report_json"], json.dumps(report))
