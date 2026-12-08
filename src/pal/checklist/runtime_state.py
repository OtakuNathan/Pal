"""Checklist recovery uses the existing encrypted runtime checkpoint."""
from dataclasses import dataclass
from typing import Any, Mapping

from pal.checklist.service import ChecklistService


@dataclass
class ChecklistRuntimeStatePort:
    service: ChecklistService
    module_id: str = "checklist"
    schema_version: str = "1"
    readable_schema_versions = ("1",)
    state_order: int = 150

    def finish_restore_state(self, ports) -> None:
        """This owner has no deferred links after all prepared states install."""

    def snapshot_state(self) -> Mapping[str, Any]:
        snapshot = self.service.show()
        return {"plan": [dict(item) for item in snapshot.plan] if snapshot is not None else None}

    def prepare_restore_state(self, payload: Mapping[str, Any]) -> Any:
        return self.service.prepare_restore_state(payload)

    def install_prepared_state(self, prepared: Any) -> None:
        self.service.install_restored_items(prepared)

    def reset_state(self, reason: str) -> None:
        self.service.clear()
