"""Value-only resident memory checkpoint metadata codec through Portal."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from typing import Any, Iterable, Mapping, Protocol, cast

from pal.memory.contracts import CompactionReceipt
from pal.memory.history_contracts import HistoryCheckpointFacts
from pal.memory.persistence.contracts import MemoryMetadataRecord, MemoryMetadataWrite, MemoryMetadataInput, NativeMemoryMetadataCapture
from pal.memory.persistence.journal_wire import _pack_native, _unpack_native


class MetadataCode(IntEnum):
    OK = 0
    INVALID_WIRE = 1
    UNKNOWN_FIELD = 2
    INVALID_EPOCH = 3
    INVALID_BACKGROUND = 4
    INVALID_RECEIPTS = 5
    INVALID_RECEIPT = 6
    INVALID_FIELD = 7
    IDENTITY_MISMATCH = 8
    INVALID_LEGACY_PROJECTION = 9
    WRONG_OWNER = 10
    MISSING_RECEIPT = 11


MetadataReceipt = tuple[int, str, int, tuple[str, ...], tuple[MemoryMetadataRecord, ...]]


class MetadataModule(Protocol):
    def decode_memory_checkpoint_metadata(self, value: bytes) -> MetadataReceipt: ...
    def decode_retired_memory_checkpoint_metadata(self, value: bytes) -> MetadataReceipt: ...
    def encode_memory_checkpoint_metadata(self, query: object) -> tuple[int, bytes]: ...


@dataclass(frozen=True)
class MemoryCheckpointFacts:
    context_epoch: int
    compaction_receipts: dict[str, CompactionReceipt]
    background_handoff_ids: frozenset[str]


def _retired_entry_facts(value: Any) -> Any:
    # Only the identity and payload object shape mattered to the old
    # projection decoder after the resident retired L2. Do not serialize
    # discarded title, body, source content or nested payload values.
    if value is None:
        return None
    if not isinstance(value, list):
        return False
    rows: list[dict[str, Any] | bool] = []
    for item in value:
        if not isinstance(item, Mapping):
            rows.append(False)
            continue
        identity = item.get("entry_id")
        payload = item.get("payload")
        rows.append({"entry_id": identity if isinstance(identity, str) else None,
                     "payload": None if payload is None else {} if isinstance(payload, Mapping) else False})
    return rows


class NativeMemoryCheckpointMetadata:
    def __init__(self, module: object, *, retire_legacy_projection: bool = False) -> None:
        symbol = ("decode_retired_memory_checkpoint_metadata" if retire_legacy_projection
                  else "decode_memory_checkpoint_metadata")
        if (not callable(getattr(module, symbol, None))
                or not callable(getattr(module, "encode_memory_checkpoint_metadata", None))
                or getattr(module, "PERSISTENCE_TYPED_MEMORY_METADATA_ENABLED", 0) != 2):
            raise RuntimeError("native memory checkpoint metadata contract unavailable")
        native = cast(MetadataModule, module)
        self._decode = (native.decode_retired_memory_checkpoint_metadata if retire_legacy_projection
                        else native.decode_memory_checkpoint_metadata)
        self._encode = native.encode_memory_checkpoint_metadata
        self._retires_legacy_projection = retire_legacy_projection
        self._fields = frozenset(("context_epoch", "compaction_receipts", "background_handoff_ids"))
        if retire_legacy_projection:
            self._fields |= frozenset(("l2_entries", "l2_top_of_mind_refs", "l2_heat", "role_recall_refs"))

    @property
    def retires_legacy_projection(self) -> bool:
        return self._retires_legacy_projection

    def encode_header(self, payload: Mapping[str, Any]) -> bytes:
        # Preserve all top-level keys for native schema admission, while
        # leaving other owners' potentially large payloads completely opaque.
        header = {key: value if key in self._fields else None
                  for key, value in payload.items()}
        if self._retires_legacy_projection and "l2_entries" in header:
            header["l2_entries"] = _retired_entry_facts(header["l2_entries"])
        return _pack_native(header)

    @staticmethod
    def check_receipt(receipt: MetadataReceipt) -> None:
        raw, field, _, _, _ = receipt
        code = MetadataCode(raw)
        if code is MetadataCode.UNKNOWN_FIELD:
            raise ValueError("compaction receipt has unknown fields" if field else "memory runtime snapshot has unknown fields")
        if code is MetadataCode.INVALID_EPOCH:
            raise ValueError("memory runtime snapshot context_epoch is invalid")
        if code is MetadataCode.INVALID_BACKGROUND:
            raise ValueError("memory runtime snapshot background_handoff_ids is invalid")
        if code is MetadataCode.INVALID_RECEIPTS:
            raise ValueError("memory runtime snapshot compaction_receipts is invalid")
        if code is MetadataCode.INVALID_RECEIPT:
            raise ValueError("memory runtime snapshot contains an invalid compaction receipt")
        if code is MetadataCode.INVALID_FIELD:
            raise ValueError(f"compaction receipt field {field} is invalid")
        if code is MetadataCode.IDENTITY_MISMATCH:
            raise ValueError("memory runtime snapshot receipt identity mismatch")
        if code is MetadataCode.INVALID_LEGACY_PROJECTION:
            raise ValueError(f"memory runtime snapshot retired projection {field} is invalid")
        if code is not MetadataCode.OK:
            raise ValueError("memory runtime snapshot metadata is invalid")

    def decode(self, payload: Mapping[str, Any]) -> MemoryCheckpointFacts:
        receipt = self._decode(self.encode_header(payload))
        self.check_receipt(receipt)
        _, _, epoch, background, rows = receipt
        return MemoryCheckpointFacts(epoch, {row[0]: CompactionReceipt(*row) for row in rows},
                                     frozenset(background))


    @staticmethod
    def write_query(epoch: int, background: Iterable[str],
                    receipts: Iterable[CompactionReceipt], history_root: HistoryCheckpointFacts | None = None) -> MemoryMetadataWrite:
        # The DTO carries the existing values, not a second schema mapping.
        return (epoch, tuple(background), tuple(
            (row.op_id, row.status, row.epoch_before, row.epoch_after, row.summary_source_id,
             row.source_stamp, row.successor_turn_id, row.successor_revision, row.removed_turn_ids,
             row.removed_result_refs, row.cleanup_status, row.created_at) for row in receipts), history_root)

    def encode_payload(self, query: MemoryMetadataInput) -> dict[str, Any]:
        code, packed = self._encode(query.pin if isinstance(query, NativeMemoryMetadataCapture) else query)
        if code != 0:
            raise ValueError(f"native memory checkpoint metadata encoding refused ({code})")
        value = _unpack_native(packed)
        if not isinstance(value, dict):
            raise ValueError("native memory checkpoint metadata returned an invalid payload")
        return {key: value[key] for key in ("context_epoch", "background_handoff_ids", "compaction_receipts", "history_root")}
