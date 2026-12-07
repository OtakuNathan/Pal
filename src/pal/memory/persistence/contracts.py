"""Persistence snapshot contracts, independent of runtime coordination."""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Mapping, Protocol, TYPE_CHECKING, TypeAlias, Callable

from pal.shared.ports import PortKey
from pal.shared.result_snapshot import ResultSnapshotRef

if TYPE_CHECKING:
    from pal.memory.history_contracts import HistoryCheckpointFacts
    from pal.memory.history_contracts import LeftSnapshot
    from pal.memory.persistence.conversation import ConversationHistoryReference, NativeConversationHistoryReference

RUNTIME_SNAPSHOT_SCHEMA_VERSION = "1"


@dataclass(frozen=True)
class RuntimeSnapshotIdentity:
    logical_coroutine_id: str
    workflow_id: str
    stage_key: str
    sequence: int
    producer_fencing_token: int
    runtime_spec_hash: str

    def __post_init__(self) -> None:
        for field_name, value in (
            ("logical_coroutine_id", self.logical_coroutine_id),
            ("workflow_id", self.workflow_id),
            ("stage_key", self.stage_key),
            ("runtime_spec_hash", self.runtime_spec_hash),
        ):
            if not str(value or "").strip():
                raise ValueError(f"runtime snapshot {field_name} is required")
        if self.sequence < 0:
            raise ValueError("runtime snapshot sequence must be non-negative")
        if self.producer_fencing_token <= 0:
            raise ValueError("runtime snapshot producer_fencing_token must be positive")

    def to_dict(self) -> dict[str, Any]:
        return {
            "logical_coroutine_id": self.logical_coroutine_id,
            "workflow_id": self.workflow_id,
            "stage_key": self.stage_key,
            "sequence": self.sequence,
            "producer_fencing_token": self.producer_fencing_token,
            "runtime_spec_hash": self.runtime_spec_hash,
        }


def validate_runtime_snapshot(
    snapshot: Mapping[str, Any],
    *,
    expected_identity: RuntimeSnapshotIdentity | None = None,
) -> dict[str, Any]:
    value = dict(snapshot)
    allowed = {
        "schema_version",
        "logical_coroutine_id",
        "workflow_id",
        "stage_key",
        "sequence",
        "producer_fencing_token",
        "runtime_spec_hash",
        "modules",
    }
    extras = sorted(set(value) - allowed)
    if extras:
        raise ValueError(f"runtime snapshot has unknown fields: {extras}")
    if str(value.get("schema_version") or "") != RUNTIME_SNAPSHOT_SCHEMA_VERSION:
        raise ValueError("runtime snapshot schema is unsupported")
    identity = RuntimeSnapshotIdentity(
        logical_coroutine_id=str(value.get("logical_coroutine_id") or ""),
        workflow_id=str(value.get("workflow_id") or ""),
        stage_key=str(value.get("stage_key") or ""),
        sequence=int(value.get("sequence") or 0),
        producer_fencing_token=int(value.get("producer_fencing_token") or 0),
        runtime_spec_hash=str(value.get("runtime_spec_hash") or ""),
    )
    if expected_identity is not None and identity != expected_identity:
        raise ValueError("runtime snapshot identity does not match the requested incarnation")
    if not isinstance(value.get("modules"), Mapping):
        raise ValueError("runtime snapshot modules must be an object")
    value["modules"] = dict(value["modules"])
    return value


@dataclass(frozen=True)
class SnapshotModuleContribution:
    module_id: str
    schema_version: str
    payload: dict[str, Any]


@dataclass(frozen=True)
class NativeCheckpointShell:
    """Detached typed header and scoped module values, not a snapshot DTO."""
    identity: RuntimeSnapshotIdentity
    modules: tuple[SnapshotModuleContribution, ...]

    def module_payload(self, module_id: str) -> dict[str, Any] | None:
        return next((part.payload for part in self.modules if part.module_id == module_id), None)

    def require_payload(self, module_id: str) -> dict[str, Any]:
        payload = self.module_payload(module_id)
        if payload is None:
            raise ValueError(f"checkpoint has no {module_id} contribution")
        return payload

    def portable_snapshot(self) -> dict[str, Any]:
        # Explicit DTO path for portable snapshot/restore callers. The native
        # history journal never consumes this representation.
        return {"schema_version": RUNTIME_SNAPSHOT_SCHEMA_VERSION, **self.identity.to_dict(),
                "modules": {part.module_id: {"schema_version": part.schema_version, "payload": part.payload}
                            for part in self.modules}}


HistoryCursor = tuple[int, tuple[tuple[str, int], ...]]
EMPTY_HISTORY_CURSOR: HistoryCursor = (0, ())


MemoryMetadataRecord = tuple[str, str, int, int, str, str, str, int, tuple[str, ...], tuple[str, ...], str, str]
MemoryMetadataWrite: TypeAlias = tuple[int, tuple[str, ...], tuple[MemoryMetadataRecord, ...], "HistoryCheckpointFacts | None"]


@dataclass(frozen=True, eq=False)
class NativeMemoryMetadataCapture:
    pin: object = field(repr=False)
    history_incarnation: str | None


MemoryMetadataInput: TypeAlias = MemoryMetadataWrite | NativeMemoryMetadataCapture


@dataclass(frozen=True, eq=False)
class NativeCheckpointPayload:
    pin: object = field(repr=False)
    read: Callable[[object], bytes] = field(repr=False)


@dataclass(frozen=True)
class NativeHistoryCapture:
    # Detached values. The cursor is an export hint; only the storage lane
    # validates/adopts it as the acknowledged durable revision.
    cursor: HistoryCursor
    payload: bytes | NativeCheckpointPayload
    references: tuple[ResultSnapshotRef, ...]
    # Detached, typed facts for the journal to encode at its owner lane.
    # No duplicate Python checkpoint metadata dictionary is needed.
    memory_metadata: MemoryMetadataInput | None = None

    def storage_payload(self) -> object:
        return self.payload.pin if isinstance(self.payload, NativeCheckpointPayload) else self.payload

    def read_payload(self) -> bytes:
        # Explicit cold portable restore/diagnostic read only.
        value = self.payload.read(self.payload.pin) if isinstance(self.payload, NativeCheckpointPayload) else self.payload
        if not isinstance(value, bytes) or not value:
            raise ValueError("invalid native checkpoint payload receipt")
        return value

    def storage_metadata(self) -> object | None:
        value = self.memory_metadata
        return value.pin if isinstance(value, NativeMemoryMetadataCapture) else value

    @property
    def history_incarnation(self) -> str | None:
        if isinstance(self.memory_metadata, NativeMemoryMetadataCapture):
            return self.memory_metadata.history_incarnation
        root = self.memory_metadata[3] if self.memory_metadata is not None else None
        return root[0][0] if root is not None else None


@dataclass(frozen=True)
class NativeArchiveRows:
    code: int
    diagnostic: str
    # Detached searchable records, already preview-masked, credential-
    # redacted and unique by first occurrence at the native owner.
    rows: list[dict[str, Any]] | None
    compact_ids: frozenset[str] | None = None
    identity_rows: tuple[tuple[str, Any], ...] | None = None
    index_mode: bool = False
    index_projected: int = 0
    index_reused: int = 0
    index_cache_hit: bool = False

    def require_rows(self) -> list[dict[str, Any]]:
        if self.code != 0 or self.rows is None:
            raise ValueError(f"native archive projection refused ({self.code}): {self.diagnostic}")
        return self.rows

    def require_compact_ids(self) -> frozenset[str]:
        if self.code != 0 or self.compact_ids is None:
            raise ValueError(f"native archive summary index refused ({self.code}): {self.diagnostic}")
        return self.compact_ids

    def require_live_ids(self) -> frozenset[str]:
        if self.code != 0 or not self.index_mode or self.identity_rows is None:
            raise ValueError(f"native archive identity index refused ({self.code}): {self.diagnostic}")
        # The full archival projector used the first row for each identity.
        # Retain its existing legacy timestamp comparability check without
        # materializing body or performing redaction merely to get a set.
        stamps = tuple(stamp for _, stamp in self.identity_rows)
        if stamps and all(stamps) and not all(isinstance(stamp, str) for stamp in stamps):
            sorted(stamps)
        return frozenset(identity for identity, _ in self.identity_rows)


@dataclass(frozen=True)
class NativeArchiveCapture:
    # Recovery bytes may be a revision-bound delta; archive facts are
    # always the complete current visible index from the same capture.
    history: NativeHistoryCapture
    archive: NativeArchiveRows


@dataclass(frozen=True)
class NativeResetArchive:
    code: int
    diagnostic: str
    prepared: object | None
    legacy_rows: list[dict[str, Any]] | None = None

    def require_stage(self) -> object | None:
        if self.code != 0 or (self.prepared is None) == (self.legacy_rows is None):
            raise ValueError(f"native reset archive preparation refused ({self.code}): {self.diagnostic}")
        return self.prepared


@dataclass(frozen=True, eq=False)
class NativeResetRecovery:
    references: tuple[ResultSnapshotRef, ...]
    _read: Callable[[], NativeHistoryCapture] = field(repr=False, compare=False)

    def read(self) -> NativeHistoryCapture:
        captured = self._read()
        if captured.references != self.references:
            raise ValueError("native reset recovery reference receipt changed")
        return captured


@dataclass(frozen=True)
class NativeResetArchiveCapture:
    history: NativeResetRecovery
    archive: NativeResetArchive
    incarnation: str


class RuntimeSnapshotCoordinatorPort(Protocol):
    async def snapshot(self, identity: RuntimeSnapshotIdentity) -> dict[str, Any]: ...
    async def snapshot_archive(self, identity: RuntimeSnapshotIdentity) -> tuple[dict[str, Any], NativeArchiveRows | None]: ...
    async def snapshot_reset_archive(self, identity: RuntimeSnapshotIdentity, operation: str, timezone: str) -> tuple[dict[str, Any], NativeResetArchiveCapture | None]: ...
    async def snapshot_native_history(self, identity: RuntimeSnapshotIdentity, prior: HistoryCursor) -> tuple[NativeCheckpointShell, NativeHistoryCapture]: ...
    async def snapshot_native_archive(self, identity: RuntimeSnapshotIdentity, prior: HistoryCursor) -> tuple[NativeCheckpointShell, NativeArchiveCapture]: ...
    async def restore(self, snapshot: Mapping[str, Any]) -> None: ...
    async def reset(self, reason: str) -> tuple[str, ...]: ...


class ResidentJournalPort(Protocol):
    sequence: int
    last_bytes: int
    @property
    def runtime_spec_hash(self) -> str: ...
    def read(self) -> dict[str, Any] | None: ...
    def save(self, snapshot: dict[str, Any], *, rebase: bool = False) -> bool: ...
    def reset(self, snapshot: dict[str, Any]) -> bool: ...
    def close(self) -> None: ...


class NativeResidentJournalPort(ResidentJournalPort, Protocol):
    def read_recovery(self) -> dict[str, Any] | None: ...
    @property
    def history_cursor(self) -> HistoryCursor: ...
    def save_history(self, shell: NativeCheckpointShell | dict[str, Any], capture: NativeHistoryCapture, *, rebase: bool = False) -> bool: ...


if TYPE_CHECKING:
    from pal.memory.persistence.native_archive_outbox import Checkpoint, ReconcileReceipt, Receipt as OutboxReceipt


@dataclass(frozen=True)
class ArchiveLaneJoin:
    receipt: ReconcileReceipt
    transport_code: int
    system: int
    cancelled: bool


@dataclass(frozen=True)
class ArchiveWriteJoin:
    receipt: OutboxReceipt
    transport_code: int
    system: int
    cancelled: bool


@dataclass(frozen=True)
class ArchiveInventoryJoin:
    receipt: tuple[OutboxReceipt, tuple[str, ...]]
    transport_code: int
    system: int
    cancelled: bool


@dataclass(frozen=True)
class NativeRecoveryWire:
    # Detached authenticated journal receipt; not a decoded snapshot DTO.
    sequence: int
    runtime_spec_hash: str
    payload: bytes


@dataclass(frozen=True)
class NativeRecoveryHistory:
    """Detached admitted journal records, never a Python L1 DTO."""
    records: bytes = field(repr=False)
    count: int
    references: tuple[ResultSnapshotRef, ...] = field(repr=False)
    memory_metadata: bytes | None = field(default=None, repr=False)
    history_root: bytes = field(default=b"", repr=False)  # empty means no saved cut


@dataclass(frozen=True)
class NativeAdmittedRecovery:
    module_snapshot: dict[str, Any] = field(repr=False)
    history: NativeRecoveryHistory


class AsyncResidentJournalPort(NativeResidentJournalPort, Protocol):
    archive_lane_enabled: bool
    async def reconcile_archive_async(self, checkpoint: Checkpoint, ranges: bool) -> ArchiveLaneJoin: ...
    async def stage_archive_async(self, command: tuple[str, bytes, int, bool]) -> ArchiveWriteJoin: ...
    async def stage_archive_prepared_async(self, command: tuple[object, bool]) -> ArchiveWriteJoin: ...
    async def target_archive_async(self, command: tuple[str, str, int]) -> ArchiveWriteJoin: ...
    async def inventory_archive_async(self) -> ArchiveInventoryJoin: ...
    async def read_async(self) -> dict[str, Any] | None: ...
    async def read_recovery_async(self) -> dict[str, Any] | None: ...
    async def read_recovery_wire_async(self) -> NativeRecoveryWire | None: ...
    async def save_async(self, snapshot: dict[str, Any], *, rebase: bool = False) -> bool: ...
    async def save_history_async(self, shell: NativeCheckpointShell | dict[str, Any], capture: NativeHistoryCapture, *, rebase: bool = False) -> bool: ...
    async def reset_async(self, snapshot: dict[str, Any]) -> bool: ...


class ResidentHistoryPort(Protocol):
    def submitted(self) -> None: ...
    async def checkpoint_async(self, reason: str, *, rebase: bool = False) -> bool: ...
    async def reset_async(self) -> None: ...
    async def reconcile_async(self) -> bool: ...
    def prepare_history_reference(self, snapshot: LeftSnapshot) -> ConversationHistoryReference | NativeConversationHistoryReference: ...
    def inspect(self) -> dict: ...
    def record_reply(self, turn_id: str, text: str) -> None: ...
    def record_stream(self, turn_id: str, kind: str, text: str) -> None: ...
    def finish_partial_stream(self, turn_id: str) -> None: ...
    def take_degraded_notice(self) -> bool: ...


RESIDENT_HISTORY = PortKey[ResidentHistoryPort]("memory:persistence", ResidentHistoryPort)
