"""Plugin-owned Dreaming settings and reports on an existing Memory catalogue."""
from __future__ import annotations

from dataclasses import asdict, dataclass, replace
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
from typing import Any, Protocol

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


class AttemptPort(Protocol):
    def catalogue(self, path: Path, op: str, **payload: Any) -> Any: ...
    def scheduled(self, path: Path, run_id: str) -> ReviewAttempt: ...
    def record(self, path: Path, target: ReviewAttempt, raw: str) -> None: ...
    def reject(self, path: Path, target: ReviewAttempt | None, error: str, publication: bool) -> tuple[str, str] | None: ...


class DreamingCatalog:
    def __init__(self, root: Path, *, attempts: AttemptPort):
        self._attempts = attempts
        self._path = root / "memory/archive.sqlite3"
        basis = self._call("settings")
        seed = basis["dreaming_config"] is None
        config = DreamingConfig.load(root) if seed else self._config(basis)
        now = datetime.now(timezone.utc)
        if seed or config.enabled or len(json.loads(basis["dreaming_config"])) != len(asdict(config)):
            self._call("initialize", basis=basis, config=asdict(config), time=now.isoformat(),
                       next=self._next(config, now) if config.enabled else None)
        if config.enabled and basis["dreaming_next_due"] and self._same_calendar(config, basis):
            self._instant(basis["dreaming_next_due"])

    def _call(self, op: str, **payload: Any) -> Any:
        return self._attempts.catalogue(self._path, op, **payload)

    @staticmethod
    def _config(basis: dict) -> DreamingConfig:
        if basis["dreaming_config"] is None:
            raise RuntimeError("missing Dreaming configuration")
        return DreamingConfig(**json.loads(basis["dreaming_config"]))

    @staticmethod
    def _instant(value: str) -> datetime:
        instant = datetime.fromisoformat(value)
        if instant.tzinfo is None:
            raise ValueError("Dreaming deadline has no timezone")
        return instant

    @staticmethod
    def _next(config: DreamingConfig, now: datetime) -> str:
        return cron_occurrence(config.cron, config.timezone, now).isoformat()

    @staticmethod
    def _same_calendar(config: DreamingConfig, basis: dict) -> bool:
        previous = basis["dreaming_schedule"]
        return previous is None or json.loads(previous) == [config.cron, config.timezone]

    @staticmethod
    def _status(result: dict[str, Any]) -> dict[str, Any]:
        for key in ("active_configuration", "current_configuration", "configuration", "report"):
            if result.get(key) is not None:
                result[key] = json.loads(result[key])
        current = DreamingConfig(**result["current_configuration"])
        result["current_configuration"] = asdict(current)
        result["enabled"] = current.enabled
        if not current.enabled:
            result["next_due"] = None
        # Preserve the field order of the human /dreaming card, including
        # captured configuration objects from before the native cutover.
        for key in ("active_configuration", "configuration"):
            settings = result.get(key)
            if isinstance(settings, dict) and settings.keys() == result["current_configuration"].keys():
                result[key] = {name: settings[name] for name in result["current_configuration"]}
        fields = ("enabled", "current_configuration", "next_due", "active_run_id", "active_configuration",
                  "run_id", "status", "source_generation", "created_at", "updated_at", "configuration", "report", "generation_id")
        return {name: result[name] for name in fields if name in result}

    def inspect(self, operation: str, run_id: str | None = None) -> dict[str, Any]:
        if operation == "config":
            return asdict(self._config(self._call("settings")))
        return self._status(self._call("status", id=run_id or ""))

    def endpoint_queries(self, changes: object) -> tuple[str, ...]:
        if not isinstance(changes, dict) or not {"endpoint_id", "review_endpoint_id"}.intersection(changes):
            return ()
        current = self.inspect("config")
        names = (changes.get(key, current[key]) for key in ("endpoint_id", "review_endpoint_id"))
        return tuple(dict.fromkeys(name for name in names if type(name) is str and name and "\x00" not in name))

    def configure(self, changes: object, *, enabled: frozenset[str] = frozenset(), active_run_id: str | None = None) -> dict[str, Any]:
        if not isinstance(changes, dict):
            raise DreamingConfigurationError("dreaming configuration must be an object")
        basis = self._call("settings")
        previous = self._config(basis)
        now = datetime.now(timezone.utc)
        try:
            config = replace(previous, **changes)
            calendar_changed = (config.cron, config.timezone) != (previous.cron, previous.timezone)
            result = self._call("configure", basis=basis, config=asdict(config), active=active_run_id or "",
                                endpoints=sorted(enabled), check_endpoints=bool({"endpoint_id", "review_endpoint_id"} & changes.keys()),
                                time=now.isoformat(), next=self._next(config, now) if config.enabled or calendar_changed else None)
        except (ValueError, TypeError) as exc:
            raise DreamingConfigurationError(str(exc)) from exc
        return self._status(result)

    def schedule(self) -> tuple[dict[str, Any], datetime | None]:
        basis = self._call("settings")
        config = self._config(basis)
        if not config.enabled:
            return asdict(config), None
        raw = basis["dreaming_next_due"]
        if not raw:
            raise RuntimeError("invalid Dreaming deadline")
        return asdict(config), self._instant(raw)

    def claim_due(self, now: datetime, *, expected: dict[str, Any] | None = None) -> DreamingDeadline:
        if now.tzinfo is None:
            raise ValueError("Dreaming clock has no timezone")
        now = now.astimezone(timezone.utc)
        basis = self._call("settings")
        config = self._config(basis)
        calendar = {}
        if config.enabled and (expected is None or expected == asdict(config)):
            raw = basis["dreaming_next_due"]
            if raw and self._same_calendar(config, basis):
                calendar["due_utc"] = self._instant(raw).astimezone(timezone.utc).isoformat()
            calendar["next"] = self._next(config, now)
            calendar["slot"] = cron_occurrence(config.cron, config.timezone,
                                                now + timedelta(microseconds=1), previous=True).isoformat()
        result = self._call("claim", basis=basis, expected=expected, time=now.isoformat(), **calendar)
        return DreamingDeadline(self._instant(result["due"]) if result["due"] else None, result["run_id"])

    def reserve_manual(self, *, resume: bool = False, run_id: str | None = None,
                       expected: dict[str, Any] | None = None) -> dict[str, Any]:
        if run_id is not None and not resume:
            raise ValueError("run_id requires resume")
        result = self._call("manual", resume=resume, id=run_id or "", expected=expected,
                            time=datetime.now(timezone.utc).isoformat())
        return self._status(result) if "current_configuration" in result else result

    def reminders(self) -> list[dict[str, str]]:
        return self._call("reminders")

    def project(self, run_id: str, status: str, prior: str, report: str) -> bool:
        return self._call("project", id=run_id, status=status, prior=prior, report=report)

    def scheduled_input(self, run_id: str) -> ReviewAttempt:
        return self._attempts.scheduled(self._path, run_id)

    def record_review(self, attempt: ReviewAttempt, raw: str) -> None:
        self._attempts.record(self._path, attempt, raw)

    def recover_interrupted(self) -> None:
        """Retire abandoned work after native recovery without publishing memory."""
        self._failure(None, "Dreaming interrupted by host restart before completion.")

    def preparation_failed(self, attempt: ReviewAttempt, error: BaseException) -> None:
        self._failure(attempt, exception_report(error))

    def handoff_failed(self, run_id: str, source: str, stamp: str, diagnostic: str) -> None:
        self._failure(ReviewAttempt(run_id, source, "", stamp), diagnostic, publication=True)

    def _failure(self, target: ReviewAttempt | None, error: str, *, publication: bool = False) -> None:
        receipt = self._attempts.reject(self._path, target, error, publication)
        if receipt is None:
            return
        run_id, durable = receipt
        report = json.loads(durable)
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
        self.project(run_id, "failed", durable, json.dumps(projected))
