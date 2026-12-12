from __future__ import annotations

from dataclasses import asdict, dataclass
import hashlib
from typing import Protocol
from uuid import uuid4

from pal.foundation import PalV2Database, utc_now
from pal.proactive.contracts import ProactiveDefinition
from pal.proactive.models import ProactiveDefinitionModel, ProactiveRunModel
from pal.shared import ProactiveTriggerEvent


class _DefinitionRow(Protocol):
    """Instance values returned by Peewee after descriptor lookup."""
    proactive_id: str
    goal: str
    method: str
    skill_refs_blob: list[str]
    out_channel_id: str | None
    schedule_blob: dict[str, object]
    out_reply_target_blob: dict[str, object]
    enabled: bool
    next_due_at_utc: str | None
    last_run_at_utc: str | None


class ProactiveRepositoryPort(Protocol):
    def upsert_definition(self, definition: ProactiveDefinition, *, next_due_at_utc: str | None = None) -> object:
        ...

    def list_definitions(self) -> list[StoredProactiveDefinition]:
        ...

    def update_schedule_state(
        self,
        proactive_id: str,
        *,
        next_due_at_utc: str | None = None,
        last_run_at_utc: str | None = None,
    ) -> object | None:
        ...

    def queue_background_run(self, trigger: ProactiveTriggerEvent, definition: ProactiveDefinition,
                             *, next_due: str | None) -> str: ...

    def pending_background_runs(self) -> list[StoredProactiveRun]: ...

    def run_count(self) -> int: ...

    def list_runs(self, proactive_id: str, *, limit: int = 20) -> list[StoredProactiveRun]: ...

    def latest_run(self, proactive_id: str) -> StoredProactiveRun | None: ...

    def set_background_state(self, run_id: str, status: str, *, workflow_id: str = "",
                             result: str | None = None, error: str | None = None,
                             dispatch_request: dict | None = None) -> None: ...

    def delete_definition(self, proactive_id: str) -> bool:
        ...


@dataclass(frozen=True)
class StoredProactiveDefinition:
    definition: ProactiveDefinition
    next_due_at_utc: str | None = None
    last_run_at_utc: str | None = None


@dataclass(frozen=True)
class StoredProactiveRun:
    proactive_run_id: str
    proactive_id: str
    trigger_kind: str
    status: str
    trigger_metadata: dict[str, object]
    turn_id: str | None = None
    output_summary: str | None = None
    error_text: str | None = None
    started_at: str = ""
    completed_at: str | None = None


class ProactiveRepository(ProactiveRepositoryPort):
    def __init__(self, *, owner: PalV2Database | None = None) -> None:
        self.definitions = ProactiveDefinitionModel
        self.runs = ProactiveRunModel
        if owner is None:
            return

        # A second root or replacement generation must not rebind these models.
        connection = owner.peewee_db
        class Definitions(ProactiveDefinitionModel):
            class Meta:
                database = connection
                table_name = "proactive_definitions"

        class Runs(ProactiveRunModel):
            class Meta:
                database = connection
                table_name = "proactive_runs"

        self.definitions = Definitions
        self.runs = Runs

    def upsert_definition(self, definition: ProactiveDefinition, *, next_due_at_utc: str | None = None) -> ProactiveDefinitionModel:
        instance = self.definitions.get_or_none(self.definitions.proactive_id == definition.proactive_id)
        now = utc_now()
        payload = {
            "goal": definition.goal,
            "method": definition.method,
            "skill_refs_blob": list(definition.skill_refs),
            "out_channel_id": definition.out_channel_id,
            "schedule_blob": dict(definition.schedule),
            "out_reply_target_blob": dict(definition.out_reply_target or {}),
            "enabled": bool(definition.enabled),
            "next_due_at_utc": next_due_at_utc,
        }
        if instance is None:
            return self.definitions.create(
                proactive_id=definition.proactive_id,
                created_at=now,
                updated_at=now,
                **payload,
            )
        for key, value in payload.items():
            setattr(instance, key, value)
        instance.updated_at = now
        instance.save()
        return instance

    def list_definitions(self) -> list[StoredProactiveDefinition]:
        query = self.definitions.select().order_by(self.definitions.proactive_id)
        return [self._stored_definition(row) for row in query]

    @staticmethod
    def _stored_definition(row: _DefinitionRow) -> StoredProactiveDefinition:
        return StoredProactiveDefinition(
            definition=ProactiveDefinition(
                proactive_id=row.proactive_id,
                goal=row.goal,
                method=row.method,
                skill_refs=list(row.skill_refs_blob or []),
                out_channel_id=row.out_channel_id,
                schedule=dict(row.schedule_blob or {}),
                out_reply_target=dict(row.out_reply_target_blob or {}),
                enabled=bool(row.enabled),
            ),
            next_due_at_utc=row.next_due_at_utc,
            last_run_at_utc=row.last_run_at_utc,
        )

    def update_schedule_state(
        self,
        proactive_id: str,
        *,
        next_due_at_utc: str | None = None,
        last_run_at_utc: str | None = None,
        occurrence: tuple[str, ProactiveDefinition] | None = None,
    ) -> ProactiveDefinitionModel | None:
        instance = self.definitions.get_or_none(self.definitions.proactive_id == proactive_id)
        if occurrence is not None:
            scheduled, definition = occurrence
            if (instance is None or not scheduled or not definition.enabled
                    or instance.next_due_at_utc != scheduled or self._stored_definition(instance).definition != definition):
                raise ValueError("stale proactive schedule occurrence")
        if instance is None:
            return None
        instance.next_due_at_utc = next_due_at_utc
        if last_run_at_utc is not None:
            instance.last_run_at_utc = last_run_at_utc
        instance.updated_at = utc_now()
        instance.save()
        return instance

    def queue_background_run(self, trigger: ProactiveTriggerEvent, definition: ProactiveDefinition,
                             *, next_due: str | None) -> str:
        if trigger.proactive_id != definition.proactive_id:
            raise ValueError("trigger and definition identity mismatch")
        scheduled = str(trigger.metadata.get("scheduled_for") or "")
        identity = scheduled if trigger.trigger_kind == "scheduled" else str(trigger.metadata.get("request_id") or uuid4())
        run_id = "pr_" + hashlib.sha256(f"{trigger.proactive_id}:{trigger.trigger_kind}:{identity}".encode()).hexdigest()
        with self.runs._meta.database.atomic():
            _, created = self.runs.get_or_create(
                proactive_run_id=run_id, defaults={"proactive_id": definition.proactive_id,
                    "trigger_kind": trigger.trigger_kind, "status": "queued",
                    "trigger_metadata": {**trigger.metadata, "background_protocol": 1, "definition": asdict(definition)}})
            # A replay acknowledges the original occurrence without touching a
            # cursor that a newer generation may already have advanced.
            if created and trigger.trigger_kind == "scheduled":
                self.update_schedule_state(definition.proactive_id, next_due_at_utc=next_due,
                                           occurrence=(scheduled, definition))
        return run_id

    def run_count(self) -> int:
        return int(self.runs.select().count())

    def pending_background_runs(self) -> list[StoredProactiveRun]:
        return [self._to_stored_run(row) for row in self.runs.select().where(
            self.runs.status.in_(("queued", "submitting", "dispatched"))
        ).order_by(self.runs.started_at, self.runs.proactive_run_id)]

    def set_background_state(self, run_id: str, status: str, *, workflow_id: str = "",
                             result: str | None = None, error: str | None = None,
                             dispatch_request: dict | None = None) -> None:
        row = self.runs.get_by_id(run_id)
        metadata = dict(row.trigger_metadata)
        if workflow_id:
            metadata["workflow_id"] = workflow_id
        if dispatch_request is not None:
            metadata["dispatch_request"] = dispatch_request
        row.trigger_metadata = metadata
        row.status = status
        row.updated_at = utc_now()
        if result is not None:
            row.output_summary = result
        if error is not None:
            row.error_text = error
        if status in {"completed", "failed", "cancelled", "rejected"}:
            row.completed_at = row.updated_at
        with self.runs._meta.database.atomic():
            row.save()
            if status in {"completed", "failed", "cancelled", "rejected"}:
                self.definitions.update(last_run_at_utc=row.updated_at).where(
                    self.definitions.proactive_id == row.proactive_id).execute()

    def delete_definition(self, proactive_id: str) -> bool:
        row = self.definitions.get_or_none(self.definitions.proactive_id == proactive_id)
        if row is None:
            return False
        with self.definitions._meta.database.atomic():
            self.runs.update(status="cancelled", completed_at=utc_now()).where(
                (self.runs.proactive_id == proactive_id) & (self.runs.status == "queued")
            ).execute()
            row.delete_instance()
        return True

    def list_runs(self, proactive_id: str, *, limit: int = 20) -> list[StoredProactiveRun]:
        query = (
            self.runs.select()
            .where(self.runs.proactive_id == proactive_id)
            .order_by(self.runs.started_at.desc(), self.runs.proactive_run_id.desc())
            .limit(max(1, int(limit)))
        )
        return [self._to_stored_run(row) for row in query]

    def latest_run(self, proactive_id: str) -> StoredProactiveRun | None:
        row = (
            self.runs.select()
            .where(self.runs.proactive_id == proactive_id)
            .order_by(self.runs.started_at.desc(), self.runs.proactive_run_id.desc())
            .first()
        )
        if row is None:
            return None
        return self._to_stored_run(row)

    def _to_stored_run(self, row: ProactiveRunModel) -> StoredProactiveRun:
        return StoredProactiveRun(
            proactive_run_id=row.proactive_run_id,
            proactive_id=row.proactive_id,
            trigger_kind=row.trigger_kind,
            status=row.status,
            trigger_metadata=dict(row.trigger_metadata or {}),
            turn_id=row.turn_id,
            output_summary=row.output_summary,
            error_text=row.error_text,
            started_at=row.started_at,
            completed_at=row.completed_at,
        )
