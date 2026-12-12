"""Plugin-owned Dreaming settings and reports on an existing Memory catalogue."""
from __future__ import annotations

from collections.abc import Iterator
from contextlib import closing, contextmanager
from dataclasses import asdict, dataclass, replace
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import sqlite3
from typing import Any
from uuid import uuid4

from pal.foundation.diagnostics import exception_report
from pal.memory.dreaming.contracts import DreamingConfig
from pal.memory.persistence.atomic_json import atomic_json
from pal.shared.cron import cron_occurrence


class DreamingConfigurationError(ValueError):
    """An invalid proposed change. Storage errors must retain their own identity."""


@dataclass(frozen=True)
class DreamingDeadline:
    due: datetime | None
    run_id: str | None = None


@dataclass(frozen=True, slots=True)
class ReviewAttempt:
    run_id: str
    source: str
    captured: str
    updated_at: str


class DreamingCatalog:
    def __init__(self, root: Path):
        self._path = root / "memory/archive.sqlite3"
        with self.connection(write=True) as db:
            if self._setting(db, "dreaming_config") is None:
                config = DreamingConfig.load(root)
                self._store(db, "dreaming_config", json.dumps(asdict(config)))
            else:
                config = self._configuration(db)
            if config.enabled:
                self._due(db, config, datetime.now(timezone.utc))

    @contextmanager
    def connection(self, *, write: bool = False) -> Iterator[sqlite3.Connection]:
        # Never initialize the Memory schema or write to a replacement provider.
        uri = self._path.as_uri() + ("?mode=rw" if write else "?mode=ro")
        with closing(sqlite3.connect(uri, uri=True)) as db, db:
            db.row_factory = sqlite3.Row
            db.execute("BEGIN IMMEDIATE" if write else "BEGIN")
            self._head(db)
            yield db

    @staticmethod
    def _head(db: sqlite3.Connection) -> str:
        row = db.execute("SELECT generation_id FROM memory_head JOIN generation_bindings USING(generation_id) "
                         "WHERE singleton=1 AND provider_id='sqlite_vec_l3'").fetchone()
        if row is None:
            raise RuntimeError("Dreaming requires the committed sqlite_vec_l3 provider")
        return str(row[0])

    @staticmethod
    def _setting(db: sqlite3.Connection, key: str) -> str | None:
        row = db.execute("SELECT value FROM memory_settings WHERE key=?", (key,)).fetchone()
        return row[0] if row else None

    @staticmethod
    def _store(db: sqlite3.Connection, key: str, value: str) -> None:
        db.execute("INSERT OR REPLACE INTO memory_settings(key,value) VALUES (?,?)", (key, value))

    def _configuration(self, db: sqlite3.Connection) -> DreamingConfig:
        raw = self._setting(db, "dreaming_config")
        if raw is None:
            raise RuntimeError("missing Dreaming configuration")
        return DreamingConfig(**json.loads(raw))

    def inspect(self, operation: str, run_id: str | None = None) -> dict[str, Any]:
        with self.connection() as db:
            config = self._configuration(db)
            if operation == "config":
                return asdict(config)
            return self._status(db, config, run_id)

    def _status(self, db: sqlite3.Connection, config: DreamingConfig, run_id: str | None) -> dict[str, Any]:
        row = (db.execute("SELECT * FROM dreaming_runs WHERE run_id=?", (run_id,)).fetchone() if run_id
               else db.execute("SELECT * FROM dreaming_runs ORDER BY created_at DESC LIMIT 1").fetchone())
        active = db.execute("SELECT run_id,config_json FROM dreaming_runs WHERE status NOT IN ('completed','failed')").fetchone()
        current = {"enabled": config.enabled, "current_configuration": asdict(config),
                   "next_due": self._setting(db, "dreaming_next_due") if config.enabled else None,
                   "active_run_id": active[0] if active else None,
                   "active_configuration": json.loads(active[1]) if active else None}
        if row is None:
            return {**current, "status": "not_found" if run_id else "idle", "generation_id": self._head(db)}
        return {**current, **{key: row[key] for key in ("run_id", "status", "source_generation", "created_at", "updated_at")},
                "configuration": json.loads(row["config_json"]), "report": json.loads(row["report_json"]), "generation_id": self._head(db)}

    def endpoint_queries(self, changes: object) -> tuple[str, ...]:
        if not isinstance(changes, dict) or not {"endpoint_id", "review_endpoint_id"}.intersection(changes):
            return ()
        current = self.inspect("config")
        names = (changes.get(key, current[key]) for key in ("endpoint_id", "review_endpoint_id"))
        return tuple(dict.fromkeys(name for name in names if type(name) is str and name and "\x00" not in name))

    def configure(self, changes: object, *, enabled: frozenset[str] = frozenset(), active_run_id: str | None = None) -> dict[str, Any]:
        if not isinstance(changes, dict):
            raise DreamingConfigurationError("dreaming configuration must be an object")
        with self.connection(write=True) as db:
            previous = self._configuration(db)
            try:
                config = replace(previous, **changes)
            except (ValueError, TypeError) as exc:
                raise DreamingConfigurationError(str(exc)) from exc
            if {"endpoint_id", "review_endpoint_id"}.intersection(changes):
                for value in (config.endpoint_id, config.review_endpoint_id):
                    if value and value not in enabled:
                        raise DreamingConfigurationError(f"Unknown or disabled dreaming endpoint: {value}")
            schedule = (config.cron, config.timezone)
            reset = (config.enabled and not previous.enabled) or schedule != (previous.cron, previous.timezone)
            now = datetime.now(timezone.utc)
            self._store(db, "dreaming_config", json.dumps(asdict(config)))
            if reset:
                self._advance(db, config, now)
            if not config.enabled or reset:
                reason = "automatic_schedule_changed" if config.enabled else "automatic_schedule_disabled"
                db.execute("UPDATE dreaming_runs SET status='failed', report_json=?, updated_at=? "
                           "WHERE status='scheduled' AND slot IS NOT NULL AND run_id!=?",
                           (json.dumps({"outcome": "not_started", "reason": reason}), now.isoformat(), active_run_id or ""))
            return self._status(db, config, None)

    def _advance(self, db: sqlite3.Connection, config: DreamingConfig, now: datetime) -> datetime:
        following = cron_occurrence(config.cron, config.timezone, now)
        self._store(db, "dreaming_next_due", following.isoformat())
        self._store(db, "dreaming_schedule", json.dumps([config.cron, config.timezone]))
        return following

    def _due(self, db: sqlite3.Connection, config: DreamingConfig, now: datetime) -> datetime:
        due = self._setting(db, "dreaming_next_due")
        previous = self._setting(db, "dreaming_schedule")
        if due is None or (previous is not None and previous != json.dumps([config.cron, config.timezone])):
            return self._advance(db, config, now)
        instant = datetime.fromisoformat(due)
        if instant.tzinfo is None:
            raise ValueError("Dreaming deadline has no timezone")
        return instant

    def schedule(self) -> tuple[dict[str, Any], datetime | None]:
        with self.connection() as db:
            config = self._configuration(db)
            if not config.enabled:
                return asdict(config), None
            raw = self._setting(db, "dreaming_next_due")
            if not raw or (due := datetime.fromisoformat(raw)).tzinfo is None:
                raise RuntimeError("invalid Dreaming deadline")
            return asdict(config), due

    def claim_due(self, now: datetime, *, expected: dict[str, Any] | None = None) -> DreamingDeadline:
        """Called by the idle generation owner. Commit the slot and next wake together."""
        if now.tzinfo is None:
            raise ValueError("Dreaming clock has no timezone")
        now = now.astimezone(timezone.utc)
        with self.connection(write=True) as db:
            config = self._configuration(db)
            if not config.enabled or (expected is not None and expected != asdict(config)):
                return DreamingDeadline(None)
            due = self._due(db, config, now)
            if due > now:
                return DreamingDeadline(due)
            # A running owner will recheck the deadline on completion. Never
            # consume a missed occurrence on behalf of unrelated manual work.
            active = db.execute("SELECT run_id FROM dreaming_runs WHERE status NOT IN ('completed','failed')").fetchone()
            if active:
                return DreamingDeadline(None)
            slot = cron_occurrence(config.cron, config.timezone, now + timedelta(microseconds=1), previous=True).isoformat()
            existing = db.execute("SELECT 1 FROM dreaming_runs WHERE slot=?", (slot,)).fetchone()
            run_id = None
            if not existing:
                run_id = "dream_" + uuid4().hex
                db.execute("INSERT INTO dreaming_runs(run_id,slot,status,source_generation,config_json,created_at,updated_at) "
                           "VALUES(?,?,'scheduled',?,?,?,?)", (run_id, slot, self._head(db), json.dumps(asdict(config)),
                                                              now.isoformat(), now.isoformat()))
            return DreamingDeadline(self._advance(db, config, now), run_id)

    def reserve_manual(self, *, resume: bool = False, run_id: str | None = None) -> dict[str, Any]:
        """Reserve only after the host admits work. A reservation is not a start acknowledgement."""
        if run_id is not None and not resume:
            raise ValueError("run_id requires resume")
        with self.connection(write=True) as db:
            config = self._configuration(db)
            if resume and run_id is None:
                run_id = self._status(db, config, None).get("run_id")
            prior = self._status(db, config, run_id) if run_id else None
            if prior and prior["status"] == "not_found":
                return {"status": "not_found", "run_id": run_id}
            active = db.execute("SELECT run_id FROM dreaming_runs WHERE status NOT IN ('completed','failed')").fetchone()
            if active:
                return {"status": "running", "run_id": active[0]}
            if prior and prior["status"] == "completed":
                return prior
            now = datetime.now(timezone.utc).isoformat()
            captured = json.dumps(asdict(config))
            source = self._head(db)
            if prior:
                db.execute("UPDATE dreaming_runs SET status='scheduled',report_json='{}',source_generation=?,"
                           "config_json=?,updated_at=? WHERE run_id=? AND status='failed'", (source, captured, now, run_id))
            else:
                run_id = "dream_" + uuid4().hex
                db.execute("INSERT INTO dreaming_runs(run_id,status,source_generation,config_json,created_at,updated_at) "
                           "VALUES(?,'scheduled',?,?,?,?)", (run_id, source, captured, now, now))
            return {"status": "reserved", "run_id": run_id}

    def scheduled_input(self, run_id: str) -> ReviewAttempt:
        with self.connection() as db:
            row = db.execute("SELECT source_generation,config_json,updated_at FROM dreaming_runs "
                             "WHERE run_id=? AND status='scheduled'", (run_id,)).fetchone()
            if row is None or row[0] != self._head(db):
                raise RuntimeError("Dreaming run no longer admitted")
            return ReviewAttempt(run_id, *row)

    def record_review(self, attempt: ReviewAttempt, raw: str) -> None:
        outcome = json.loads(raw)["outcome"]
        status = {"merged": "publishing", "no_changes": "completed"}[outcome]
        with self.connection(write=True) as db:
            if self._head(db) != attempt.source or db.execute(
                "UPDATE dreaming_runs SET status=?,report_json=?,updated_at=? WHERE run_id=? "
                "AND source_generation=? AND config_json=? AND updated_at=? AND status='scheduled'",
                (status, raw, datetime.now(timezone.utc).isoformat(), attempt.run_id, attempt.source,
                 attempt.captured, attempt.updated_at),
            ).rowcount != 1:
                raise RuntimeError("Dreaming run changed before handoff")

    def recover_interrupted(self) -> None:
        """Retire abandoned work after native recovery without publishing memory."""
        self._failure(None, "Dreaming interrupted by host restart before completion.")

    def preparation_failed(self, attempt: ReviewAttempt, error: BaseException) -> None:
        self._failure(attempt, exception_report(error))

    def handoff_failed(self, run_id: str, source: str, stamp: str, diagnostic: str) -> None:
        self._failure(ReviewAttempt(run_id, source, "", stamp), diagnostic, publication=True)

    def _failure(self, target: ReviewAttempt | None, error: str, *, publication: bool = False) -> None:
        with self.connection(write=True) as db:
            if target is None:
                row = db.execute("SELECT run_id,report_json FROM dreaming_runs WHERE status NOT IN ('completed','failed')").fetchone()
            elif publication:
                row = db.execute("SELECT run_id,report_json FROM dreaming_runs WHERE run_id=? AND source_generation=? "
                                 "AND ((status='scheduled' AND updated_at=?) OR "
                                 "(status='publishing' AND json_extract(report_json,'$.review_attempt')=?))",
                                 (target.run_id, target.source, target.updated_at, target.updated_at)).fetchone()
            else:
                row = db.execute("SELECT run_id,report_json FROM dreaming_runs WHERE run_id=? AND status='scheduled' "
                                 "AND updated_at=?", (target.run_id, target.updated_at)).fetchone()
            if row is None:
                return
            run_id = row["run_id"]
            report = json.loads(row["report_json"])
            now = datetime.now(timezone.utc).isoformat()
            # A crash before the separate JSON projection still leaves a
            # usable diagnostic reference and a pending reminder.
            report.update(outcome="failed", error=error,
                          failed_at=now, failure_log=str(self._path), failure_reminder={"scheduled": False})
            durable = json.dumps(report)
            db.execute("UPDATE dreaming_runs SET status='failed', report_json=?, updated_at=? WHERE run_id=?",
                       (durable, now, run_id))

        directory = self._path.parent / "runs"
        path = directory / run_id / "failure.json"
        try:
            if (not run_id or run_id in {".", ".."} or Path(run_id).name != run_id or "\x00" in run_id
                    or directory.is_symlink() or path.parent.is_symlink()):
                raise ValueError("invalid Dreaming report location")
            projected = {**report, "failure_log": str(path)}
            atomic_json(path, {"run_id": run_id, "status": "failed", "report": projected})
        except (OSError, ValueError) as exc:
            projected = {**report, "failure_log_error": exception_report(exc)}
        with self.connection(write=True) as db:
            db.execute("UPDATE dreaming_runs SET report_json=? WHERE run_id=? AND status='failed' AND report_json=?",
                       (json.dumps(projected), run_id, durable))
