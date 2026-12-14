"""Cold-bound read-only verification of Bunshin Memory proposal lineage."""
from __future__ import annotations

import json
import logging
from dataclasses import dataclass
from enum import IntEnum
from pathlib import Path
from typing import Any, Mapping, Protocol, cast

from pal.bunshin.contracts import AggregateType
from pal.bunshin.storage.snapshots import SnapshotsStore
from pal.foundation.native_contracts import bind_native_factory


class MemoryProposalSourceGuard(Protocol):
    def validate(self, source: Mapping[str, Any]) -> bool: ...


@dataclass(frozen=True)
class PortableMemoryProposalSourceGuard:
    snapshots: SnapshotsStore

    def validate(self, source: Mapping[str, Any]) -> bool:
        dependency = source.get("source_dependencies")
        if not isinstance(dependency, dict):
            return False
        workflow = self.snapshots.read_snapshot(AggregateType.WORKFLOW, str(source.get("workflow_id") or ""))
        if workflow is None or str(workflow.payload.get("task_id") or "") != str(source.get("task_id") or ""):
            return False
        epoch_id = str(dependency.get("epoch_id") or "")
        if epoch_id and str(workflow.payload.get("execution_epoch_id") or "") != epoch_id:
            return False
        node_id = str(dependency.get("node_run_id") or "")
        if node_id:
            node = self.snapshots.read_snapshot(AggregateType.DAG_NODE_RUN, node_id)
            if node is None or node.workflow_id != workflow.aggregate_id or node.state in {"STALE", "SUPERSEDED", "CANCELLED"}:
                return False
            if epoch_id and str(node.payload.get("epoch_id") or "") != epoch_id:
                return False
            if dependency.get("requires_accepted") and node.state != "ACCEPTED":
                return False
        return True


class SourceCode(IntEnum):
    VALID = 0
    INVALID_SOURCE = 1
    MISSING_WORKFLOW = 2
    WORKFLOW_MISMATCH = 3
    MISSING_NODE = 4
    NODE_MISMATCH = 5
    STALE_NODE = 6
    STORAGE = 7
    MALFORMED_ROW = 8
    INVALID_VERSION = 9
    CUTOVER_PENDING = 10
    SCHEMA = 11
    ROOT_CHANGED = 12


class SourceStage(IntEnum):
    INPUT = 0
    OPEN = 1
    BEGIN = 2
    WORKFLOW = 3
    NODE = 4
    COMMIT = 5
    CLEANUP = 6
    FENCE = 7
    SCHEMA = 8


@dataclass(frozen=True)
class SourceObservation:
    code: SourceCode
    stage: SourceStage
    sqlite_code: int = 0
    system_code: int = 0


class _Owner(Protocol):
    def observe(self, source: str) -> tuple[int, int, int, int]: ...


class _Module(Protocol):
    ROLE_MEMORY_SOURCE_ENABLED: int
    def RoleMemorySourceValidation(self, version: int, root: str) -> _Owner: ...


class NativeMemoryProposalSourceGuard:
    def __init__(self, module: object, root: Path, logger: logging.Logger) -> None:
        native = cast(_Module, module)
        factory = bind_native_factory(
            lambda: ((native.ROLE_MEMORY_SOURCE_ENABLED,), native.RoleMemorySourceValidation),
            (1,), "native memory proposal source validation unavailable",
        )
        self._owner = factory(1, str(root.resolve()))
        self._logger = logger

    def observe(self, source: Mapping[str, Any]) -> SourceObservation:
        try:
            raw = json.dumps(dict(source), ensure_ascii=True, separators=(",", ":"), allow_nan=False)
        except (TypeError, ValueError):
            return SourceObservation(SourceCode.INVALID_SOURCE, SourceStage.INPUT)
        return self.observe_json(raw)

    def observe_json(self, raw: str) -> SourceObservation:
        code, stage, sqlite_code, system_code = self._owner.observe(raw)
        return SourceObservation(SourceCode(code), SourceStage(stage), sqlite_code, system_code)

    def validate(self, source: Mapping[str, Any]) -> bool:
        result = self.observe(source)
        if result.code in (SourceCode.STORAGE, SourceCode.MALFORMED_ROW, SourceCode.INVALID_VERSION,
                           SourceCode.CUTOVER_PENDING, SourceCode.SCHEMA, SourceCode.ROOT_CHANGED):
            self._logger.warning("Native Memory source observation refused: %s/%s sqlite=%s system=%s",
                                 result.code.name, result.stage.name, result.sqlite_code, result.system_code)
        return result.code is SourceCode.VALID
