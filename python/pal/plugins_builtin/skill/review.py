"""Private review ledger. Only a route-bound human selection may publish a job."""
from __future__ import annotations

import asyncio
from dataclasses import replace
from difflib import unified_diff
import inspect
import json
import os
from pathlib import Path
import socket
import stat
from uuid import uuid4

from pydantic import TypeAdapter, ValidationError

from pal.execution.generated_tool_models import SkillCapabilitiesSkillIntrospectionProviderAssimilateInput as Prepare
from pal.execution.native_tool_facet import FacetDeliveryHandle, FacetReceipt, FacetTaskEvents, FacetToolOutcome
from pal.foundation.persistence import utc_now
from pal.shared.tool_outcomes import EffectOutcome, RetryDirective
from pal.skill.contracts import SKILL_SOURCE_DECLARED, SKILL_SOURCE_INSTRUCTED, SkillDescriptor
from pal.skill.service import _parse_source, _risk_hints, _safe_skill_id

LIMIT = 32000
CODEC = TypeAdapter(SkillDescriptor)
WARNING = "⚠️ 分身系统未挂载，未做安全清洗。请自行检查全文，确认安全后再接受。"


def encode(value: object) -> str:
    return json.dumps(value, ensure_ascii=False, allow_nan=False)


def freeze(args: dict) -> dict:
    if ("source_text" in args) == ("file_path" in args):
        raise ValueError("Supply exactly one of source_text or file_path")
    if "file_path" in args:
        path = Path(args["file_path"])
        if not path.is_absolute():
            raise ValueError("Use an absolute local file_path")
        fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
        try:
            if not stat.S_ISREG(os.fstat(fd).st_mode):
                raise ValueError("Expected a regular UTF-8 file")
            with os.fdopen(fd, "rb", closefd=False) as stream:
                raw = stream.read(4 * LIMIT + 1)
            if len(raw) > 4 * LIMIT:
                raise ValueError("Source exceeds the file size limit")
            text = raw.decode("utf-8")
        finally:
            os.close(fd)
        args.setdefault("source_format", "skill_md")
    else:
        text = args["source_text"]
    fmt = args.get("source_format", "plain_text")
    parsed = _parse_source(text, source_format=fmt)
    body = text
    if fmt == "skill_md" and text.splitlines()[0:1] == ["---"]:
        lines = text.splitlines(keepends=True)
        for i, line in enumerate(lines[1:], 1):
            if line.strip() == "---":
                body = "".join(lines[i+1:])
                break
    if not body.strip() or len(body) > LIMIT or "\0" in text or len(text.encode()) > 4 * LIMIT:
        raise ValueError("Manual must contain 1–32000 Unicode characters without NUL")
    meta = parsed["frontmatter"]
    title = args.get("desired_name") or meta.get("name") or meta.get("title") or body.strip().splitlines()[0].lstrip("# ")[:100]
    name = _safe_skill_id(title)
    if len(name) > 128 or not title.strip():
        raise ValueError("Supply a shorter desired_name")
    return dict(original=text, body=body, name=name, title=title, fmt=fmt,
                description=meta.get("description") or title, refs=args.get("source_refs", []), intent=args.get("intent", "learn"))


def diff(before: str, after: str, label: str) -> str:
    if before == after:
        return ""
    return "".join(line if line.endswith("\n") else line + "\n\\ No newline at end of file\n"
                   for line in unified_diff(before.splitlines(True), after.splitlines(True),
                                            fromfile=label, tofile="candidate/SKILL.md"))


class ReviewError(ValueError):
    """A validation message safe to show on the originating channel."""


class Reviews:
    def __init__(self, delivery):
        self.delivery = delivery
        self.db = delivery.owner.peewee_db
        self.sql = self.db.execute_sql
        self.sql("CREATE TABLE IF NOT EXISTS skill_reviews (id TEXT PRIMARY KEY, state TEXT, data TEXT)")
        self.sql("CREATE TABLE IF NOT EXISTS skill_notices (claim TEXT PRIMARY KEY, job TEXT, card TEXT, receipt INTEGER)")
        self.reader, self.writer = socket.socketpair()
        self.reader.setblocking(False)
        self.writer.setblocking(False)
        self.events = FacetTaskEvents(self.reader.fileno(), self.take, self.settle, self.select, receipt=self.receipt)
        self.changed = asyncio.Event()
        self.runner = None
        self.retry = None
        self.attempts = 0

    def start(self, peers):
        self.runner = asyncio.create_task(self.run(peers))
        self.signal()

    def close(self) -> None:
        if self.runner:
            self.runner.cancel()
        if self.retry:
            self.retry.cancel()
        self.reader.close()
        self.writer.close()

    def save(self, job: dict) -> None:
        job["updated_at"] = utc_now()
        self.sql("INSERT INTO skill_reviews VALUES(?,?,?) ON CONFLICT(id) DO UPDATE SET state=excluded.state,data=excluded.data",
                 (job["id"], job["state"], encode(job)))

    def signal(self) -> None:
        try:
            self.writer.send(b"1")
        except BlockingIOError:
            pass

    def prepare(self, args: dict, ctx: dict) -> FacetToolOutcome:
        try:
            route = list(ctx.get("turn_destinations", ((),))[0])
            if len(route) != 4 or not all(route) or route[1] == "null":
                raise ValueError("Human review requires an authenticated source channel")
            job = freeze(Prepare.model_validate(args, strict=True).model_dump(exclude_unset=True))
            old = self.delivery.get_skill(job["name"])
            if old and old.source_kind == SKILL_SOURCE_DECLARED:
                raise ValueError("Choose a name distinct from a declared skill")
            job.update(id=uuid4().hex, created_at=utc_now(), route=route, state="queued", previous=old.to_dict() if old else None)
            if "available_services" not in ctx:
                raise ValueError("Workflow service state unavailable")
            if "workflows.background.v1" not in ctx["available_services"]:
                self.finish(job, job["body"], dict(title=job["title"], summary=job["description"], warnings=[WARNING],
                                                   changes="保留原文，未清洗。"))
        except (ValueError, OSError, ValidationError) as exc:
            message = "Invalid Skill input" if isinstance(exc, ValidationError) else str(exc)
            return FacetToolOutcome(False, message, status="error",
                                    receipt=FacetReceipt("rejected", EffectOutcome.NOT_STARTED, RetryDirective.CORRECT_INPUT))

        def publish():
            with self.db.atomic("IMMEDIATE"):
                if job["state"] == "pending":
                    self.notice(job)
                else:
                    self.save(job)
            self.changed.set()
            return True

        result = dict(candidate_id=job["id"], state=job["state"], name=job["name"])
        return FacetToolOutcome(True, encode(result), result, status="ok",
                                receipt=FacetReceipt("complete", EffectOutcome.APPLIED),
                                delivery=FacetDeliveryHandle(commit=publish, abort=lambda: None))

    def inspect(self, handler):
        async def invoke(args, ctx):
            result = handler(args, ctx)
            if inspect.isawaitable(result):
                result = await result
            if not result.ok:
                return result
            route = list(ctx.get("turn_destinations", ((),))[0])
            data = dict(result.structured or {})
            if len(route) == 4:
                scope = (route[0], route[1], route[3])
                query = """FROM skill_reviews WHERE json_extract(data,'$.route[0]')=?
                           AND json_extract(data,'$.route[1]')=? AND json_extract(data,'$.route[3]')=?"""
                active = " AND state IN ('queued','running','pending')"

                def summaries(where):
                    fields = "SELECT id,json_extract(data,'$.name'),state,json_extract(data,'$.error') "
                    rows = self.sql(fields + query + where + " ORDER BY rowid DESC LIMIT 16", scope)
                    return [dict(candidate_id=key, name=name, decision=state, error=error)
                            for key, name, state, error in rows]

                count, = self.sql("SELECT count(*) " + query + active, scope).fetchone()
                data.update(pending_candidate_count=count, pending_candidates=summaries(active),
                            pending_candidates_truncated=count > 16, recent_reviews=summaries(""))
            return replace(result, structured=data, content=encode(data))
        return invoke

    async def run(self, peers):
        while True:
            self.changed.clear()
            rows = self.sql("SELECT data FROM skill_reviews WHERE state IN ('queued','running')").fetchall()
            for raw, in rows:
                job = json.loads(raw)
                request = ["status", job["id"]] if job["state"] == "running" else [
                    "start", {k: job[k] for k in ("id", "body", "intent")}]
                try:
                    reply = json.loads(await peers.call("workflows.background.v1", encode(request).encode()))
                    job.pop("error", None)
                    job.pop("failures", None)
                    if reply.get("status") == "running":
                        job.update(state="running", workflow_id=reply["workflow_id"])
                    elif reply.get("status") == "complete":
                        self.finish(job, reply["body"], reply["report"])
                    else:
                        job.update(state="failed", error=str(reply.get("error", "worker_failed"))[:500])
                except (OSError, BufferError, LookupError, RuntimeError) as exc:
                    # Reconcile a lost start reply with the same immutable ID.
                    job.update(error=type(exc).__name__, failures=job.get("failures", 0) + 1)
                    if job["failures"] < 5:
                        self.save(job)
                        continue
                    job.update(state="failed", error="worker_unavailable: " + type(exc).__name__)
                except (ValueError, TypeError, AttributeError, KeyError) as exc:
                    reason = str(exc) if type(exc) is ReviewError else type(exc).__name__
                    job.update(state="failed", error="invalid_worker_result: " + reason)
                with self.db.atomic("IMMEDIATE"):
                    if job["state"] == "running":
                        self.save(job)
                    else:
                        self.notice(job)
            try:
                await asyncio.wait_for(self.changed.wait(), 3 if rows else None)
            except TimeoutError:
                pass

    def finish(self, job: dict, body: str, report: dict) -> None:
        if (not isinstance(body, str) or not body.strip() or len(body) > LIMIT or "\0" in body
                or any(not isinstance(report.get(k), str) or not report[k].strip() or len(report[k]) > 600
                       for k in ("title", "summary", "changes"))
                or not isinstance(report.get("warnings"), list)
                or not all(isinstance(w, str) for w in report["warnings"])
                or "\0" in "".join([report["title"], report["summary"], report["changes"], *report["warnings"]])
                or len(encode(report["warnings"])) > 1200 or len(report["warnings"]) > 32):
            raise ReviewError("Invalid review or oversized manual")
        if job["intent"] == "learn" and body != job["body"]:
            raise ReviewError("learn must preserve the frozen manual")
        report = dict(report, warnings=list(dict.fromkeys([*report["warnings"], *_risk_hints(body)])))
        summary = "".join([report["title"], report["summary"], report["changes"], *report["warnings"]])
        if len(summary.encode("utf-16-le")) > 7400:
            raise ReviewError("Review summary exceeds channel budget")
        old = CODEC.validate_json(encode(job["previous"]), strict=True) if job["previous"] else None
        skill = SkillDescriptor(job["name"], "skill", report["title"], report["summary"], body,
                                source_kind=SKILL_SOURCE_INSTRUCTED, source_format=job["fmt"],
                                activation_terms=(job["name"],), source_refs=tuple(job["refs"]),
                                version=old.version + 1 if old else 1, sanitization_notes=tuple(report["warnings"]))
        candidate = self.delivery.store.preview_skill(skill, old)
        delta = diff(job["original"], body, "source/SKILL.md")
        if old:
            delta += diff(old.manual_text, body, "installed/SKILL.md")
        job.update(state="pending", candidate=candidate.to_dict(), delta=delta or "无正文变更", report=report)

    def notice(self, job: dict, view: str | None = None) -> None:
        job["actions"] = {}
        job["revision"] = uuid4().hex
        if job["state"] == "pending":
            report = job["report"]
            text = ("替换" if job["previous"] else "新增") + " Skill " + job["name"] + "\n"
            text += job["id"] + "\n" + "\n".join(report["warnings"]) + "\n" + report["title"] + "\n" + report["summary"] + "\n" + report["changes"]
            job["actions"] = {"task_action_" + uuid4().hex: a for a in ("Full", "Diff", "Accept", "Reject")}
        else:
            text = f"Skill {job['name']} · {job['state']} " + job.get("error", "")
        self.save(job)
        identity = "task_card_skill_" + job["id"]

        def enqueue(kind, content, buttons):
            card = dict(interaction_id=identity, interaction_kind=kind, revision=job["revision"] if buttons else uuid4().hex, text=content,
                        expires_at=None, buttons=buttons, items=[], inputs=[])
            self.sql("INSERT INTO skill_notices VALUES(?,?,?,NULL)", ("skill:" + uuid4().hex, job["id"], encode(card)))
        if view:
            enqueue("skill_review_" + view.lower(), job["delta"] if view == "Diff" else job["candidate"]["manual_text"], [])
        buttons = [dict(label=a, token=t) for t, a in job["actions"].items()]
        enqueue("skill_review", text, [buttons[:2], buttons[2:]] if buttons else [])
        self.signal()

    def receipt(self):
        return self._trace

    def take(self):
        try:
            while self.reader.recv(4096):
                pass
        except BlockingIOError:
            pass
        if self.retry:
            return 0
        row = self.sql("SELECT claim,job,card,data FROM skill_notices JOIN skill_reviews ON job=id WHERE receipt IS NULL ORDER BY skill_notices.rowid LIMIT 1").fetchone()
        if not row:
            return 0
        claim, key, card, raw = row
        job = json.loads(raw)
        self._trace = (claim, f"Skill review {job['name']} · {job['state']}", "")
        return (claim, key, ("open" if job["state"]=="pending" else "resolve", card), *job["route"])

    def settle(self, claim: str, disposition: int) -> int:
        # A socket with an active foreground request refuses admission until
        # its terminal frame drains. Never replay an uncertain submission.
        if disposition == 2 and self.attempts < 8:
            self.attempts += 1
            def resume():
                self.retry = None
                self.signal()
            self.retry = asyncio.get_running_loop().call_later(min(5, 0.1 * 2**self.attempts), resume)
            return 1
        self.attempts = 0
        if self.sql("UPDATE skill_notices SET receipt=? WHERE claim=? AND receipt IS NULL",
                    (disposition, claim)).rowcount:
            self.signal()
            return 1
        return 3

    def select(self, selection):
        identity, token, value, endpoint, kind, scope = selection
        reopen = identity == "task_card_skill_list" and token == "reopen"
        if not reopen and (value is not None or not identity.startswith("task_card_skill_")):
            return 2
        key = value if reopen else identity.removeprefix("task_card_skill_")
        for raw, in self.sql("SELECT data FROM skill_reviews WHERE state='pending' AND (? IS NULL OR id=?) ORDER BY rowid DESC", (key, key)):
            job = json.loads(raw)
            route = job["route"]
            if (endpoint, kind, scope) != (route[0], route[1], route[3]):
                continue
            action = "reopen" if reopen else job["actions"].get(token)
            if not action:
                return 2

            def finalize():
                row = self.sql("SELECT data FROM skill_reviews WHERE id=?", (job["id"],)).fetchone()
                if not row or row[0] != raw:
                    raise ValueError("Stale review")
                if action in ("Accept", "Reject"):
                    job.update(state="accepted" if action == "Accept" else "rejected", actor=scope)
                self.notice(job, action if action in ("Full", "Diff") else None)
            if action == "Accept":
                old = CODEC.validate_json(encode(job["previous"]), strict=True) if job["previous"] else None
                skill = CODEC.validate_json(encode(job["candidate"]), strict=True)
                if not self.delivery._commit(old, skill, finalize):
                    return 2
            else:
                with self.db.atomic("IMMEDIATE"):
                    finalize()
            return 1
        return 2
