from __future__ import annotations

from dataclasses import dataclass, field
from typing import TYPE_CHECKING, Any, Mapping

from pal.execution.session_state import (
    LogicalExecutionContext,
    LogicalExecutionStateBackend,
    PreparedLogicalRestore,
)

if TYPE_CHECKING:
    from pal.execution.runtime import ExecutionRuntime


EXECUTION_RUNTIME_STATE_SCHEMA_VERSION = "2"


@dataclass(frozen=True)
class _PreparedExecutionState:
    logical: PreparedLogicalRestore
    snapshots: dict = field(default_factory=dict)


@dataclass
class ExecutionRuntimeStatePort:
    runtime: ExecutionRuntime
    module_id: str = "execution"
    schema_version: str = EXECUTION_RUNTIME_STATE_SCHEMA_VERSION
    readable_schema_versions = ("2",)
    state_order: int = 200

    def snapshot_state(self) -> Mapping[str, Any]:
        logical, contexts = self._backend().snapshot_bundle()
        return {
            "logical_execution": logical,
            "turn_contexts": {key: value.to_dict() for key, value in contexts.items()},
            "result_snapshots": self.runtime.result_snapshots.snapshot_state(),
        }

    def prepare_restore_state(self, payload: Mapping[str, Any]) -> _PreparedExecutionState:
        value = dict(payload)
        logical_execution = value.get("logical_execution")
        turn_contexts = value.get("turn_contexts")
        if not isinstance(logical_execution, dict) or not isinstance(turn_contexts, dict):
            raise ValueError("execution runtime snapshot is invalid")
        restored_contexts: dict[str, LogicalExecutionContext] = {}
        for key, raw in turn_contexts.items():
            turn_id = str(key or "").strip()
            if not turn_id or not isinstance(raw, dict):
                raise ValueError("execution runtime snapshot contains an invalid turn context")
            restored_contexts[turn_id] = LogicalExecutionContext.from_dict(dict(raw))
        prepared = self._backend().prepare_replacement(logical_execution, turn_contexts=restored_contexts)
        try:
            from pal.shared.result_snapshot import ResultSnapshotRef
            self.runtime.result_snapshots.validate_restore_references(
                ResultSnapshotRef.from_dict(item)
                for item in dict(value.get("result_snapshots") or {}).get("refs", ())
            )
        except BaseException:
            prepared.discard()
            raise
        return _PreparedExecutionState(logical=prepared, snapshots=dict(value.get("result_snapshots") or {}))

    def install_prepared_state(self, prepared: _PreparedExecutionState) -> None:
        try:
            self.runtime.result_snapshots.restore_refs(prepared.snapshots)
        except BaseException:
            prepared.logical.discard()
            raise
        prepared.logical.install()

    def finish_restore_state(self, ports) -> None:
        self.runtime.result_snapshots.detach_histories()
        for port in ports:
            if port.module_id == "memory":
                self.runtime.bind_result_history(port.service)
        self.runtime.result_snapshots.finish_restore()

    def reset_state(self, reason: str) -> None:
        _ = reason
        self.runtime.result_snapshots.reset_transient()
        self._backend().reset_state()

    def _backend(self) -> LogicalExecutionStateBackend:
        return self.runtime.logical_state
