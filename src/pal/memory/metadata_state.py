"""Passive memory ledger ownership, independent of any operation dispatch."""
from __future__ import annotations

from collections.abc import Callable, Iterable, ItemsView, Iterator, Mapping, MutableMapping, MutableSet, ValuesView
from dataclasses import dataclass, field
from enum import IntEnum
from typing import TYPE_CHECKING, Any, Protocol, cast

if TYPE_CHECKING:
    from _typeshed import SupportsKeysAndGetItem

from pal.foundation.native_contracts import bind_native_factory
from pal.memory.contracts import CompactionReceipt, HandoffIds
from pal.memory.native_checkpoint_metadata import (
    MemoryCheckpointFacts, MetadataCode, MetadataReceipt, NativeMemoryCheckpointMetadata,
)
from pal.memory.history_contracts import HistoryCheckpointFacts
from pal.memory.persistence.contracts import MemoryMetadataWrite, NativeMemoryMetadataCapture


class MemoryMetadataState(Protocol):
    @property
    def epoch(self) -> int: ...
    @epoch.setter
    def epoch(self, value: int) -> None: ...
    @property
    def receipts(self) -> MutableMapping[str, CompactionReceipt]: ...
    @property
    def handoffs(self) -> HandoffIds: ...
    def set_receipts(self, value: Mapping[str, CompactionReceipt]) -> None: ...
    def set_handoffs(self, value: Iterable[str]) -> None: ...
    def snapshot(self) -> MemoryCheckpointFacts: ...
    def with_snapshot(self, value: MemoryCheckpointFacts) -> MemoryMetadataState: ...


@dataclass
class PortableMemoryMetadataState:
    epoch: int = 0
    receipts: dict[str, CompactionReceipt] = field(default_factory=dict)
    handoffs: set[str] = field(default_factory=set)

    def set_receipts(self, value: Mapping[str, CompactionReceipt]) -> None:
        self.receipts = dict(value)

    def set_handoffs(self, value: Iterable[str]) -> None:
        self.handoffs = set(value)

    def snapshot(self) -> MemoryCheckpointFacts:
        return MemoryCheckpointFacts(self.epoch, dict(self.receipts), frozenset(self.handoffs))

    def with_snapshot(self, value: MemoryCheckpointFacts) -> MemoryMetadataState:
        return PortableMemoryMetadataState(value.context_epoch, dict(value.compaction_receipts),
                                           set(value.background_handoff_ids))


class MetadataOwnerBinding(Protocol):
    def read(self) -> MetadataReceipt: ...
    def replace(self, value: MemoryMetadataWrite) -> MetadataReceipt: ...
    def apply(self, command: tuple[int, MemoryMetadataWrite, str]) -> MetadataReceipt: ...
    def capture(self, root: HistoryCheckpointFacts | None) -> tuple[int, str, object | None, str | None]: ...
    def restore(self, value: bytes) -> MetadataReceipt: ...
    def restore_retired(self, value: bytes) -> MetadataReceipt: ...
    def restore_detached(self, value: bytes) -> MetadataReceipt: ...


class MetadataOwnerModule(Protocol):
    PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED: int
    def MemoryMetadataOwner(self, version: int) -> MetadataOwnerBinding: ...


MetadataFactory = Callable[[int], MetadataOwnerBinding]


def _bind_metadata_factory(module: object) -> MetadataFactory:
    native = cast(MetadataOwnerModule, module)
    return bind_native_factory(lambda: ((native.PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED,), native.MemoryMetadataOwner),
                               (5,), "native memory metadata owner contract unavailable")


class MutationKind(IntEnum):
    EPOCH = 1
    REPLACE_RECEIPTS = 2
    MERGE_RECEIPTS = 3
    ERASE_RECEIPT = 4
    REPLACE_BACKGROUND = 5
    UNION_BACKGROUND = 6
    SUBTRACT_BACKGROUND = 7


class NativeMemoryMetadataState:
    """The native cell owns the values; all Python reads are detached DTOs."""

    def __init__(self, module: object, *, _factory: MetadataFactory | None = None) -> None:
        self._factory = _bind_metadata_factory(module) if _factory is None else _factory
        self._owner = self._factory(1)

    def _candidate(self) -> NativeMemoryMetadataState:
        # The admitted constructor is retained across restore/copy, not
        # looked up again from a mutable module declaration.
        return NativeMemoryMetadataState(None, _factory=self._factory)

    @staticmethod
    def _check(receipt: MetadataReceipt) -> None:
        code, field, _, _, _ = receipt
        if code != 0:
            raise ValueError(f"native memory metadata refused ({code}, {field})")

    def snapshot(self) -> MemoryCheckpointFacts:
        receipt = self._owner.read()
        self._check(receipt)
        _, _, epoch, ids, records = receipt
        return MemoryCheckpointFacts(epoch, {row[0]: CompactionReceipt(*row) for row in records}, frozenset(ids))

    def _replace(self, facts: MemoryCheckpointFacts) -> None:
        if any(identity != record.op_id for identity, record in facts.compaction_receipts.items()):
            raise ValueError("memory metadata receipt identity mismatch")
        query = NativeMemoryCheckpointMetadata.write_query(
            facts.context_epoch, facts.background_handoff_ids, facts.compaction_receipts.values())
        self._check(self._owner.replace(query))

    def _mutate(self, kind: MutationKind, *, epoch: int = 0,
                ids: Iterable[str] = (), records: Mapping[str, CompactionReceipt] | None = None,
                identity: str = "") -> None:
        incoming = {} if records is None else records
        if any(key != record.op_id for key, record in incoming.items()):
            raise ValueError("memory metadata receipt identity mismatch")
        query = NativeMemoryCheckpointMetadata.write_query(epoch, ids, incoming.values())
        reply = self._owner.apply((int(kind), query, identity))
        if reply[0] == MetadataCode.MISSING_RECEIPT:
            raise KeyError(identity)
        self._check(reply)

    def capture_checkpoint(self, root: HistoryCheckpointFacts | None) -> NativeMemoryMetadataCapture:
        code, field, pin, incarnation = self._owner.capture(root)
        if code != 0 or pin is None:
            raise ValueError(f"native memory metadata capture refused ({code}, {field})")
        if incarnation != (root[0][0] if root is not None else None):
            raise ValueError("native memory metadata capture changed history incarnation")
        return NativeMemoryMetadataCapture(pin, incarnation)

    def prepare_checkpoint(self, codec: NativeMemoryCheckpointMetadata, payload: Mapping[str, Any]) -> NativeMemoryMetadataState:
        return self.prepare_checkpoint_wire(codec, codec.encode_header(payload))

    def prepare_checkpoint_wire(self, codec: NativeMemoryCheckpointMetadata, payload: bytes) -> NativeMemoryMetadataState:
        candidate = self._candidate()
        command = candidate._owner.restore_retired if codec.retires_legacy_projection else candidate._owner.restore
        codec.check_receipt(command(payload))
        return candidate

    def prepare_detached_checkpoint(self, codec: NativeMemoryCheckpointMetadata, payload: bytes) -> NativeMemoryMetadataState:
        if not codec.retires_legacy_projection:
            raise ValueError("detached metadata requires retired projection")
        candidate = self._candidate()
        codec.check_receipt(candidate._owner.restore_detached(payload))
        return candidate

    def with_snapshot(self, value: MemoryCheckpointFacts) -> MemoryMetadataState:
        candidate = self._candidate()
        candidate._replace(value)
        return candidate

    @property
    def epoch(self) -> int:
        return self.snapshot().context_epoch

    @epoch.setter
    def epoch(self, value: int) -> None:
        self._mutate(MutationKind.EPOCH, epoch=value)

    @property
    def receipts(self) -> MutableMapping[str, CompactionReceipt]:
        return _ReceiptMap(self)

    @property
    def handoffs(self) -> HandoffIds:
        return _HandoffSet(self)

    def set_receipts(self, value: Mapping[str, CompactionReceipt]) -> None:
        self._mutate(MutationKind.REPLACE_RECEIPTS, records=value)

    def set_handoffs(self, value: Iterable[str]) -> None:
        self._mutate(MutationKind.REPLACE_BACKGROUND, ids=frozenset(value))


class _ReceiptMap(MutableMapping[str, CompactionReceipt]):
    def __init__(self, owner: NativeMemoryMetadataState) -> None:
        self._owner = owner

    def __getitem__(self, identity: str) -> CompactionReceipt:
        return self._owner.snapshot().compaction_receipts[identity]

    def __iter__(self) -> Iterator[str]:
        return iter(self._owner.snapshot().compaction_receipts)

    def __len__(self) -> int:
        return len(self._owner.snapshot().compaction_receipts)

    def __setitem__(self, identity: str, record: CompactionReceipt) -> None:
        self._owner._mutate(MutationKind.MERGE_RECEIPTS, records={identity: record})

    def __delitem__(self, identity: str) -> None:
        self._owner._mutate(MutationKind.ERASE_RECEIPT, identity=identity)

    def update(self, other: SupportsKeysAndGetItem[str, CompactionReceipt] | Iterable[tuple[str, CompactionReceipt]] = (),
               /, **kwargs: CompactionReceipt) -> None:
        incoming: dict[str, CompactionReceipt] = {}
        incoming.update(other, **kwargs)
        self._owner._mutate(MutationKind.MERGE_RECEIPTS, records=incoming)

    def clear(self) -> None:
        self._owner.set_receipts({})

    def items(self) -> ItemsView[str, CompactionReceipt]:
        return self._owner.snapshot().compaction_receipts.items()

    def values(self) -> ValuesView[CompactionReceipt]:
        return self._owner.snapshot().compaction_receipts.values()


class _HandoffSet(MutableSet[str]):
    def __init__(self, owner: NativeMemoryMetadataState) -> None:
        self._owner = owner

    def __contains__(self, value: object) -> bool:
        return value in self._owner.snapshot().background_handoff_ids

    def __iter__(self) -> Iterator[str]:
        return iter(self._owner.snapshot().background_handoff_ids)

    def __len__(self) -> int:
        return len(self._owner.snapshot().background_handoff_ids)

    def add(self, value: str) -> None:
        self.update((value,))

    def discard(self, value: str) -> None:
        self.difference_update((value,))

    def update(self, *values: Iterable[str]) -> None:
        self._owner._mutate(MutationKind.UNION_BACKGROUND, ids=frozenset().union(*values))

    def difference_update(self, *values: Iterable[str]) -> None:
        incoming = frozenset().union(*values)
        self._owner._mutate(MutationKind.SUBTRACT_BACKGROUND,
                            ids=(value for value in incoming if isinstance(value, str)))

    def clear(self) -> None:
        self._owner.set_handoffs(())
