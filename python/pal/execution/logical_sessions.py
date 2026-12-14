"""Logical execution identities and request visibility through the state owner."""
from __future__ import annotations
from dataclasses import dataclass, field
from pathlib import Path
from collections.abc import Iterable
from pal.execution.session_state import (
    InMemoryLogicalExecutionState, LogicalExecutionContext, LogicalExecutionStateBackend,
    DEFAULT_RESULT_RETENTION_USER_TURNS,
)


@dataclass
class LogicalExecutionSessions:
    retention_user_turns: int = DEFAULT_RESULT_RETENTION_USER_TURNS
    state_backend: LogicalExecutionStateBackend = field(default_factory=InMemoryLogicalExecutionState)

    def set_visible_results(self, turn_id: str, result_ids: Iterable[str]) -> None:
        self.state_backend.set_visible_results(str(turn_id), frozenset(result_ids))

    def visible_results(self, turn_id: str) -> frozenset[str]:
        return self.projected_visible_results(turn_id) or frozenset()

    def projected_visible_results(self, turn_id: str) -> frozenset[str] | None:
        """None denotes an embedded caller without a model-request projection."""
        return self.state_backend.projected_visible_results(str(turn_id))

    def clear_visible_results(self, turn_id: str) -> None:
        self.state_backend.clear_visible_results(str(turn_id))

    def snapshot_contexts(self) -> dict[str, LogicalExecutionContext]:
        return self.state_backend.snapshot_bundle()[1]

    def forget_turn_context(self, turn_id: str) -> None:
        self.state_backend.forget_turn_context(str(turn_id))

    def begin_turn(
        self, *, runtime_root: Path | None, turn_id: str, scope_key: str = "",
        retention_user_turns: int | None = None, input_id: str = "",
    ) -> LogicalExecutionContext:
        resolved_retention = self.retention_user_turns if retention_user_turns is None else max(1, int(retention_user_turns))
        normalized_turn_id = str(turn_id or "").strip()
        session_id = str(scope_key or "").strip() or "local:default"
        semantic_input = str(input_id or "").strip() or normalized_turn_id or "input:default"
        _ = runtime_root
        return self.state_backend.begin_turn(
            turn_id=normalized_turn_id, execution_lifetime_id=session_id,
            input_id=semantic_input, retention_user_turns=resolved_retention,
        )

    def context_for_turn(self, turn_id: str | None) -> LogicalExecutionContext:
        normalized = str(turn_id or "").strip()
        if not normalized:
            raise ValueError("tool result state requires an explicit turn_id")
        return self.state_backend.context_for_turn(normalized, self.retention_user_turns)
