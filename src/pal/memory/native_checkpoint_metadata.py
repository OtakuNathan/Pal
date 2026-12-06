"""Value-only resident memory checkpoint metadata codec through Portal."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from typing import Any, Mapping, Protocol, cast

from pal.memory.contracts import CompactionReceipt
from pal.memory.persistence.journal_wire import _pack_native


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


CompactionRecord = tuple[str, str, int, int, str, str, str, int,
                         tuple[str, ...], tuple[str, ...], str, str]
MetadataReceipt = tuple[int, str, int, tuple[str, ...], tuple[CompactionRecord, ...]]


class MetadataModule(Protocol):
    def decode_memory_checkpoint_metadata(self, value: bytes) -> MetadataReceipt: ...


@dataclass(frozen=True)
class MemoryCheckpointFacts:
    context_epoch: int
    compaction_receipts: dict[str, CompactionReceipt]
    background_handoff_ids: frozenset[str]


class NativeMemoryCheckpointMetadata:
    def __init__(self, module: object) -> None:
        if not callable(getattr(module, "decode_memory_checkpoint_metadata", None)):
            raise RuntimeError("native memory checkpoint metadata contract unavailable")
        self._module = cast(MetadataModule, module)

    def decode(self, payload: Mapping[str, Any]) -> MemoryCheckpointFacts:
        # Preserve all top-level keys for native schema admission, while
        # leaving other owners' potentially large payloads completely opaque.
        header = {key: value if key in ("context_epoch", "compaction_receipts", "background_handoff_ids") else None
                  for key, value in payload.items()}
        raw, field, epoch, background, rows = self._module.decode_memory_checkpoint_metadata(_pack_native(header))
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
        if code is not MetadataCode.OK:
            raise ValueError("memory runtime snapshot metadata is invalid")
        return MemoryCheckpointFacts(epoch, {row[0]: CompactionReceipt(*row) for row in rows},
                                     frozenset(background))
