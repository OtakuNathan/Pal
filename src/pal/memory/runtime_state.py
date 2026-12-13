from __future__ import annotations
from contextlib import contextmanager
from contextvars import ContextVar

from pal.llm.compaction import is_native_window

from dataclasses import asdict, dataclass, replace
from typing import Any, Mapping
from collections.abc import MutableMapping
from uuid import uuid4

from pal.foundation import HeatLevel, HeatState
from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, ReasoningPartIR
from pal.llm.serde import message_from_payload, message_to_payload
from pal.llm.replay_acceptance import is_legacy_uncommitted_reasoning
from pal.memory.contracts import CompactionReceipt, L2Entry
from pal.memory.history_contracts import CutPosition
from pal.memory.history_root import HistoryRoot
from pal.memory.native_checkpoint_metadata import MemoryCheckpointFacts, NativeMemoryCheckpointMetadata
from pal.memory.metadata_state import MemoryMetadataState, NativeMemoryMetadataState
from pal.memory.role_recall_ledger import RoleRecallLedger, PortableRoleRecallLedger
from pal.memory.persistence.contracts import NativeRecoveryHistory, HistoryCursor, NativeHistoryCapture, NativeArchiveRows, NativeArchiveCapture, NativeResetArchiveCapture, MemoryMetadataInput
from pal.memory.persistence.journal_wire import unpack_complete_history
from pal.memory.service import MemoryService
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore, _repair_replay, retain_assistant_drafts
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
from pal.shared.json_values import thaw_json


MEMORY_RUNTIME_STATE_SCHEMA_VERSION = "6"

_RECEIPT_FIELDS = (
    "op_id", "status", "epoch_before", "epoch_after", "summary_source_id",
    "source_stamp", "successor_turn_id", "successor_revision",
    "removed_turn_ids", "removed_result_refs", "cleanup_status", "created_at",
)


def _receipt_to_payload(receipt: CompactionReceipt) -> dict[str, Any]:
    return {
        "op_id": receipt.op_id,
        "status": receipt.status,
        "epoch_before": receipt.epoch_before,
        "epoch_after": receipt.epoch_after,
        "summary_source_id": receipt.summary_source_id,
        "source_stamp": receipt.source_stamp,
        "successor_turn_id": receipt.successor_turn_id,
        "successor_revision": receipt.successor_revision,
        "removed_turn_ids": list(receipt.removed_turn_ids),
        "removed_result_refs": list(receipt.removed_result_refs),
        "cleanup_status": receipt.cleanup_status,
        "created_at": receipt.created_at,
    }


def _receipt_from_payload(value: Mapping[str, Any]) -> CompactionReceipt:
    item = dict(value)
    if extras := sorted(set(item) - set(_RECEIPT_FIELDS)):
        raise ValueError(f"compaction receipt has unknown fields: {extras}")
    op_id = str(item.get("op_id") or "").strip()
    status = str(item.get("status") or "").strip()
    stamp = str(item.get("source_stamp") or "").strip()
    if not op_id or not status or not stamp:
        raise ValueError("compaction receipt is missing required identity fields")
    integers: dict[str, int] = {}
    for key in ("epoch_before", "epoch_after", "successor_revision"):
        raw = item.get(key)
        if isinstance(raw, bool) or not isinstance(raw, int) or raw < 0:
            raise ValueError(f"compaction receipt field {key} is invalid")
        integers[key] = raw
    for key in ("removed_turn_ids", "removed_result_refs"):
        raw = item.get(key)
        if not isinstance(raw, list) or any(not isinstance(x, str) for x in raw):
            raise ValueError(f"compaction receipt field {key} is invalid")
    cleanup = str(item.get("cleanup_status") or "ok")
    if cleanup not in {"ok", "pending"}:
        raise ValueError("compaction receipt cleanup_status is invalid")
    return CompactionReceipt(
        op_id=op_id,
        status=status,
        epoch_before=integers["epoch_before"],
        epoch_after=integers["epoch_after"],
        summary_source_id=str(item.get("summary_source_id") or ""),
        source_stamp=stamp,
        successor_turn_id=str(item.get("successor_turn_id") or ""),
        successor_revision=integers["successor_revision"],
        removed_turn_ids=tuple(str(x) for x in item["removed_turn_ids"]),
        removed_result_refs=tuple(str(x) for x in item["removed_result_refs"]),
        cleanup_status=cleanup,
        created_at=str(item.get("created_at") or ""),
    )


def _portable_checkpoint_metadata(value: dict[str, Any]) -> tuple[int, dict[str, CompactionReceipt], frozenset[str]]:
    allowed_fields = {
        "l1_turns",
        "l2_entries",
        "l2_top_of_mind_refs",
        "l2_heat",
        "role_recall_refs",
        "context_epoch",
        "compaction_receipts",
        "background_handoff_ids",
        "history_root",
    }
    if extras := sorted(set(value) - allowed_fields):
        raise ValueError(
            f"memory runtime snapshot has unknown fields: {extras}"
        )
    # R04/R05: a present-but-invalid epoch/receipt fails closed; a
    # genuinely old snapshot without these fields migrates explicitly.
    raw_epoch = value.get("context_epoch")
    if raw_epoch is None:
        context_epoch = 0
    elif isinstance(raw_epoch, bool) or not isinstance(raw_epoch, int) or raw_epoch < 0:
        raise ValueError("memory runtime snapshot context_epoch is invalid")
    else:
        context_epoch = raw_epoch
    receipts: dict[str, CompactionReceipt] = {}
    background_ids = value.get("background_handoff_ids", [])
    if not isinstance(background_ids, list) or any(not isinstance(item, str) or not item for item in background_ids):
        raise ValueError("memory runtime snapshot background_handoff_ids is invalid")
    raw_receipts = value.get("compaction_receipts")
    if raw_receipts is None:
        raw_receipts = {}
    if not isinstance(raw_receipts, Mapping):
        raise ValueError(
            "memory runtime snapshot compaction_receipts is invalid"
        )
    for key, raw in raw_receipts.items():
        if not isinstance(raw, Mapping):
            raise ValueError(
                "memory runtime snapshot contains an invalid compaction receipt"
            )
        receipt = _receipt_from_payload(raw)
        if receipt.op_id != str(key):
            raise ValueError(
                "memory runtime snapshot receipt identity mismatch"
            )
        receipts[receipt.op_id] = receipt
    return context_epoch, receipts, frozenset(background_ids)


def _portable_checkpoint_projection(value: dict[str, Any], *, role_owner: RoleRecallLedger | None) -> tuple[
    dict[str, L2Entry], tuple[str, ...], dict[str, HeatState], MutableMapping[str, str],
]:
    entries: dict[str, L2Entry] = {}
    for raw in list(value.get("l2_entries") or ()):
        if not isinstance(raw, Mapping):
            raise ValueError("memory runtime snapshot contains an invalid L2 entry")
        entry = _entry_from_payload(dict(raw))
        if not entry.entry_id or entry.entry_id in entries:
            raise ValueError(
                "memory runtime snapshot contains a duplicate/empty L2 entry"
            )
        entries[entry.entry_id] = entry
    top_of_mind_refs = tuple(
        str(item) for item in list(value.get("l2_top_of_mind_refs") or ())
    )
    if len(set(top_of_mind_refs)) != len(top_of_mind_refs) or any(
        not item or item not in entries for item in top_of_mind_refs
    ):
        raise ValueError(
            "memory runtime snapshot contains invalid top-of-mind references"
        )
    heat: dict[str, HeatState] = {}
    for key, raw in dict(value.get("l2_heat") or {}).items():
        if not isinstance(raw, Mapping) or str(key) not in entries:
            raise ValueError(
                "memory runtime snapshot contains invalid heat state"
            )
        item = dict(raw)
        if str(item.get("key") or key) != str(key):
            raise ValueError(
                "memory runtime snapshot heat identity mismatch"
            )
        heat[str(key)] = HeatState(
            key=str(item.get("key") or key),
            heat_level=HeatLevel(str(item.get("heat_level") or "dormant")),
            hot_ttl=max(0, int(item.get("hot_ttl") or 0)),
            ghost_ttl=max(0, int(item.get("ghost_ttl") or 0)),
            renewal_count=max(0, int(item.get("renewal_count") or 0)),
        )
    role_refs: MutableMapping[str, str] = {}
    if "role_recall_refs" in value:
        if role_owner is not None:
            role_refs = role_owner.with_snapshot(value["role_recall_refs"])
        else:
            role_refs = PortableRoleRecallLedger().with_snapshot(value["role_recall_refs"]).snapshot()
    elif role_owner is not None:
        # Explicit legacy migration from the old projected-entry ledger.
        role_refs = role_owner.with_snapshot({key: entry.source_ref for key, entry in entries.items()
                                              if entry.source_ref.startswith(("fact:", "case:"))})
    return entries, top_of_mind_refs, heat, role_refs


@dataclass(frozen=True)
class _PreparedMemoryState:
    turns: L1TurnStore
    conversation_turns: frozenset[str]
    entries: dict[str, L2Entry]
    top_of_mind_refs: tuple[str, ...]
    heat: dict[str, HeatState]
    role_refs: MutableMapping[str, str]
    metadata_state: MemoryMetadataState
    # Fully prepared detached cut owner bound to the candidate table.
    history_root: HistoryRoot

    @property
    def context_epoch(self) -> int:
        return self.metadata_state.epoch

    @property
    def compaction_receipts(self) -> dict[str, CompactionReceipt]:
        return self.metadata_state.snapshot().compaction_receipts

    @property
    def background_handoff_ids(self) -> frozenset[str]:
        return self.metadata_state.snapshot().background_handoff_ids


@dataclass
class MemoryRuntimeStatePort:
    service: MemoryService
    module_id: str = "memory"
    schema_version: str = MEMORY_RUNTIME_STATE_SCHEMA_VERSION
    readable_schema_versions = ("1", "2", "3", "4", "5", "6")
    state_order: int = 100
    native_checkpoint_metadata: NativeMemoryCheckpointMetadata | None = None

    def __post_init__(self) -> None:
        if (self.native_checkpoint_metadata is not None and self.native_checkpoint_metadata.retires_legacy_projection
                and (self.service.l2_store is not None or self.service.role_recall_refs is not None)):
            raise ValueError("retired checkpoint projection requires a resident without L2 or a role ledger")

    def finish_restore_state(self, ports) -> None:
        """This owner has no deferred links after all prepared states install."""

    def snapshot_state(self) -> Mapping[str, Any]:
        capture = self.service.l1_store.turns.capture_complete_native_history()
        if capture is not None:
            return self._snapshot_shell(unpack_complete_history(capture))
        return self._snapshot_shell([
            {
                "turn_id": turn.turn_id,
                "state": turn.state.value,
                "revision": turn.revision,
                "metadata": thaw_json(turn.metadata),
                "messages": [message_to_payload(message) for message in turn.messages],
            }
            for turn in self.service.l1_store.turns.turns
        ])

    def snapshot_archive_state(self) -> tuple[Mapping[str, Any], NativeArchiveRows | None]:
        capture = self.service.l1_store.turns.capture_native_archive()
        if capture is None:
            return self.snapshot_state(), None
        return self._snapshot_shell(unpack_complete_history(capture.history)), capture.archive

    def snapshot_reset_archive_state(self, operation: str, timezone: str) -> tuple[Mapping[str, Any], NativeResetArchiveCapture | None]:
        incarnation = self.service.history_root.owner_state()["incarnation"]
        capture = self.service.l1_store.turns.capture_native_reset_archive((operation, incarnation, timezone))
        if capture is None:
            return self.snapshot_state(), None
        # Keep the complete native recovery receipt detached. Normal reset
        # never reconstructs the old L1; rollback alone may materialize it.
        payload = self._snapshot_shell([])
        if payload["history_root"]["incarnation"] != capture.incarnation or capture.incarnation != incarnation:
            raise RuntimeError("native reset archive capture changed history incarnation")
        return payload, capture

    def snapshot_native_history(self, prior: HistoryCursor) -> tuple[Mapping[str, Any], NativeHistoryCapture]:
        capture = self.service.l1_store.turns.checkpoint_native(prior)
        metadata = self._native_metadata_query()
        if metadata is not None:
            capture = replace(capture, memory_metadata=metadata)
        return self._snapshot_shell([], detached_metadata=metadata is not None), capture

    def snapshot_native_archive_state(self, prior: HistoryCursor) -> tuple[Mapping[str, Any], NativeArchiveCapture]:
        capture = self.service.l1_store.turns.capture_native_archive(prior, identities_only=True)
        if capture is None:
            raise RuntimeError("native archive checkpoint requires the native L1 owner")
        # The existing journal consumes its revision-bound history directly.
        # Archive reconciliation uses detached rows/index from that capture.
        metadata = self._native_metadata_query()
        if metadata is not None:
            capture = replace(capture, history=replace(capture.history, memory_metadata=metadata))
        return self._snapshot_shell([], detached_metadata=metadata is not None), capture

    def _native_metadata_query(self) -> MemoryMetadataInput | None:
        if self.native_checkpoint_metadata is None:
            return None
        owner = self.service.metadata_state
        root = self.service.history_checkpoint_facts_if_attached()
        if isinstance(owner, NativeMemoryMetadataState):
            return owner.capture_checkpoint(root)
        facts = owner.snapshot()
        return self.native_checkpoint_metadata.write_query(
            facts.context_epoch, facts.background_handoff_ids,
            facts.compaction_receipts.values(), root)

    def _snapshot_shell(self, turns: list[dict[str, Any]], *, detached_metadata: bool = False) -> Mapping[str, Any]:
        store = self.service.l2_store
        projection = {} if store is None else {
            "l2_entries": [_entry_to_payload(entry) for entry in store.items.values()],
            "l2_top_of_mind_refs": list(store.top_of_mind_refs),
            "l2_heat": {
                key: {
                    "key": state.key,
                    "heat_level": state.heat_level.value,
                    "hot_ttl": state.hot_ttl,
                    "ghost_ttl": state.ghost_ttl,
                    "renewal_count": state.renewal_count,
                }
                for key, state in store.heat_registry.items()
            },
        }
        if detached_metadata:
            metadata = {}
        elif self.native_checkpoint_metadata is not None:
            query = self._native_metadata_query()
            assert query is not None
            metadata = self.native_checkpoint_metadata.encode_payload(query)
        else:
            metadata = {
                "context_epoch": int(self.service.context_epoch or 0),
                "background_handoff_ids": sorted(self.service.background_handoff_ids),
                "compaction_receipts": {
                    receipt.op_id: _receipt_to_payload(receipt)
                    for receipt in self.service.compaction_receipts.values()
                },
                "history_root": self.service.history_owner_state_if_attached(),
            }
        ledger = self.service.role_recall_ledger
        return {
            "l1_turns": turns,
            **projection,
            **({"role_recall_refs": ledger.snapshot()} if ledger is not None else {}),
            **metadata,
        }

    def prepare_restore_state(self, payload: Mapping[str, Any]) -> _PreparedMemoryState:
        return self._prepare_restore_state(payload)

    def prepare_restore_detached_history(self, payload: Mapping[str, Any], history: NativeRecoveryHistory) -> _PreparedMemoryState:
        if "l1_turns" in payload or "history_root" in payload or _expected_pending.get() is not None:
            raise ValueError("detached recovery history is not a parked or duplicate payload")
        return self._prepare_restore_state(payload, history)

    def _prepare_restore_state(self, payload: Mapping[str, Any], history: NativeRecoveryHistory | None = None) -> _PreparedMemoryState:
        value = dict(payload)
        owner = self.service.metadata_state
        codec = self.native_checkpoint_metadata
        if history is not None and history.memory_metadata is not None:
            if (codec is None or not codec.retires_legacy_projection or not isinstance(owner, NativeMemoryMetadataState)
                    or value):
                raise ValueError("detached recovery requires the exact native memory metadata owner")
            metadata_state = owner.prepare_detached_checkpoint(codec, history.memory_metadata)
        elif codec is not None and isinstance(owner, NativeMemoryMetadataState):
            metadata_state = owner.prepare_checkpoint(codec, value)
        elif self.native_checkpoint_metadata is not None:
            metadata_state = owner.with_snapshot(self.native_checkpoint_metadata.decode(value))
        else:
            context_epoch, receipts, background_ids = _portable_checkpoint_metadata(value)
            metadata_state = owner.with_snapshot(MemoryCheckpointFacts(context_epoch, receipts, background_ids))
        original_turns = value.get("l1_turns", [])
        if not isinstance(original_turns, list):
            raise ValueError("memory runtime snapshot l1_turns must be a list")
        if any(not isinstance(raw, Mapping) for raw in original_turns):
            raise ValueError("memory runtime snapshot contains an invalid L1 turn")
        # Only the ordinary detached recovery record import uses the new
        # native converter. The separately authenticated parked-cursor
        # contract is unchanged; never infer that authorization from data.
        turns = self.service.l1_store.turns.new_like()
        native_snapshot = (turns.restore_cold_recovery(history)
                           if history is not None else
                           turns.restore_cold_snapshot(original_turns, value.get("history_root"))
                           if _expected_pending.get() is None else None)
        if native_snapshot is not None:
            native_conversation, _ = native_snapshot
            conversation_turns = set() if turns.conversation_stamps_owned else set(native_conversation)
        else:
            restored_turns: list[L1TurnIR] = []
            turn_ids: set[str] = set()
            conversation_turns = set()
            for raw in original_turns:
                turn = _turn_from_payload(dict(raw))
                if not turn.turn_id or turn.turn_id in turn_ids:
                    raise ValueError("memory runtime snapshot contains a duplicate/empty L1 turn")
                turn_ids.add(turn.turn_id)
                restored_turns.append(turn)
                if not turns.conversation_stamps_owned and turn.metadata.get("conversation_tracking"):
                    conversation_turns.add(turn.turn_id)
            turns.replace_all(restored_turns)
        if self.native_checkpoint_metadata is not None and self.native_checkpoint_metadata.retires_legacy_projection:
            # The native checkpoint codec already checked the retired
            # projection. The resident has no L2 or role ledger to install.
            entries, top_of_mind_refs, heat, role_refs = {}, (), {}, {}
        else:
            entries, top_of_mind_refs, heat, role_refs = _portable_checkpoint_projection(
                value, role_owner=self.service.role_recall_ledger)
        if native_snapshot is None:
            stamp = _prepared_history_root(value.get("history_root"), turns, original_turns=original_turns)
        else:
            native_stamp = native_snapshot[1]
            stamp = _detached_root_stamp(native_stamp) if native_stamp is not None else None
        root = HistoryRoot(store=turns, owner_factory=self.service.history_owner_factory)
        if stamp is not None:
            incarnation, cut, left_generation = stamp
            root.restore_owner_state(incarnation=incarnation, cut=CutPosition(**cut),
                                     left_generation=left_generation)
        else:
            # Explicit migration of a payload without a saved cut: closed
            # imported turns form the initial compressible history.
            root.promote()
        return _PreparedMemoryState(
            turns=turns,
            conversation_turns=frozenset(conversation_turns),
            entries=entries,
            top_of_mind_refs=top_of_mind_refs,
            heat=heat, role_refs=role_refs,
            metadata_state=metadata_state,
            history_root=root,
        )

    def install_prepared_state(self, prepared: _PreparedMemoryState) -> None:
        # Prepare the facade containers before changing any live reference.
        # The detached table, metadata and cut owner have already succeeded;
        # no potentially refusing owner operation belongs in publication.
        conversation_turns = set(prepared.conversation_turns)
        top_of_mind_refs = list(prepared.top_of_mind_refs)
        store = self.service.l2_store
        self.service.l1_store.turns = prepared.turns
        self.service._history_root = prepared.history_root
        self.service._conversation_turns = conversation_turns
        self.service._conversation_times.clear()
        if store is not None:
            store.items = prepared.entries
            store.top_of_mind_refs = top_of_mind_refs
            store.heat_registry = prepared.heat
        if self.service.role_recall_refs is not None:
            self.service.role_recall_refs = prepared.role_refs
        self.service.metadata_state = prepared.metadata_state

    def reset_state(self, reason: str) -> None:
        _ = reason
        self.service.soft_reset()


def _detached_root_stamp(native: tuple[str, str, int, int, int, int]) -> tuple[str, dict[str, int | str], int]:
    identity, restored_cut, whole, intra, revision, generation = native
    return identity, {"turn_count": whole, "intra_messages": intra, "revision": revision, "cut_id": restored_cut}, generation


def _prepared_history_root(
    raw: Any, turns: L1TurnStore, *, original_turns: list[Mapping[str, Any]],
) -> tuple[str, dict[str, int | str], int] | None:
    """Validate the persisted owner state against the prepared turns (H02).

    ``None`` (explicit migration) is returned only for payloads that
    predate two-segment authority or services that never attached a root;
    anything present must be complete and must fit the restored history,
    so a corrupted snapshot fails closed here — before any install.
    """

    if raw is None:
        return None
    native = turns.prepare_restored_root(original_turns, raw)
    if native is not None:
        return _detached_root_stamp(native)
    if not isinstance(raw, Mapping):
        raise ValueError("memory runtime snapshot history_root is invalid")
    value = dict(raw)
    allowed = {"incarnation", "left_generation", "cut", "abandoned_run"}
    if extras := sorted(set(value) - allowed):
        raise ValueError(
            f"memory runtime snapshot history_root has unknown fields: {extras}"
        )
    incarnation = str(value.get("incarnation") or "").strip()
    if not incarnation:
        raise ValueError("memory runtime snapshot history_root has no incarnation")
    raw_generation = value.get("left_generation")
    if (
        isinstance(raw_generation, bool)
        or not isinstance(raw_generation, int)
        or raw_generation < 0
    ):
        raise ValueError(
            "memory runtime snapshot history_root left_generation is invalid"
        )
    raw_cut = value.get("cut")
    if not isinstance(raw_cut, Mapping):
        raise ValueError("memory runtime snapshot history_root has no cut")
    cut = dict(raw_cut)
    cut_allowed = {"turn_count", "intra_messages", "revision", "cut_id"}
    if extras := sorted(set(cut) - cut_allowed):
        raise ValueError(
            f"memory runtime snapshot history_root cut has unknown fields: {extras}"
        )
    counters: dict[str, int] = {}
    for key in ("turn_count", "intra_messages", "revision"):
        item = cut.get(key)
        if isinstance(item, bool) or not isinstance(item, int) or item < 0:
            raise ValueError(
                f"memory runtime snapshot history_root cut {key} is invalid"
            )
        counters[key] = item
    cut_id = str(cut.get("cut_id") or "").strip()
    if not cut_id:
        raise ValueError("memory runtime snapshot history_root cut has no cut_id")
    # The abandoned_run record is diagnostics only (a live run at save time
    # is abandoned; the restored process starts with a free lane).  Accept
    # None or an object with a run_id; reject anything else structurally.
    abandoned = value.get("abandoned_run")
    if abandoned is not None and (
        not isinstance(abandoned, Mapping)
        or not str(abandoned.get("run_id") or "").strip()
    ):
        raise ValueError(
            "memory runtime snapshot history_root abandoned_run is invalid"
        )
    turn_total = len(original_turns)
    if counters["turn_count"] > turn_total:
        raise ValueError(
            "memory runtime snapshot history_root cut exceeds the restored turns"
        )
    if counters["intra_messages"]:
        if counters["turn_count"] >= turn_total:
            raise ValueError(
                "memory runtime snapshot history_root intra cut has no boundary turn"
            )
        original_messages = original_turns[counters["turn_count"]]["messages"]
        if counters["intra_messages"] > len(original_messages):
            raise ValueError(
                "memory runtime snapshot history_root intra cut splits "
                "messages that never existed"
            )
    # Validate the saved cut against original message positions first,
    # then translate it by identity after recovery removed draft records.
    # Repaired LEFT gets a new generation; clean prefixes remain identical.
    changed_left = False
    frozen_count = counters["turn_count"] + bool(counters["intra_messages"])
    frozen_turns = turns.read_range(0, frozen_count)[1] if frozen_count else ()
    for index, turn in enumerate(frozen_turns):
        frozen = (len(original_turns[index]["messages"]) if index < counters["turn_count"]
                  else counters["intra_messages"])
        if not frozen:
            continue
        original_prefix = original_turns[index]["messages"][:frozen]
        frozen_ids = {message["message_id"] for message in original_prefix}
        restored_prefix = [message_to_payload(message) for message in turn.messages
                           if message.message_id in frozen_ids]
        changed_left = changed_left or restored_prefix != original_prefix
        if index == counters["turn_count"]:
            counters["intra_messages"] = len(restored_prefix)
    if changed_left:
        raw_generation += 1
        counters["revision"] += 1
        cut_id = "recovery-" + uuid4().hex
    return (
        incarnation,
        {
            "turn_count": counters["turn_count"],
            "intra_messages": counters["intra_messages"],
            "revision": counters["revision"],
            "cut_id": cut_id,
        },
        raw_generation,
    )


# Only the caller restoring an authenticated parked cursor may authorize
# open calls. Ordinary crash snapshots retain their conservative normalization.
_expected_pending: ContextVar[tuple[str, frozenset[str]] | None] = ContextVar("restoring_tool_calls", default=None)


@contextmanager
def restore_pending_tool_calls(turn_id: str, call_ids: tuple[str, ...]):
    token = _expected_pending.set((turn_id, frozenset(call_ids)))
    try:
        yield
    finally:
        _expected_pending.reset(token)


def _turn_from_payload(value: Mapping[str, Any]) -> L1TurnIR:
    allowed_fields = {"turn_id", "state", "revision", "metadata", "messages"}
    if extras := sorted(set(value) - allowed_fields):
        raise ValueError(f"runtime L1 turn has unknown fields: {extras}")
    raw_messages = value.get("messages")
    if not isinstance(raw_messages, list):
        raise ValueError("runtime L1 turn messages must be a list")
    if any(not isinstance(item, Mapping) for item in raw_messages):
        raise ValueError("runtime L1 turn contains an invalid message")
    messages = tuple(message_from_payload(item) for item in raw_messages)
    requested_state = L1TurnState(str(value.get("state") or "active"))
    expected = _expected_pending.get()
    if expected and expected[0] == value["turn_id"]:
        turn = L1TurnIR(str(value["turn_id"]), messages, requested_state,
                        int(value["revision"]), dict(value.get("metadata") or {}))
        if (turn.state != L1TurnState.ACTIVE or turn.pending_call_ids != expected[1]
                or any(m.state == MessageState.IN_PROGRESS for m in messages)):
            raise ValueError("parked tool cursor disagrees with active L1 turn")
        return turn
    drafts = tuple(message for message in messages if message.role == MessageRole.ASSISTANT and (
        message.state == MessageState.IN_PROGRESS
        or (requested_state in {L1TurnState.INTERRUPTED, L1TurnState.ABORTED}
            and is_legacy_uncommitted_reasoning(message))))
    draft_ids = {message.message_id for message in drafts}
    # Tool execution starts only after response acceptance. A snapshot that
    # claims a consumed call from an unaccepted response is contradictory.
    draft_calls = {call.call_id for message in drafts for call in message.tool_calls}
    if any(isinstance(part, ToolResultIR) and part.call_id in draft_calls
           for message in messages for part in message.parts):
        raise ValueError("unaccepted runtime response has consumed tool calls")
    normalized, repaired = _normalize_tool_protocol(tuple(m for m in messages if m.message_id not in draft_ids))
    repaired = repaired or bool(drafts)
    state = (
        requested_state
        if not repaired
        else L1TurnState.INTERRUPTED
    )
    if state != L1TurnState.ACTIVE:
        normalized = _normalize_closed_turn_projection(normalized)
    raw_metadata = value.get("metadata") or {}
    if not isinstance(raw_metadata, Mapping):
        raise ValueError("runtime L1 turn metadata must be an object")
    metadata = retain_assistant_drafts(raw_metadata, drafts)
    if repaired:
        metadata["interrupt_reason"] = "runtime snapshot protocol normalization"
    return L1TurnIR(
        turn_id=str(value.get("turn_id") or ""),
        state=state,
        revision=max(0, int(value.get("revision") or 0)),
        metadata=metadata,
        messages=normalized,
    )


def _normalize_closed_turn_projection(
    messages: tuple[LLMMessageIR, ...],
) -> tuple[LLMMessageIR, ...]:
    """Restore closure without changing any accepted continuation content."""
    return tuple(replace(message, state=MessageState.COMPLETE) for message in messages)


def _normalize_tool_protocol(
    messages: tuple[LLMMessageIR, ...],
) -> tuple[tuple[LLMMessageIR, ...], bool]:
    call_counts: dict[str, int] = {}
    result_counts: dict[str, int] = {}
    for message in messages:
        for part in message.parts:
            if isinstance(part, ToolCallIR):
                call_counts[part.call_id] = call_counts.get(part.call_id, 0) + 1
            elif isinstance(part, ToolResultIR):
                result_counts[part.call_id] = result_counts.get(part.call_id, 0) + 1
    valid = {
        call_id
        for call_id, count in call_counts.items()
        if count == 1 and result_counts.get(call_id) == 1
    }
    repaired = any(count != 1 or result_counts.get(call_id) != 1 for call_id, count in call_counts.items())
    repaired = repaired or any(call_counts.get(call_id) != 1 or count != 1 for call_id, count in result_counts.items())
    normalized: list[LLMMessageIR] = []
    for message in messages:
        parts = tuple(
            part
            for part in message.parts
            if not isinstance(part, (ToolCallIR, ToolResultIR)) or part.call_id in valid
        )
        changed = parts != message.parts
        if message.state == MessageState.IN_PROGRESS:
            changed = True
            parts = tuple(
                part for part in parts if not isinstance(part, ReasoningPartIR)
            )
        if not parts and not is_native_window(message) and message.role in {MessageRole.ASSISTANT, MessageRole.TOOL}:
            repaired = repaired or changed
            continue
        normalized.append(
            replace(
                message,
                parts=parts,
                state=MessageState.COMPLETE,
                # Protocol content changed during restore normalization: the
                # wire replay envelope still carries the removed/modified
                # protocol items, and same-endpoint encoders prefer replay
                # over parts, which would smuggle dangling calls back onto
                # the wire. Repair only revoked calls in native replay;
                # retain accepted reasoning and original source evidence.
                replay=(
                    _repair_replay(message.replay, parts) if changed else message.replay
                ),
            )
            if changed
            else message
        )
        repaired = repaired or changed
    return tuple(normalized), repaired


def _entry_to_payload(entry: L2Entry) -> dict[str, Any]:
    value = asdict(entry)
    value.pop("heat_state", None)
    return value


def _entry_from_payload(value: Mapping[str, Any]) -> L2Entry:
    return L2Entry(
        entry_id=str(value.get("entry_id") or ""),
        kind=str(value.get("kind") or "memory"),
        scope=str(value.get("scope") or "task"),
        title=str(value.get("title") or ""),
        summary=str(value.get("summary") or ""),
        task_id=str(value["task_id"]) if value.get("task_id") is not None else None,
        source_kind=str(value.get("source_kind") or "l3_recall"),
        source_ref=str(value.get("source_ref") or ""),
        candidate_state=str(value.get("candidate_state") or "stable"),
        touched_at=str(value.get("touched_at") or ""),
        rendered=str(value.get("rendered") or ""),
        search_text=str(value.get("search_text") or ""),
        canonical_key=str(value["canonical_key"]) if value.get("canonical_key") is not None else None,
        dedupe_fingerprint=str(value["dedupe_fingerprint"]) if value.get("dedupe_fingerprint") is not None else None,
        payload=dict(value.get("payload") or {}),
    )
