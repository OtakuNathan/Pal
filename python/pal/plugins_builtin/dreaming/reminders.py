"""Async reminder delivery through an explicit Proactive peer grant."""
import json


class ReminderClient:
    def __init__(self, link):
        self.link = link

    async def deliver(self, rows, project):
        from pal.memory.dreaming.failure_reminders import pending_reminders, reminder_request
        for row, report, notice in pending_reminders(rows, service_ready=True):
            request = reminder_request(notice)
            receipt = json.loads(await self.link.call(json.dumps(request).encode()))
            if receipt != request["proactive_id"]:
                raise ValueError("Silent reminder receipt identity mismatch")
            report["failure_reminder"] = {"scheduled": True, "proactive_id": receipt}
            report.pop("failure_reminder_error", None)
            project(row["run_id"], row["status"], row["report_json"], json.dumps(report))
