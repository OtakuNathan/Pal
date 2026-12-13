from __future__ import annotations

from pal.foundation.diagnostics import exception_report
from pal.foundation.native_ir_pin import NativeIRPin

from pal.shared.result_snapshot import ResultSnapshotRef

from pal.shared.tool_protocol import (
    EffectOutcome,
    ToolCallIR,
    ToolContextMessageIR,
    ToolResultIR,
    ToolSuccessHint,
)

from pal.shared.tool_protocol import new_tool_call

import hashlib
import json
import logging
from dataclasses import dataclass, field, replace
from typing import TYPE_CHECKING, Any, Callable, Mapping, Sequence
from collections.abc import Iterable, MutableMapping
from pal.memory.metadata_state import MemoryMetadataState, PortableMemoryMetadataState
from pal.memory.role_recall_ledger import RoleRecallLedger, PortableRoleRecallLedger
from pal.memory.contracts import HandoffIds

if TYPE_CHECKING:
    from pal.llm.ir import NativeControlHistory
    from pal.llm.compaction_engine import CompactionSnapshot, CompactionClockKind, CompactionCommitHooks

from pal.foundation import HeatPolicy, HeatStateMachine, utc_now
from pal.memory.compaction_candidate import CompactionCandidate
from pal.memory.backend_contracts import GenerationBindingPort
from pal.memory.contracts import (
    OpeningInput, OpeningPublishedError, RegisteredOpeningOwner, RegisteredInterjectionPrefix, StandaloneRequestSeedOwner, NativeControlHistoryOwner,
    DEFAULT_GHOST_TTL,
    DEFAULT_HOT_TTL,
    L1Store,
    L1MessageKind,
    L1CloseKind,
    L1TranscriptMessage,
    L2Entry,
    RECALL_PROMOTION_THRESHOLD,
    L2HeatLevel,
    L2HeatState,
    L2Store,
    L3CommitRequest,
    L3BatchCommitRequest,
    L3BatchCommitResult,
    L3BatchReceipt,
    L3ReviewProviderPort,
    L3CorrectRequest,
    L3DeleteRequest,
    L3MutationResult,
    L3RecallResult,
    L3ProviderPort,
    L3RetireResult,
    MAX_RENEWAL_COUNT,
    MemoryCase,
    MemoryCommitRequest,
    MemoryCommitResult,
    MemoryCompactResult,
    MemoryPack,
    MemoryPackRequest,
    MemoryServicePort,
    CompactionReceipt,
)
from pal.memory.compact import (
    SUMMARY_ENTRY_ID,
    SUMMARY_TITLE,
    flatten_l1_context,
    normalize_l1_transcript,
)
from pal.memory.providers import L3CatalogIdentity, L3PluginRegistry
from pal.memory.proposals import MemoryCandidateNormalizer, normalize_memory_candidates
from pal.memory.review_store import PortableReviewStore, ReviewStoreFactory
from pal.memory.review_state import PortableReviewStatePolicy, ReviewStatePolicy
from pal.memory.native_providers import NativeL3CatalogIdentity, NativeL3DirectoryRefusal, NativeL3PluginRegistry
from pal.memory.repository import L3ProviderSelector
from pal.memory.recall import PortableRecallPolicy, RecallPolicy
from pal.memory.tool_protocol import l1_tool_protocol_validation_error
from pal.memory.context_view import L1ContextView
from pal.memory.visibility_values import LegacyStableInstructions, PreamblePin, RoundSafetyEvidence
from pal.memory.history_contracts import HistoryCheckpointFacts, HistoryReadPort, HistoryRootPort, LeftSnapshot, CompactPhase, OpeningEffortPolicy, CutPosition
from pal.memory.history_owner import HistoryOwnerFactory
from pal.shared.json_values import thaw_json
from pal.memory.turn_storage import apply_tool_success_hint, ContextAppend, InterjectionAppend, ContextAppendKind, PromptPlanRequest, RecordDiscard, ConversationReply, CloseRecord, NativeToolPublication
from pal.memory.native_selection import NativeActiveTurn, NativeSettledHistory
from pal.memory.turn_ir import (
    L1TurnIR,
    L1TurnProtocolError,
    L1TurnState,
    L1TurnStore,
    source_stamp_for_turns,
)
from pal.llm.effort_updates import EFFORT_UPDATE
from pal.llm.ir import (
    ArtifactRefPartIR,
    InstructionScopeIR,
    LLMMessageIR, NativeAssistantDelta, NativeHistoryBatch, NativeRightMessages,
    LLMRequestIR,
    MessageRole,
    TextPartIR,
)
from pal.shared import RuntimeStatus, IntrospectionCall, IntrospectionResult

L2_WORKING_SET_CAPACITY = 128
TOP_OF_MIND_LIMIT = 8
LOGGER = logging.getLogger(__name__)


@dataclass
class DetachedL3Provider:
    mounted: bool = True
    provider_id: str = "null_l3"
    module_id: str = "l3.null_l3"
    generation_port = None

    def inspect(self) -> dict[str, object]:
        return {
            "provider_id": self.provider_id,
            "mounted": True,
            "vector_backend": "none",
            "pending_embeddings": 0,
        }

    def attach(self, call: IntrospectionCall) -> IntrospectionResult:
        return IntrospectionResult(status=RuntimeStatus.OK, text="Null memory provider is available")

    def detach(self, call: IntrospectionCall) -> IntrospectionResult:
        return IntrospectionResult(status=RuntimeStatus.FORBIDDEN, text="The resident null provider cannot be detached")

    def recall(self, query) -> L3RecallResult:
        _ = query
        return L3RecallResult()

    def commit(self, request: L3CommitRequest) -> L3MutationResult:
        _ = request
        return L3MutationResult(status=RuntimeStatus.SKIPPED, document_id="")

    @property
    def review_port(self) -> L3ReviewProviderPort:
        return self

    def read_batch_receipt(self, batch_id: str) -> L3BatchReceipt | None:
        return None

    def commit_review_batch(self, request: L3BatchCommitRequest,
                            source_refs: tuple[str, ...]) -> L3BatchCommitResult:
        return self.commit_batch(request)

    def commit_batch(self, request: L3BatchCommitRequest) -> L3BatchCommitResult:
        _ = request
        return L3BatchCommitResult(status=RuntimeStatus.SKIPPED)

    def correct(self, request: L3CorrectRequest) -> L3MutationResult:
        _ = request
        return L3MutationResult(status=RuntimeStatus.NOT_FOUND, document_id="")

    def delete(self, request: L3DeleteRequest) -> L3MutationResult:
        return L3MutationResult(status=RuntimeStatus.NOT_FOUND, document_id=request.document_id)

    def retire_entries(self, entries: list[L2Entry]) -> L3RetireResult:
        _ = entries
        return L3RetireResult(status=RuntimeStatus.SKIPPED)

    def refresh_indexes(self, *, limit: int = 8, retry_failed: bool = False) -> dict[str, object]:
        _ = (limit, retry_failed)
        return {"refreshed": 0, "vector_available": False}


@dataclass
class InMemoryL1Store(L1Store):
    turns: L1TurnStore = field(default_factory=L1TurnStore)

    @property
    def items(self) -> list[list[L1TranscriptMessage]]:
        return [_transcript_from_turn(turn) for turn in self.turns.turns]

    @items.setter
    def items(self, value: list[list[L1TranscriptMessage]]) -> None:
        replacement = self.turns.new_like()
        for index, transcript in enumerate(value):
            turn_id = _transcript_turn_id(transcript) or f"legacy-{index}"
            turn = _turn_from_transcript(turn_id, normalize_l1_transcript(transcript))
            replacement.append(turn)
        self.turns = replacement

    def append(self, item: list[L1TranscriptMessage] | str) -> None:
        normalized = normalize_l1_transcript(item)
        protocol_error = l1_tool_protocol_validation_error(normalized)
        if protocol_error:
            raise ValueError(f"invalid L1 tool protocol: {protocol_error}")
        if normalized:
            turn_id = _transcript_turn_id(normalized) or f"legacy-{len(self.turns.turns)}"
            if self.turns.get(turn_id) is not None:
                raise L1TurnProtocolError(f"L1 turn already exists: {turn_id}")
            self.turns.append(_turn_from_transcript(turn_id, normalized))

    def begin(
        self,
        turn_id: str,
        *,
        user_text: str = "",
        user_message: LLMMessageIR | None = None,
        metadata: dict[str, Any] | None = None,
    ) -> L1TurnIR:
        return self.turns.begin(
            turn_id,
            user_text=user_text,
            user_message=user_message,
            metadata=metadata,
        )

    def active(self, turn_id: str) -> L1TurnIR:
        return self.turns.require_active(turn_id)

    def replace(self, turn: L1TurnIR) -> None:
        self.turns.replace(turn)


@dataclass
class InMemoryL2Store(L2Store):
    items: dict[str, L2Entry] = field(default_factory=dict)
    top_of_mind_refs: list[str] = field(default_factory=list)
    capacity: int = L2_WORKING_SET_CAPACITY
    top_of_mind_limit: int = TOP_OF_MIND_LIMIT
    heat_registry: dict[str, L2HeatState] = field(default_factory=dict)
    heat_machine: HeatStateMachine = field(
        default_factory=lambda: HeatStateMachine(
            HeatPolicy(
                hot_ttl=DEFAULT_HOT_TTL,
                ghost_ttl=DEFAULT_GHOST_TTL,
                max_renewal_count=MAX_RENEWAL_COUNT,
            )
        )
    )

    def list_entries(self) -> list[L2Entry]:
        return sorted(
            self.items.values(),
            key=lambda item: (item.touched_at, item.entry_id),
            reverse=True,
        )

    def get_entry(self, entry_id: str) -> L2Entry | None:
        return self.items.get(entry_id)

    def list_top_of_mind_entries(self) -> list[L2Entry]:
        return self.list_hot_entries()

    def list_active_entries(self) -> list[L2Entry]:
        return []

    def list_hot_entries(self) -> list[L2Entry]:
        result: list[L2Entry] = []
        for entry_id, state in self.heat_registry.items():
            if state.heat_level == L2HeatLevel.HOT:
                entry = self.items.get(entry_id)
                if entry is not None and not _is_summary_entry(entry):
                    result.append(entry)
        result.sort(key=lambda e: e.touched_at, reverse=True)
        return result

    def get_heat_state(self, entry_id: str) -> L2HeatState | None:
        return self.heat_registry.get(entry_id)

    def promote_to_hot(self, entry_id: str, *, source: str = "") -> None:
        if _is_summary_entry_by_id(entry_id):
            return
        current = self.heat_registry.get(entry_id)
        transition = self.heat_machine.promote_to_hot(entry_id, current)
        if transition.state is not None:
            self.heat_registry[entry_id] = transition.state
        else:
            self.heat_registry.pop(entry_id, None)
        if transition.event == "hot_promoted":
            LOGGER.debug("memory_hot_promoted entry_id=%s source=%s", entry_id, source)
        elif transition.event == "hot_refreshed":
            LOGGER.debug("memory_hot_refreshed entry_id=%s remaining_ttl=%s", entry_id, DEFAULT_HOT_TTL)
        elif transition.event == "ghost_force_dormant":
            LOGGER.debug("memory_ghost_force_dormant entry_id=%s renewal_count=%s", entry_id, current.renewal_count if current else 0)
        elif transition.event == "ghost_reactivated":
            LOGGER.debug(
                "memory_ghost_reactivated entry_id=%s renewal_count=%s",
                entry_id,
                transition.state.renewal_count if transition.state else 0,
            )


    def tick_heat(self) -> list[str]:
        expired: list[str] = []
        for entry_id in list(self.heat_registry):
            current = self.heat_registry[entry_id]
            transition = self.heat_machine.tick(current)
            if transition.state is None:
                del self.heat_registry[entry_id]
            else:
                self.heat_registry[entry_id] = transition.state
            if transition.expired:
                expired.append(entry_id)
            if transition.event == "ghost_force_dormant":
                LOGGER.debug("memory_ghost_force_dormant entry_id=%s renewal_count=%s", entry_id, current.renewal_count)
            elif transition.event == "hot_to_ghost":
                LOGGER.debug(
                    "memory_hot_to_ghost entry_id=%s renewal_count=%s",
                    entry_id,
                    transition.state.renewal_count if transition.state else 0,
                )
            elif transition.event == "ghost_to_dormant":
                LOGGER.debug("memory_ghost_to_dormant entry_id=%s", entry_id)
        return expired

    def upsert_entries(self, entries: list[L2Entry], *, touch: bool, top_of_mind: bool = False) -> list[L2Entry]:
        for entry in entries:
            normalized = _normalize_l2_entry(entry)
            current = self.items.get(normalized.entry_id)
            merged = normalized if current is None else replace(current, **normalized.__dict__)
            self.items[normalized.entry_id] = merged
            if touch:
                self.touch(normalized.entry_id, mark_top_of_mind=top_of_mind)
            if top_of_mind:
                self.promote_to_hot(normalized.entry_id, source="upsert")
        return self._evict_overflow()

    def touch(self, entry_id: str, *, mark_top_of_mind: bool = True) -> None:
        entry = self.items.get(entry_id)
        if entry is None:
            return
        now = utc_now()
        touched = replace(entry, touched_at=now)
        self.items[entry_id] = touched

    def _evict_overflow(self) -> list[L2Entry]:
        evicted: list[L2Entry] = []
        candidates = self._capacity_candidates()
        while len(candidates) > self.capacity:
            victim = candidates[0]
            removed = self.items.pop(victim.entry_id, None)
            self.top_of_mind_refs = [value for value in self.top_of_mind_refs if value != victim.entry_id]
            self.heat_registry.pop(victim.entry_id, None)
            if removed is not None:
                evicted.append(removed)
            candidates = self._capacity_candidates()
        return evicted

    def _capacity_candidates(self) -> list[L2Entry]:
        return sorted(
            [entry for entry in self.items.values() if _counts_against_l2_capacity(entry)],
            key=lambda item: (item.touched_at, item.entry_id),
        )


@dataclass
class MemoryService(RegisteredOpeningOwner, StandaloneRequestSeedOwner, NativeControlHistoryOwner):
    l1_store: InMemoryL1Store = field(default_factory=InMemoryL1Store)
    l2_store: InMemoryL2Store | None = field(default_factory=InMemoryL2Store)
    providers: L3PluginRegistry | NativeL3PluginRegistry = field(default_factory=L3PluginRegistry)
    l3_selector: L3ProviderSelector | None = None
    failed_commits: list[MemoryCommitRequest] = field(default_factory=list)
    failed_retirements: list[L2Entry] = field(default_factory=list)
    review_storage: Any = None
    metadata_state: MemoryMetadataState = field(default_factory=PortableMemoryMetadataState, repr=False)
    _reviews: Any = field(default=None, init=False, repr=False)
    _conversation_turns: set[str] = field(default_factory=set, init=False, repr=False)
    _conversation_times: dict[tuple[str, str], str] = field(default_factory=dict, init=False, repr=False)
    on_generation_work: Callable[[], None] | None = field(default=None, repr=False)
    _l3_catalog: L3CatalogIdentity | NativeL3CatalogIdentity = field(default_factory=L3CatalogIdentity, init=False, repr=False)
    history_owner_factory: HistoryOwnerFactory | None = field(default=None, repr=False)

    # A role's result cites L3 identities. The resident needs no recall ledger.
    role_recall_refs: MutableMapping[str, str] | None = field(default=None, repr=False)
    memory_candidate_normalizer: MemoryCandidateNormalizer = field(default=normalize_memory_candidates, repr=False)
    review_store_factory: ReviewStoreFactory = field(default=PortableReviewStore, repr=False)
    review_state_policy: ReviewStatePolicy = field(default_factory=PortableReviewStatePolicy, repr=False)
    recall_policy: RecallPolicy = field(default_factory=PortableRecallPolicy, repr=False)

    @property
    def context_epoch(self) -> int:
        return self.metadata_state.epoch

    @context_epoch.setter
    def context_epoch(self, value: int) -> None:
        self.metadata_state.epoch = value

    @property
    def compaction_receipts(self) -> MutableMapping[str, CompactionReceipt]:
        return self.metadata_state.receipts

    @compaction_receipts.setter
    def compaction_receipts(self, value: Mapping[str, CompactionReceipt]) -> None:
        self.metadata_state.set_receipts(value)

    @property
    def background_handoff_ids(self) -> HandoffIds:
        return self.metadata_state.handoffs

    @background_handoff_ids.setter
    def background_handoff_ids(self, value: Iterable[str]) -> None:
        self.metadata_state.set_handoffs(value)

    @property
    def reviews(self):
        if self._reviews is None:
            from pal.memory.review import MemoryReviewService
            provider = self._resolve_l3_provider()
            storage = self.review_storage or getattr(getattr(provider, "repository", None), "catalog", None)
            self._reviews = MemoryReviewService(self, storage)
        return self._reviews

    def close_reviews(self) -> None:
        if self._reviews is not None:
            self._reviews.close()

    def stage_memory_proposal(self, payload, route):
        state = self.reviews.stage_payload(payload, route)
        return self.reviews.delivery(state, route, opening=True)

    def __post_init__(self) -> None:
        if self.role_recall_refs is not None and not isinstance(self.role_recall_refs, RoleRecallLedger):
            self.role_recall_refs = PortableRoleRecallLedger(self.role_recall_refs)
        if isinstance(self.providers, NativeL3PluginRegistry):
            if self.l3_selector is not None and not self.providers.owns_selector(self.l3_selector):
                raise RuntimeError("native L3 selection owner does not match its directory")
            self._l3_catalog = self.providers.catalog_identity()
        if self.providers.get("null_l3") is None:
            self.providers.register(DetachedL3Provider())
        if self.l3_selector is None:
            self.l3_selector = (self.providers.selector() if isinstance(self.providers, NativeL3PluginRegistry)
                                else L3ProviderSelector(resolver=self.providers.require))
        self._history_root: Any = None

    @property
    def role_recall_ledger(self) -> RoleRecallLedger | None:
        selected = self.role_recall_refs
        if selected is not None and not isinstance(selected, RoleRecallLedger):
            raise RuntimeError("role recall ledger owner is not bound")
        return selected

    @property
    def history(self) -> HistoryReadPort:
        """Read and change-notification interface to the currently owned history."""
        return self.l1_store.turns

    def borrow_context(self) -> MemoryService:
        """Share immutable closed L messages; keep all new history in a private tail."""
        from dataclasses import replace
        turns = tuple(replace(t, state=L1TurnState.SETTLED)
                      for t in self.history_root.left_turns())
        context = MemoryService(l1_store=InMemoryL1Store(self.l1_store.turns.new_like(turns)), providers=self.providers,
                                l3_selector=self.l3_selector, history_owner_factory=self.history_owner_factory,
                                memory_candidate_normalizer=self.memory_candidate_normalizer,
                                review_store_factory=self.review_store_factory,
                                review_state_policy=self.review_state_policy,
                                recall_policy=self.recall_policy,
                                l2_store=InMemoryL2Store() if self.l2_store is not None else None)
        context.history_root.promote()
        return context


    def register_l3_provider(self, provider: L3ProviderPort) -> None:
        selector = self.l3_selector
        if selector is None:
            raise RuntimeError("L3 provider selector is unavailable")
        self.validate_l3_provider(provider, module_id=f"l3.{provider.provider_id}")
        self.providers.register(provider)
        port: GenerationBindingPort | None = provider.generation_port
        if port is not None:
            try:
                facts = port.registration_facts()
                self._l3_catalog.record(facts.catalog_path)
            except BaseException as primary:
                # A changed catalog must not leave a newly published
                # candidate behind. Withdraw only this exact registration.
                try:
                    self.providers.unregister(provider)
                except BaseException as cleanup:
                    primary.add_note(f"L3 registration rollback failed: {cleanup}")
                raise
            selected = facts.selected_provider
        else:
            selected = provider.provider_id
        try:
            if port is not None:
                selector._adopt(selected)
            else:
                selector.adopt_default(selected)
        except NativeL3DirectoryRefusal as primary:
            # A known native busy refusal cannot publish selection. A
            # registration admitted just before that binding may therefore
            # compensate its exact candidate, not leave a half publication.
            # Unknown receipts are not interpreted as a known refusal.
            if primary.code == 5:
                try:
                    self.providers.unregister(provider)
                except BaseException as cleanup:
                    primary.add_note(f"L3 registration settlement rollback failed: {cleanup}")
            raise
        if self.on_generation_work is not None:
            self.on_generation_work()

    def adopt_l3_generation(self, provider_id: str, generation_id: str) -> None:
        if isinstance(self.providers, NativeL3PluginRegistry):
            if not self.providers.owns_selector(self.l3_selector):
                raise RuntimeError("native L3 selection owner does not match its directory")
            self.providers.bind_generation(provider_id, generation_id)
            return
        provider = self.providers.require(provider_id)
        port: GenerationBindingPort | None = provider.generation_port
        selector = self.l3_selector
        if port is None or selector is None:
            raise RuntimeError("L3 selection requires a committed memory generation")
        facts = port.binding_facts(generation_id)
        if not selector.is_committed(provider_id, generation_id, catalog_provider=facts.catalog_provider,
                                     catalog_generation=facts.catalog_generation):
            raise RuntimeError("L3 selection requires a committed memory generation")
        port.bind_generation(generation_id)
        selector._adopt(provider_id)

    def is_l3_generation_bound(self, provider_id: str, generation_id: str) -> bool:
        provider = self.providers.get(provider_id)
        if provider is None or not provider.mounted:
            return False
        port: GenerationBindingPort | None = provider.generation_port
        if port is None:
            return False
        facts = port.backend_binding_facts(generation_id)
        selector = self.l3_selector
        return selector is not None and selector.is_bound(
            provider_id, generation_id, repository_generation=facts.repository_generation,
            backend_ready=facts.ready)

    def validate_l3_provider(self, provider: L3ProviderPort, *, module_id: str) -> None:
        self.providers.validate(provider, module_id=module_id)
        port: GenerationBindingPort | None = provider.generation_port
        if port is not None:
            self._l3_catalog.validate(port.catalog_identity())

    def unregister_l3_provider(self, provider: L3ProviderPort) -> None:
        self.providers.unregister(provider)

    def tick_heat(self) -> None:
        if self.l2_store is not None:
            self.l2_store.tick_heat()

    def settled_transcripts(self) -> list[list[L1TranscriptMessage]]:
        return list(self.l1_store.items)

    def l2_entries(self) -> tuple[L2Entry, ...]:
        return tuple(self.l2_store.items.values()) if self.l2_store is not None else ()

    def result_memory_refs(self) -> list[str]:
        ledger = self.role_recall_ledger
        if ledger is not None:
            if not ledger:
                return []
            provider = self._resolve_l3_provider()
            port = provider.generation_port if provider is not None else None
            excluded = port.repository.catalog.deleted_refs() if port is not None else ()
            return list(ledger.sources(excluded))
        return sorted({entry.source_ref for entry in self.l2_entries() if entry.source_ref.startswith(("fact:", "case:"))})

    def upsert_l2_entries(self, entries: list[L2Entry], *, touch: bool, top_of_mind: bool = False) -> list[L2Entry]:
        if self.l2_store is None:
            raise RuntimeError("L2 working memory is unavailable in this runtime")
        return self.l2_store.upsert_entries(entries, touch=touch, top_of_mind=top_of_mind)

    @property
    def history_root(self) -> HistoryRootPort:
        """Two-segment authority over the live L1 turns (v3 PLAN §3.1).

        Attached lazily and healed when the underlying L1TurnStore object is
        swapped (e.g. legacy transcript setters): the store remains the only
        physical history; the root only owns the cut and run arbitration.
        """

        from pal.memory.history_root import HistoryRoot

        root = self._history_root
        turns = self.l1_store.turns
        # F6 (review af51d74): a root heals onto a fresh instance only when
        # the store OBJECT was swapped (snapshot restore, legacy transcript
        # setters).  Reset validity is NOT inferred from list length —
        # soft_reset() rolls the existing root explicitly, so a cut-zero
        # reset can never keep a stale incarnation alive.
        if root is None or root.store is not turns:
            root = HistoryRoot(store=turns, owner_factory=self.history_owner_factory)
            self._history_root = root
        return root

    def history_owner_state_if_attached(self) -> dict[str, Any] | None:
        """Capture the existing cut owner, without creating a lazy one."""
        if self._history_root is None:
            return None
        return self.history_root.owner_state()

    def history_checkpoint_facts_if_attached(self) -> HistoryCheckpointFacts | None:
        if self._history_root is None:
            return None
        return self.history_root.checkpoint_facts()

    def left_transcripts(self) -> list[list[L1TranscriptMessage]]:
        """Transcript view of the compressible left segment only (v3 I10)."""

        return [_transcript_from_turn(turn) for turn in self.history_root.left_turns()]

    def snapshot_transcripts(self, snapshot) -> list[list[L1TranscriptMessage]]:
        return [_transcript_from_turn(turn) for turn in snapshot.turns]

    def begin_left_compaction(
        self,
        run_id: str,
        *,
        reason: str,
        parent_turn_id: str = "",
        deadline_at: float | None = None,
        include_completed_tail: bool = False,
        allow_summary: bool = False,
    ) -> LeftSnapshot:
        """Open a v3 compact run over the current left segment."""

        return self.history_root.begin_compact(
            run_id, reason=reason, parent_turn_id=parent_turn_id,
            deadline_at=deadline_at, include_completed_tail=include_completed_tail,
            allow_summary=allow_summary,
        )

    def interrupt_compaction_for_turn(self, turn_id: str | None) -> str:
        """Owner-side /interrupt arbitration for the live compact run.

        The runtime hands the interrupting turn id (or ``None`` when no
        turn is active) to the owner and acts on the verdict.  The run's
        own parent turn is the fallback target; an idle manual run has no
        parent and is never fake-cancelled (X03).  Returns ``"cancelled"``,
        ``"committed"``, or ``"no_active_turn"``.
        """

        root = self.history_root
        run = root.active_run
        if run is None:
            return "no_active_turn"
        return root.interrupt_compaction_for_turn(
            str(turn_id or run.parent_turn_id or "")
        )

    def cancel_active_compaction(self, *, reason: str) -> Any:
        """Cancel the live compact run, if any (reset admission X04/X05).

        Returns the run's ``CompactOutcome``, or ``None`` when no run is
        live.
        """

        root = self.history_root
        run = root.active_run
        if run is None:
            return None
        return root.cancel(run.run_id, reason=reason)

    def compact_left(
        self,
        run_id: str,
        summary_entry: L2Entry | CompactionCandidate,
        *,
        candidate_id: str = "",
        after_commit: Callable[[], None] | None = None,
    ) -> Any:
        """Install a validated summary as the new left segment (v3).

        Unlike the whole-source path, only L is replaced: R turns, their
        messages, identities, and metadata survive untouched (I05).  All
        throwing validation happens before READY; the publish itself is the
        root's single non-awaiting section.  An ``after_commit`` failure is
        recorded and never rolls the installed left back (F13).
        """

        from pal.memory.history_root import CompactPhase

        if isinstance(summary_entry, CompactionCandidate):
            if self.l2_store is not None or summary_entry.native_window is None or summary_entry.checkpoint is not None:
                raise ValueError("direct L1 compact requires a native window")
        elif not isinstance(summary_entry, L2Entry):
            raise ValueError(
                "left compaction requires a validated and rendered summary_entry"
            )
        elif not str(summary_entry.summary or "").strip():
            raise ValueError("left compaction summary_entry is empty")
        elif not str(summary_entry.rendered or "").strip():
            raise ValueError("left compaction summary_entry is not rendered")
        root = self.history_root
        run = root.run_record(run_id)
        same_ready = (
            run is not None
            and run.candidate_id == str(candidate_id or "")
            and run.phase in (CompactPhase.READY, CompactPhase.COMMITTED)
        )
        if not same_ready:
            # Raises StaleRun / TerminalClosed / CandidateConflict with the
            # offending identities for any illegal delivery.
            root.mark_ready(run_id, summary_entry, candidate_id=candidate_id)
        outcome = root.commit(run_id)
        if getattr(outcome, "status", "") == "committed":
            # A committed left install changes the context identity exactly
            # like the retired whole-source install did: late candidates
            # captured at the old epoch stay fenced (PLAN §2).
            self.context_epoch = int(self.context_epoch) + 1
        failures: list[str] = []
        for cleanup in (self._prune_conversation_tracking, after_commit):
            if cleanup is not None:
                try:
                    cleanup()
                except Exception as exc:
                    failures.append(exception_report(exc))
        if failures:
            # F13/I07: retain all diagnostics alongside the committed generation.
            if isinstance(summary_entry, L2Entry):
                self.failed_retirements.append(summary_entry)
            outcome = replace(outcome, detail="\n".join(filter(None, (
                outcome.detail, "Post-commit cleanup failed:\n" + "\n".join(failures)))))
        return outcome

    def capture_compaction(
        self,
        left_snapshot: LeftSnapshot,
        *,
        target_input_budget: int,
        reserved_output_tokens: int,
        clock_kind: CompactionClockKind,
        clock_value: int,
        metadata: dict[str, Any] | None = None,
        replay_request: LLMRequestIR | None = None,
        next_request: LLMRequestIR | None = None,
        replay_dialect: str = "",
        replay_wire_shape: str = "",
    ) -> CompactionSnapshot:
        """v3 two-segment capture: the LEFT segment only (I10).

        The run has already been opened by the history owner
        (``begin_left_compaction``); this snapshot carries its stamp so the
        install path can verify the left side never moved, while the right
        side stays out of the summary source entirely.  A warm
        ``replay_request`` (provider-confirmed anchor inside L + accepted
        suffix + instruction tail, see the executor's warm split) replaces
        the cold source builder for the model attempt; oversized replays
        fall back to the bounded frozen-L1 source inside the engine.
        """

        from pal.llm.compaction_engine import CompactionSnapshot, FrozenCompactTranscripts
        from copy import deepcopy
        merged = dict(metadata or {})
        native = left_snapshot.native_source
        if native is not None and native.read_compact_refs is not None:
            def read_items():
                return tuple(tuple(_transcript_from_turn(turn)) for turn in native.materialize())
            memory_items = FrozenCompactTranscripts(read_items, native.read_compact_refs)
        else:
            memory_items = tuple(tuple(deepcopy(item) for item in transcript)
                                 for transcript in self.snapshot_transcripts(left_snapshot))
        merged["two_segment_run_id"] = str(left_snapshot.run_id)
        return CompactionSnapshot(
            target_input_budget=max(0, int(target_input_budget or 0)),
            reserved_output_tokens=max(0, int(reserved_output_tokens or 0)),
            clock_kind=clock_kind,
            clock_value=max(0, int(clock_value or 0)),
            memory_items=memory_items,
            install_window_in_l1=self.l2_store is None,
            replay_request=replay_request,
            next_request=next_request,
            replay_dialect=str(replay_dialect or "").strip(),
            replay_wire_shape=str(replay_wire_shape or "").strip(),
            metadata=deepcopy(merged),
            source_stamp=str(left_snapshot.stamp or ""),
            source_epoch=0,
            active_turn_ids=(),
        )


    async def install_compaction(
        self,
        snapshot: CompactionSnapshot,
        *,
        summary_entry: L2Entry | CompactionCandidate,
        after_commit: Callable[[], None] | None = None,
        commit_guard: Callable[[], bool] | None = None,
        commit_hooks: CompactionCommitHooks | None = None,
    ) -> MemoryCompactResult | Exception:
        if commit_guard is not None and not commit_guard():
            return RuntimeError("compaction ticket cancelled")
        if commit_hooks is not None:
            import asyncio
            staged = asyncio.create_task(commit_hooks.stage_async())
            try:
                await asyncio.shield(staged)
            except asyncio.CancelledError:
                await staged
                raise
            except Exception as exc:
                LOGGER.error("compact archive_failed run=%s\n%s",
                    snapshot.metadata.get("two_segment_run_id", ""), exception_report(exc))
                return exc
        if commit_guard is not None and not commit_guard():
            return RuntimeError("compaction ticket cancelled")
        two_segment_run_id = str(
            snapshot.metadata.get("two_segment_run_id") or ""
        ).strip()
        if two_segment_run_id:
            # v3 install: replace the LEFT segment only.  Root arbitration
            # (StaleRun / TerminalClosed / CandidateConflict / stamp drift)
            # surfaces as a normal engine failure — never a silent retry.
            try:
                outcome = self.compact_left(
                    two_segment_run_id,
                    summary_entry,
                    candidate_id=str(
                        snapshot.metadata.get("compaction_op_id")
                        or two_segment_run_id
                    ),
                    after_commit=after_commit,
                )
            except Exception as exc:
                from datetime import datetime, timezone
                LOGGER.error("compact install_failed run=%s failed_at=%s\n%s",
                    two_segment_run_id, datetime.now(timezone.utc).isoformat(), exception_report(exc))
                return exc
            LOGGER.info("compact finished run=%s status=compacted", two_segment_run_id)
            return MemoryCompactResult(
                summary=summary_entry.summary if isinstance(summary_entry, L2Entry) else "Native compacted history",
                projected_entries=[summary_entry] if isinstance(summary_entry, L2Entry) else [],
                metadata={
                    "two_segment": True,
                    "run_id": two_segment_run_id,
                    "status": (outcome.status if outcome is not None else ''),
                    "left_revision": (outcome.left_revision if outcome is not None else 0),
                    "replayed": bool((outcome.replayed if outcome is not None else False)),
                    **({"post_commit_detail": outcome.detail} if (outcome.detail if outcome is not None else '') else {}),
                },
            )
        # capture_left is the only producer of snapshots; a missing
        # two-segment run id means a hand-built snapshot, which has no
        # supported install path (v2 whole-source was physically removed).
        raise RuntimeError(
            "compaction snapshot carries no two_segment_run_id; "
            "whole-source install was removed with v2"
        )


    def close_compaction(self, run_id: str, *, cancelled: bool, reason: str) -> None:
        self.history_root.close_run(run_id, cancelled=cancelled, reason=reason)

    def compaction_result(self, run_id: str) -> MemoryCompactResult | None:
        """Report the committed owner fact even after result packaging failed."""
        record = self.history_root.run_record(run_id)
        if record is None or record.phase is not CompactPhase.COMMITTED:
            return None
        left = self.history_root.left_turns()
        summary = "".join(message.text for message in left[0].messages) if left else ""
        return MemoryCompactResult(summary=summary, projected_entries=[], metadata={
            "two_segment": True, "run_id": run_id, "status": "committed",
            "left_revision": record.committed_left_revision, "replayed": True,
            "reconstructed": "post_commit_packaging_fault"})

    def _prompt_epoch(self) -> str:
        root = self.history_root
        return json.dumps([root.incarnation, root.left_generation], separators=(",", ":"))

    def round_safety(self, turn_id: str) -> RoundSafetyEvidence:
        return self.l1_store.turns.round_safety(turn_id)

    def frozen_preamble_value(self) -> PreamblePin | None:
        return self.l1_store.turns.frozen_preamble_value(self._prompt_epoch())

    def frozen_preamble(self) -> tuple[LLMMessageIR, ...] | None:
        return self.l1_store.turns.frozen_preamble(self._prompt_epoch())

    def prepare_l1_prompt_context(self, turn_id: str, stable: list[LLMMessageIR],
        candidates: list[dict[str, Any]], *, boundary: str,
        checklist: dict[str, Any] | None = None,
        settled_turns: Sequence[L1TurnIR] = (), freeze_preamble: bool = False) -> tuple[tuple[LLMMessageIR, ...], L1TurnIR]:
        frozen, record = self.prepare_l1_prompt_context_record(turn_id, stable, candidates, boundary=boundary,
            checklist=checklist, settled_turns=settled_turns, freeze_preamble=freeze_preamble)
        return frozen, self.l1_store.active(turn_id) if isinstance(record, NativeActiveTurn) else record

    def prepare_l1_prompt_context_record(self, turn_id: str, stable: Sequence[LLMMessageIR],
        candidates: list[dict[str, Any]], *, boundary: str,
        checklist: dict[str, Any] | None = None,
        settled_turns: Sequence[L1TurnIR] = (), freeze_preamble: bool = False) -> tuple[tuple[LLMMessageIR, ...], L1TurnIR | NativeActiveTurn]:
        epoch = self._prompt_epoch() if freeze_preamble else ""
        native_frozen = self.l1_store.turns.publish_native_prompt_plan(turn_id, PromptPlanRequest(
            stable if isinstance(stable, LegacyStableInstructions) else tuple(stable), tuple(candidates), boundary, epoch, checklist, settled_turns))
        if native_frozen is not None:
            updated = self.active_l1_record(turn_id)
            if updated is None:
                raise L1TurnProtocolError("published prompt context lost active record")
            return native_frozen, updated
        from pal.memory.prompt_context import prepare_context
        from pal.memory.context_view import projected_messages
        active = self.active_l1_record(turn_id)
        if active is None:
            raise L1TurnProtocolError(f"L1 turn is not active: {turn_id}")
        pinned_sources = None
        if epoch:
            pinned = self.l1_store.turns.frozen_preamble_value(epoch)
            if pinned is not None:
                stable = list(pinned.messages)
                pinned_sources = pinned.sources
            else:
                # An unmarked, restored active turn already has a canonical
                # preamble for the same continuity boundary. Preserve it on
                # first upgrade, rather than forcing a mid-turn cache reset.
                old = active.metadata.get("prompt_context_state", {})
                if not old.get("preamble_epoch") and old.get("boundary") == boundary and "stable" in old:
                    from pal.llm.serde import message_from_payload
                    stable = [message_from_payload(thaw_json(value)) for value in old["stable"]]
        from pal.memory.native_selection import NativeSettledHistory
        from pal.memory.prompt_context import _CHECKLIST_TOOLS
        if checklist is None:
            settled_history = ()
        elif isinstance(settled_turns, NativeSettledHistory):
            settled_history = settled_turns.evidence_messages(_CHECKLIST_TOOLS, "checklist")
        else:
            settled_history = tuple(m for turn in settled_turns for m in projected_messages(turn, settled=True))
        frozen, additions, state = prepare_context(active, stable, candidates, boundary=boundary,
            preamble_epoch=epoch, preamble_sources=pinned_sources,
            checklist=checklist,
            settled_history=settled_history)
        if self.publish_native_l1_prompt_contexts(turn_id, additions, state, expected_revision=active.revision):
            updated = self.active_l1_record(turn_id)
            if updated is None:
                raise L1TurnProtocolError("published prompt context lost active record")
        else:
            updated = self.append_l1_prompt_contexts(turn_id, additions, state, expected_revision=active.revision)
        return frozen, updated

    def clear_generation_projection(self) -> None:
        """Drop this runtime's L2 after reconnecting, preserving its L1."""
        if self.role_recall_refs is not None:
            self.role_recall_refs.clear()
        if self.l2_store is None:
            return
        self.l2_store.items.clear()
        self.l2_store.heat_registry.clear()
        self.l2_store.top_of_mind_refs.clear()

    def try_publish_opening(self, turn_id: str, opening: OpeningInput, *, effort: OpeningEffortPolicy | None = None) -> bool:
        tracking = (not self.l1_store.turns.conversation_stamps_owned and opening.metadata.get("conversation_tracking"))
        try:
            admitted = self.l1_store.turns.publish_native_opening(turn_id, opening, effort=effort)
        except OpeningPublishedError:
            if tracking:
                self._conversation_turns.add(turn_id)
            raise
        if admitted and tracking:
            self._conversation_turns.add(turn_id)
        return admitted

    def admit_l1_turn(self, turn_id: str, opening: OpeningInput) -> None:
        if self.try_publish_opening(turn_id, opening):
            return
        message, text = opening.authored_message(), opening.user_text
        if opening.conversation_timestamp is not None or opening.effort_update is not None:
            if message is None and text:
                message = LLMMessageIR(MessageRole.USER, (TextPartIR(text),), semantic_kind="user_request")
                text = ""
            if message is not None:
                metadata = thaw_json(message.metadata)
                kind = message.semantic_kind
                if opening.conversation_timestamp is not None:
                    metadata.update(conversation_origin="user", conversation_timestamp=opening.conversation_timestamp)
                    kind = kind or "user_request"
                if opening.effort_update is not None:
                    metadata[EFFORT_UPDATE] = opening.effort_update
                message = replace(message, metadata=metadata, semantic_kind=kind)
        self.begin_l1_turn(turn_id, user_text=text, user_message=message, metadata=opening.metadata)

    def begin_l1_turn(
        self,
        turn_id: str,
        *,
        user_text: str = "",
        user_message: LLMMessageIR | None = None,
        metadata: dict[str, Any] | None = None,
    ) -> L1TurnIR:
        if not self.l1_store.turns.conversation_stamps_owned and (metadata or {}).get("conversation_tracking"):
            self._conversation_turns.add(turn_id)
        existing = self.l1_store.turns.get(turn_id)
        if existing is not None:
            if existing.state != L1TurnState.ACTIVE:
                raise L1TurnProtocolError(f"L1 turn is already closed: {turn_id}")
            return existing
        return self.l1_store.begin(
            turn_id,
            user_text=user_text,
            user_message=user_message,
            metadata=metadata,
        )

    def has_successful_tool(self, alias: str) -> bool:
        return self.l1_store.turns.has_successful_tool(alias)

    def active_l1_record(self, turn_id: str) -> L1TurnIR | NativeActiveTurn | None:
        receipt = self.l1_store.turns.native_active_record(turn_id)
        return receipt.value if receipt is not None else self.active_l1_turn(turn_id)

    def has_active_l1_turn(self, turn_id: str) -> bool:
        return self.l1_store.turns.is_active(turn_id)

    def active_l1_turn(self, turn_id: str) -> L1TurnIR | None:
        turn = self.l1_store.turns.get(turn_id)
        return turn if turn is not None and turn.state == L1TurnState.ACTIVE else None

    def contains_l1_message(self, turn_id: str, message_id: str) -> bool:
        """Return whether a stable message ID has reached this L1 turn.

        This deliberately also observes closed turns: an interjection commit
        may have succeeded immediately before another exit path closed L1.
        """

        normalized = str(message_id or "").strip()
        if not normalized:
            return False
        return self.l1_store.turns.contains_message(str(turn_id), normalized)

    def l1_context_view(self, active_turn_id: str, settled_turns=None) -> L1ContextView:
        if settled_turns is None:
            settled_turns = tuple(t for t in self.l1_store.turns.turns if t.state != L1TurnState.ACTIVE)
        return self.l1_store.turns.context_view(active_turn_id, settled_turns)

    def native_control_history(self) -> "NativeControlHistory | None":
        from pal.llm.ir import NativeControlHistory
        store = self.l1_store.turns
        if store.supports_native_control_projection:
            # An unattached (or swapped) root has its original zero cut.
            # Read-only advice does not attach or heal a history owner.
            root = self._history_root
            cut = root.cut if root is not None and root.store is store else CutPosition(0)
            return store.select_native_control_projection(cut)
        selected = store.select_native_control_history()
        if selected is None:
            return None
        history, handoff, unbound_opaque = selected
        continuity = self.l1_store.turns.continuity
        if continuity is None:
            return NativeControlHistory(history.batches, history.series, history.projected_left, handoff, unbound_opaque)
        # Control prefixes the historical view only, not its authored fixed
        # prompt. Reuse the same exact installed standalone seed admission.
        seed = self.standalone_request_seed(continuity.source_id, history, (), ())
        if seed is None:
            return None  # anchored or noncanonical continuity uses original reader
        batch, read_seed = seed
        return NativeControlHistory((batch, *history.batches), history.series,
                                    lambda: history.projected_left(read_seed()),
                                    handoff or bool(batch.facts and batch.facts.has_native_window), unbound_opaque)

    def standalone_request_seed(self, source_id: str, settled: NativeSettledHistory,
                                stable: Sequence[LLMMessageIR], right: tuple[LLMMessageIR, ...] | NativeRightMessages
                                ) -> tuple[NativeHistoryBatch, Callable[[], LLMMessageIR]] | None:
        """Use the installed seed when it precedes the visible model history."""
        from pal.memory.continuity import is_summary_projection, standalone_continuity_id

        store = self.l1_store.turns
        tail = right.tail if isinstance(right, NativeRightMessages) else right
        headers = {MessageRole.SYSTEM, MessageRole.DEVELOPER}
        if any(m.role not in headers for m in stable):
            return None
        standalone = standalone_continuity_id(source_id)
        if any(m.message_id == standalone or is_summary_projection(m) for m in (*stable, *tail)):
            return None
        if store.supports_selected_seed:
            return store.project_selected_request_seed(source_id, settled, self.history_root.cut,
                right.batch if isinstance(right, NativeRightMessages) else None, bool(tail and tail[0].role in headers))

        # Older explicit comparison bindings use the former presentation
        # path. No new per-request compatibility route exists in the default.

        continuity = store.continuity
        if continuity is None or continuity.source_id != source_id:
            raise L1TurnProtocolError("request continuity changed during assembly")
        if continuity.native_window is None and not store.prefix_contains_turn(store.summary_turn_id, self.history_root.cut):
            return None  # A full-source text summary may bind to a user message.
        seed = next((r for r in settled.records if r.turn_id == store.summary_turn_id), None)
        if seed is None:
            return None
        batches = (*settled.batches, right.batch) if isinstance(right, NativeRightMessages) else settled.batches
        if any(standalone in batch.message_ids for batch in batches):
            return None
        head = next((batch for batch in batches if batch.message_ids), None)
        if head is None and tail and tail[0].role in headers:
            return None
        if head is not None and not isinstance(head, NativeHistoryBatch):
            return None
        batch = store.project_request_seed(seed.turn_id, seed.batch, head if head is not None else seed.batch)
        if batch is None:
            return None
        if batch.message_ids != (standalone,):
            raise L1TurnProtocolError("continuity projection changed its source identity")
        return batch, continuity.standalone_message

    def project_continuity(self, messages: list[LLMMessageIR]) -> list[LLMMessageIR]:
        # v3 N11 (review NEXT_STEPS §3.2): when the cut already owns the
        # summary seed — the two-segment state after an install — project
        # it as its OWN L-owned settled reference, never bound into a
        # right-side user message.  Normal and handoff then share one L
        # projection and the summary cannot be doubled.  full_source keeps
        # the v2 anchor behavior (the cut never covers the seed there).
        summary_turn_id = self.l1_store.turns.summary_turn_id
        if summary_turn_id:
            root = self.history_root
            if self.l1_store.turns.prefix_contains_turn(summary_turn_id, root.cut):
                continuity = self.l1_store.turns.continuity
                if continuity is not None:
                    return continuity.project_standalone(messages)
        return self.l1_store.turns.project_continuity(messages)

    def _prune_conversation_tracking(self) -> None:
        if self.l1_store.turns.conversation_stamps_owned or not (self._conversation_turns or self._conversation_times):
            return
        grouped: dict[str, list[str]] = {turn_id: [] for turn_id in self._conversation_turns}
        for turn_id, identity in self._conversation_times:
            grouped.setdefault(turn_id, []).append(identity)
        keys = tuple((turn_id, tuple(ids)) for turn_id, ids in grouped.items())
        present = iter(self.l1_store.turns.conversation_membership(keys))
        live_turns: set[str] = set()
        live_times: dict[tuple[str, str], str] = {}
        for turn_id, ids in keys:
            if next(present) and turn_id in self._conversation_turns:
                live_turns.add(turn_id)
            for identity in ids:
                if next(present):
                    key = (turn_id, identity)
                    live_times[key] = self._conversation_times[key]
        self._conversation_turns, self._conversation_times = live_turns, live_times

    def _conversation_timestamp(self, turn_id: str, message: LLMMessageIR) -> str | None:
        if turn_id not in self._conversation_turns:
            return None
        key = (turn_id, message.message_id)
        if key not in self._conversation_times:
            self._conversation_times[key] = message.metadata.get("conversation_timestamp") or utc_now()
        return self._conversation_times[key]

    def stream_native_delta(self, turn_id: str, delta: NativeAssistantDelta) -> bool:
        message = delta.source
        turns = self.l1_store.turns
        owned = turns.conversation_stamps_owned
        timestamp = (message.metadata.get("conversation_timestamp") if owned else
                     self._conversation_timestamp(turn_id, message)) or ""
        return turns.stream_native_delta(turn_id, delta, str(timestamp), owned_stamp=owned)

    def stream_native_response(self, turn_id: str, message: LLMMessageIR, *, provisional: bool = False) -> bool:
        if message.native_response_pin is None:
            return False
        turns = self.l1_store.turns
        owned = turns.conversation_stamps_owned
        timestamp = (message.metadata.get("conversation_timestamp") if owned else
                     self._conversation_timestamp(turn_id, message)) or ""
        return turns.stream_native_response(turn_id, message, provisional, str(timestamp), owned_stamp=owned)

    def stream_l1_assistant(self, turn_id: str, message: LLMMessageIR) -> None:
        """Record a streaming update without materializing an entire turn snapshot."""
        if self.l1_store.turns.conversation_stamps_owned:
            self.l1_store.turns.stream_assistant(turn_id, message, owned_stamp=True)
            return
        timestamp = self._conversation_timestamp(turn_id, message)
        if timestamp is not None:
            message = replace(message, metadata={**thaw_json(message.metadata),
                                               "conversation_timestamp": timestamp})
        self.l1_store.turns.stream_assistant(turn_id, message)

    def record_conversation_reply(self, turn_id: str, text: str, *, timestamp: str, partial: bool = False) -> None:
        if self.l1_store.turns.publish_native_record_action(turn_id, ConversationReply(text, timestamp, partial)) is not None:
            return
        current = self.active_l1_turn(turn_id)
        if current is None or not current.metadata.get("conversation_tracking") or not text:
            return
        source = next((message.message_id for message in reversed(current.messages)
                       if message.role == MessageRole.ASSISTANT), "")
        if not source and current.messages:
            source = current.messages[0].message_id
        replies = list(thaw_json(current.metadata).get("conversation_replies", ()))
        if replies and replies[-1]["source_message_id"] == source and replies[-1]["text"] == text:
            return
        replies.append({"message_id": f"reply:{turn_id}:{len(replies)}", "source_message_id": source,
                        "timestamp": timestamp, "partial": partial, "text": text})
        self.l1_store.replace(replace(current, revision=current.revision + 1,
                                     metadata={**thaw_json(current.metadata), "conversation_replies": replies}))

    def upsert_l1_assistant(self, turn_id: str, message: LLMMessageIR) -> L1TurnIR:
        current = self.l1_store.active(turn_id)
        updated = current.upsert_assistant(message)
        self.l1_store.replace(updated)
        return updated

    def publish_native_l1_discard(self, turn_id: str, message_id: str, *, if_present: bool = False) -> bool:
        return self.l1_store.turns.publish_native_record_action(turn_id, RecordDiscard(
            str(message_id or ""), if_present)) is not None

    def discard_l1_assistant(self, turn_id: str, message_id: str) -> L1TurnIR:
        if self.publish_native_l1_discard(turn_id, message_id):
            return self.l1_store.active(turn_id)  # explicit compatibility return
        current = self.l1_store.active(turn_id)
        updated = current.discard_assistant(message_id)
        self.l1_store.replace(updated)
        return updated

    def publish_native_l1_tool_result(self, turn_id: str, result: ToolResultIR,
                                      *, rollback: bool) -> NativeToolPublication | None:
        return self.l1_store.turns.publish_native_tool_result(turn_id, result, utc_now(), rollback=rollback)

    def publish_hinted_l1_tool_result(self, turn_id: str, result: ToolResultIR, hint: ToolSuccessHint,
                                      *, rollback: bool) -> NativeToolPublication | None:
        return self.l1_store.turns.publish_native_tool_result(turn_id, result, utc_now(), rollback=rollback, hint=hint)

    def rollback_native_l1_tool_result(self, publication: NativeToolPublication) -> None:
        self.l1_store.turns.rollback_native_tool_result(publication)

    def append_l1_tool_result(self, turn_id: str, result: ToolResultIR) -> L1TurnIR:
        publication = self.publish_native_l1_tool_result(turn_id, result, rollback=False)
        return self._finish_tool_result_append(turn_id, result, publication)

    def append_hinted_l1_tool_result(self, turn_id: str, result: ToolResultIR, hint: ToolSuccessHint) -> L1TurnIR:
        publication = self.publish_hinted_l1_tool_result(turn_id, result, hint, rollback=False)
        return self._finish_tool_result_append(turn_id, result, publication, hint=hint)

    def _finish_tool_result_append(self, turn_id: str, result: ToolResultIR, publication: NativeToolPublication | None,
                                   *, hint: ToolSuccessHint | None = None) -> L1TurnIR:
        if publication is not None:
            # Explicit legacy reader of the newly published native record.
            return self.l1_store.active(turn_id)
        current = self.l1_store.active(turn_id)
        if hint is not None:
            result = apply_tool_success_hint(current, result, hint, self.has_successful_tool)
        updated = current.append_tool_result(result)
        if current.metadata.get("conversation_tracking"):
            message = updated.messages[-1]
            message = replace(message, metadata={**thaw_json(message.metadata), "conversation_timestamp": utc_now()})
            updated = replace(updated, messages=(*updated.messages[:-1], message))
        self.l1_store.replace(updated)
        return updated

    def publish_native_l1_user(self, turn_id: str, message: LLMMessageIR) -> bool:
        return self.l1_store.turns.publish_native_context(
            turn_id, ContextAppend(ContextAppendKind.USER, (message,), timestamp=utc_now()))

    def publish_registered_interjection(self, turn_id: str, prefix: RegisteredInterjectionPrefix,
            members: tuple[tuple[LLMMessageIR, str], ...], *, track_sources: bool) -> bool:
        return self.l1_store.turns.publish_native_context(turn_id, InterjectionAppend(members, track_sources, utc_now(), prefix))

    def publish_native_interjection(self, turn_id: str, members: tuple[tuple[LLMMessageIR, str], ...], *, track_sources: bool) -> bool:
        return self.l1_store.turns.publish_native_context(turn_id, InterjectionAppend(members, track_sources, utc_now()))

    def publish_native_l1_user_contexts(
        self, turn_id: str, messages: tuple[LLMMessageIR, ...], *, coverage_namespace: str = "",
        coverage: dict[str, Any] | None = None, expected_revision: int | None = None,
    ) -> bool:
        return self.l1_store.turns.publish_native_context(turn_id, ContextAppend(
            ContextAppendKind.USER_BATCH, tuple(messages), expected_revision, coverage_namespace,
            coverage if coverage_namespace else None))

    def publish_native_l1_tool_contexts(
        self, turn_id: str, pin: NativeIRPin, groups: tuple[tuple[ToolContextMessageIR, ...], ...],
    ) -> bool:
        return self.l1_store.turns.publish_native_tool_contexts(turn_id, pin, groups)

    def publish_native_l1_prompt_contexts(
        self, turn_id: str, messages: tuple[LLMMessageIR, ...], state: dict[str, Any] | None,
        *, expected_revision: int,
    ) -> bool:
        kind = ContextAppendKind.PROMPT_KEEP_STATE if state is None else ContextAppendKind.PROMPT
        return self.l1_store.turns.publish_native_context(turn_id, ContextAppend(
            kind, tuple(messages), expected_revision, metadata=state))

    def append_l1_user(self, turn_id: str, message: LLMMessageIR) -> L1TurnIR:
        """Append a user message into an active L1 transcript.

        Used to inject an interjection received while the turn was busy
        executing tools; the message lands right after the finished tool
        batch and is seen by the next LLM generation.
        """
        if self.publish_native_l1_user(turn_id, message):
            return self.l1_store.active(turn_id)
        current = self.l1_store.active(turn_id)
        if current.metadata.get("conversation_tracking"):
            message = replace(message, metadata={**thaw_json(message.metadata),
                              "conversation_origin": "user",
                              "conversation_timestamp": message.metadata.get("conversation_timestamp") or utc_now()})
        updated = current.append_user_once(message)
        if updated is current:
            return current
        self.l1_store.replace(updated)
        return updated

    async def append_interjection(self, turn_id: str, message: LLMMessageIR) -> L1TurnIR:
        return self.append_l1_user(turn_id, message)

    def append_l1_user_contexts(
        self,
        turn_id: str,
        messages: tuple[LLMMessageIR, ...],
        *, coverage_namespace: str = "", coverage: dict[str, Any] | None = None,
        expected_revision: int | None = None,
    ) -> L1TurnIR:
        """Append one tool batch's user-context sidecars in a single store write."""

        if self.publish_native_l1_user_contexts(turn_id, messages, coverage_namespace=coverage_namespace,
                                                coverage=coverage, expected_revision=expected_revision):
            return self.l1_store.active(turn_id)
        current = self.l1_store.active(turn_id)
        if expected_revision is not None and current.revision != expected_revision:
            raise L1TurnProtocolError("observation source snapshot changed")
        updated = current.append_user_contexts(tuple(messages), coverage_namespace=coverage_namespace, coverage=coverage)
        if updated is current:
            return current
        self.l1_store.replace(updated)
        return updated

    def append_l1_prompt_contexts(
        self, turn_id: str, messages: tuple[LLMMessageIR, ...], state: dict[str, Any],
        *, expected_revision: int,
    ) -> L1TurnIR:
        if self.publish_native_l1_prompt_contexts(turn_id, messages, state, expected_revision=expected_revision):
            return self.l1_store.active(turn_id)
        current = self.l1_store.active(turn_id)
        if current.revision != expected_revision:
            raise L1TurnProtocolError("prompt context source snapshot changed")
        updated = current.append_prompt_contexts(tuple(messages), state)
        if updated is not current:
            self.l1_store.replace(updated)
        return updated

    def rollback_l1_tool_result(
        self,
        turn_id: str,
        *,
        previous: L1TurnIR,
        call_id: str,
    ) -> L1TurnIR:
        """Undo exactly one just-appended result in a failed delivery commit."""

        current = self.l1_store.active(turn_id)
        latest = current.messages[-1] if current.messages else None
        latest_results = tuple(
            part
            for part in getattr(latest, "parts", ())
            if isinstance(part, ToolResultIR)
        )
        if (
            previous.turn_id != str(turn_id)
            or current.revision != previous.revision + 1
            or current.messages[:-1] != previous.messages
            or len(latest_results) != 1
            or latest_results[0].call_id != str(call_id)
        ):
            raise L1TurnProtocolError(
                "cannot roll back a tool result after unrelated L1 progress"
            )
        self.l1_store.turns.restore_turn(previous, expected=current)
        return previous

    def publish_native_l1_close(self, turn_id: str, kind: L1CloseKind, *, reason: str = "",
                                context_messages: tuple[LLMMessageIR, ...] = (),
                                filter_committed: bool = False,
                                after_commit: Callable[[], None] | None = None) -> bool:
        kind = L1CloseKind(kind)
        keep_prefix = self.history_root.boundary_keep_prefix(turn_id) if kind is L1CloseKind.SETTLE else 0
        publication = self.l1_store.turns.publish_native_record_action(turn_id, CloseRecord(
            kind, keep_prefix, str(reason or ""), tuple(context_messages), filter_committed, after_commit is not None))
        if publication is None:
            return False
        if not publication.changed:
            raise L1TurnProtocolError("native close did not publish a terminal record")
        try:
            if after_commit is not None:
                after_commit()
        except Exception:
            self.l1_store.turns.rollback_native_record(publication)
            raise
        return True

    def _closed_l1_record(self, turn_id: str, state: L1TurnState) -> L1TurnIR:
        value = self.l1_store.turns.get(turn_id)
        if value is None or value.state != state:
            raise L1TurnProtocolError("native closure lost its terminal record")
        return value

    def settle_l1_turn(
        self,
        turn_id: str,
        *,
        after_commit: Callable[[], None] | None = None,
    ) -> L1TurnIR:
        if self.publish_native_l1_close(turn_id, L1CloseKind.SETTLE, after_commit=after_commit):
            return self._closed_l1_record(turn_id, L1TurnState.SETTLED)
        # F2: settlement must not rewrite messages the root's cut already
        # froze into L; consult the owner for the boundary freeze count.
        keep_prefix = self.history_root.boundary_keep_prefix(turn_id)
        return self._close_l1_turn_transactionally(
            turn_id,
            close=lambda current: current.settle(keep_prefix=keep_prefix),
            after_commit=after_commit,
        )

    def interrupt_l1_turn(
        self,
        turn_id: str,
        *,
        reason: str = "",
        context_messages: tuple[LLMMessageIR, ...] = (),
        after_commit: Callable[[], None] | None = None,
    ) -> L1TurnIR:
        if self.publish_native_l1_close(turn_id, L1CloseKind.INTERRUPT, reason=reason,
                                        context_messages=context_messages, after_commit=after_commit):
            return self._closed_l1_record(turn_id, L1TurnState.INTERRUPTED)
        return self._close_l1_turn_transactionally(
            turn_id,
            close=lambda current: current.append_user_contexts(context_messages).interrupt(reason=reason),
            after_commit=after_commit,
        )

    def abort_l1_turn(
        self,
        turn_id: str,
        *,
        reason: str = "",
        context_messages: tuple[LLMMessageIR, ...] = (),
        after_commit: Callable[[], None] | None = None,
    ) -> L1TurnIR:
        if self.publish_native_l1_close(turn_id, L1CloseKind.ABORT, reason=reason,
                                        context_messages=context_messages, after_commit=after_commit):
            return self._closed_l1_record(turn_id, L1TurnState.ABORTED)
        return self._close_l1_turn_transactionally(
            turn_id,
            close=lambda current: current.append_user_contexts(context_messages).abort(reason=reason),
            after_commit=after_commit,
        )

    def _close_l1_turn_transactionally(
        self,
        turn_id: str,
        *,
        close: Callable[[L1TurnIR], L1TurnIR],
        after_commit: Callable[[], None] | None,
    ) -> L1TurnIR:
        current = self.l1_store.active(turn_id)
        updated = close(current)
        self.l1_store.replace(updated)
        try:
            if after_commit is not None:
                after_commit()
        except Exception:
            self.l1_store.turns.restore_turn(current, expected=updated)
            raise
        return updated

    def l1_source_stamp(self) -> str:
        """Owner-issued stamp over the current ordered L1 turns."""
        return source_stamp_for_turns(self.l1_store.turns.turns)

    def commit_l1(self, request: MemoryCommitRequest) -> MemoryCommitResult:
        committed_transcript = normalize_l1_transcript(request.transcript)
        if not committed_transcript:
            return MemoryCommitResult(status=RuntimeStatus.SKIPPED, committed_transcript=[])
        protocol_error = l1_tool_protocol_validation_error(
            committed_transcript
        )
        if protocol_error:
            return MemoryCommitResult(
                status=RuntimeStatus.INVALID,
                committed_transcript=[],
                metadata={
                    "turn_id": request.turn_id,
                    "error": protocol_error,
                },
            )
        try:
            self.l1_store.append(committed_transcript)
        except Exception as exc:
            self.failed_commits.append(request)
            return MemoryCommitResult(
                status=RuntimeStatus.RETRY,
                committed_transcript=[],
                metadata={"turn_id": request.turn_id, "error": exception_report(exc),
                          "effect": "unknown", "retry": "reconcile_first"},
            )
        return MemoryCommitResult(
            status=RuntimeStatus.OK,
            committed_transcript=committed_transcript,
            metadata={"turn_id": request.turn_id},
        )

    async def acommit_l1(self, request: MemoryCommitRequest) -> MemoryCommitResult:
        return self.commit_l1(request)

    def build_pack(self, request: MemoryPackRequest) -> MemoryPack:
        hot_entries = []
        if self.l2_store is not None:
            provider = self._resolve_l3_provider()
            catalog = getattr(getattr(provider, "repository", None), "catalog", None)
            if catalog is not None:
                deleted = catalog.deleted_refs()
                self.remove_projected_entries([key for key, entry in self.l2_store.items.items()
                                               if key in deleted or entry.source_ref in deleted])
            hot_entries = self.l2_store.list_hot_entries()
        active_input_id = str(request.active_input_id or "").strip()
        selected = (self.l1_store.turns.select_native_history(active_input_id, preserve_scoped=request.preserve_scoped_instructions)
                    if request.native_history_projection and not request.include_l1_recent_context
                    else None)
        if request.include_summary_presentation:
            continuity = (self.l1_store.turns.continuity_for_identity(selected.continuity_identity)
                          if selected is not None and selected.continuity_identity is not None
                          else self.l1_store.turns.continuity)
            current_summary = continuity.entry if continuity is not None else None
            continuity_id = continuity.source_id if continuity is not None else ""
        else:
            current_summary = None
            continuity_id = (selected.continuity_id if selected is not None and selected.continuity_id is not None
                             else self.l1_store.turns.continuity_source_id)
        if selected is not None:
            valid_l1_items = []
            settled_turns: Sequence[L1TurnIR] = selected
        else:
            turns = self.l1_store.turns.turns
            valid_l1_items = [
                _transcript_from_turn(turn)
                for turn in turns
                if turn.state != L1TurnState.ACTIVE
            ] if request.include_l1_recent_context else []
            settled_turns = [
                turn
                for turn in turns
                if turn.state != L1TurnState.ACTIVE
                and not (
                    active_input_id
                    and str(turn.metadata.get("_pal_input_id") or "").strip()
                    == active_input_id
                )
            ]
        l1_recent_context = [
            message
            for message in flatten_l1_context(valid_l1_items)
            if not (
                active_input_id
                and str(
                    dict(getattr(message, "payload", {}) or {}).get(
                        "_pal_input_id"
                    )
                    or ""
                ).strip()
                == active_input_id
            )
        ]
        return MemoryPack(
            l1_recent_context=l1_recent_context,
            l1_turns=settled_turns,
            current_summary=current_summary,
            l2_working_memory=hot_entries,
            metadata={
                "continuity_id": continuity_id,
                "turn_kind": request.turn_kind,
                "task_id": request.task_id,
                "work_order_id": request.work_order_id,
                "active_input_id": active_input_id,
            },
        )

    async def abuild_pack(self, request: MemoryPackRequest) -> MemoryPack:
        return self.build_pack(request)

    def record_l3_recall(self, entries: list[L2Entry], hits: list[dict[str, Any]]) -> None:
        if self.l2_store is None:
            if self.role_recall_refs is not None:
                self.project_l3_entries(entries, touch=False)
            return
        hot, cool = [], []
        for entry, hit in zip(entries, hits, strict=True):
            group = hot if hit.get("scores", {}).get("final", 0) >= RECALL_PROMOTION_THRESHOLD else cool
            group.append(entry)
        if hot:
            self.project_l3_entries(hot, touch=True, top_of_mind=True)
        if cool:
            self.project_l3_entries(cool, touch=True, top_of_mind=False)

    def project_l3_entries(self, entries: list[L2Entry], *, touch: bool, top_of_mind: bool = True) -> None:
        ledger = self.role_recall_ledger
        if ledger is not None:
            ledger.record(entries)
        if self.l2_store is not None:
            self.project_l2_entries(entries, touch=touch, top_of_mind=top_of_mind)

    def project_l2_entries(self, entries: list[L2Entry], *, touch: bool, top_of_mind: bool = True) -> None:
        if self.l2_store is None:
            raise RuntimeError("L2 working memory is unavailable in this runtime")
        memory_entries = [entry for entry in entries if _is_memory_projection_entry(entry)]
        provider = self._resolve_l3_provider()
        catalog = getattr(getattr(provider, "repository", None), "catalog", None)
        if catalog is not None:
            deleted = catalog.deleted_refs()
            memory_entries = [entry for entry in memory_entries if entry.entry_id not in deleted and entry.source_ref not in deleted]
        evicted = self.l2_store.upsert_entries(memory_entries, touch=touch, top_of_mind=top_of_mind)
        self._retire_entries(evicted)

    def project_mutation(self, result: L3MutationResult) -> None:
        if result.projected_entry is None:
            return
        self.project_l3_entries([result.projected_entry], touch=True, top_of_mind=True)

    def remove_projected_entries(self, entry_ids: list[str]) -> None:
        removed = set(entry_ids)
        self.failed_retirements[:] = [entry for entry in self.failed_retirements
                                      if entry.entry_id not in removed and entry.source_ref not in removed]
        ledger = self.role_recall_ledger
        if ledger is not None:
            ledger.remove_refs(removed)
        if self.l2_store is None:
            return
        for entry_id in entry_ids:
            self.l2_store.items.pop(entry_id, None)
            self.l2_store.top_of_mind_refs = [value for value in self.l2_store.top_of_mind_refs if value != entry_id]
            self.l2_store.heat_registry.pop(entry_id, None)

    def soft_reset(self) -> None:
        # Publish the cut/incarnation with the physical clear, not after a
        # separate direct clear that leaves a stale cut visible to listeners.
        root = self._history_root
        turns = self.l1_store.turns
        if root is not None and root.store is turns:
            root.reset()
        else:
            turns.clear()
            if root is not None:
                root.reset()  # also fence an old, replaced store's producers
        self._conversation_turns.clear()
        self._conversation_times.clear()
        self.clear_generation_projection()
        self.context_epoch = int(self.context_epoch) + 1

    async def asoft_reset(self) -> None:
        self.soft_reset()

    def _retire_entries(self, entries: list[L2Entry]) -> int:
        retireable = [entry for entry in entries if _should_retire_entry(entry)]
        if not retireable:
            return 0
        try:
            provider = self._resolve_l3_provider()
        except Exception:
            self.failed_retirements.extend(retireable)
            raise
        if provider is None:
            self.failed_retirements.extend(retireable)
            return 0
        try:
            result = provider.retire_entries(retireable)
        except Exception:
            self.failed_retirements.extend(retireable)
            return 0
        if result.status != RuntimeStatus.OK:
            self.failed_retirements.extend(retireable)
            return 0
        return len(retireable)

    def remember_case(self, case: MemoryCase) -> L3MutationResult:
        """Persist a case, then project only the provider's committed result."""
        provider = self._resolve_l3_provider()
        if provider is None:
            return L3MutationResult(status="unavailable", document_id="",
                                    metadata={"reason": "No active L3 provider"})
        result = provider.commit(L3CommitRequest(
            kind="case", canonical_key=case.canonical_key, title=case.title,
            summary=case.result, topics=list(case.topics), payload=dict(case.metadata),
            search_text=f"Situation: {case.situation}\nTask: {case.task}\nAction: {case.action}\nResult: {case.result}",
            situation_text=case.situation, task_text=case.task,
            action_text=case.action, result_text=case.result))
        if result.status == RuntimeStatus.OK:
            self.project_mutation(result)
        return result

    def _resolve_l3_provider(self):
        if self.l3_selector is None:
            return None
        return self.l3_selector.resolve()


def _normalize_l2_entry(entry: L2Entry) -> L2Entry:
    payload = dict(entry.payload or {})
    kind = str(entry.kind or "").strip().lower() or "fact"
    scope = str(entry.scope or "system").strip() or "system"
    title = str(entry.title or "").strip()
    summary = str(entry.summary or "").strip()
    rendered = str(entry.rendered or "").strip()
    search_text = str(entry.search_text or "").strip()
    source_kind = str(entry.source_kind or "l3_recall").strip() or "l3_recall"
    candidate_state = str(entry.candidate_state or "candidate").strip() or "candidate"
    source_ref = str(entry.source_ref or "").strip()
    touched_at = str(entry.touched_at or "").strip() or utc_now()
    canonical_key = str(entry.canonical_key or "").strip() or None
    dedupe_fingerprint = str(entry.dedupe_fingerprint or "").strip() or None

    if kind == "summary":
        title = title or SUMMARY_TITLE
        summary = summary or rendered
        rendered = rendered or summary
        search_text = search_text or summary
        return L2Entry(
            entry_id=SUMMARY_ENTRY_ID,
            kind="summary",
            scope=scope,
            task_id=entry.task_id,
            title=title,
            summary=summary,
            source_kind=source_kind,
            source_ref=source_ref,
            candidate_state="stable",
            touched_at=touched_at,
            rendered=rendered,
            search_text=search_text,
            canonical_key=canonical_key,
            dedupe_fingerprint=dedupe_fingerprint,
            payload=payload,
        )

    if kind not in {"fact", "case"}:
        kind = "fact"
    rendered = rendered or _render_entry(kind=kind, title=title, summary=summary, payload=payload)
    search_text = search_text or _search_text_from_entry(kind=kind, title=title, summary=summary, payload=payload)
    dedupe_fingerprint = dedupe_fingerprint or _stable_entry_fingerprint(
        kind=kind,
        scope=scope,
        task_id=entry.task_id,
        title=title,
        summary=summary,
        payload=payload,
        canonical_key=canonical_key,
    )
    entry_id = str(entry.entry_id or "").strip() or f"l2_{kind}_{dedupe_fingerprint[:12]}"
    return L2Entry(
        entry_id=entry_id,
        kind=kind,
        scope=scope,
        task_id=entry.task_id,
        title=title,
        summary=summary,
        source_kind=source_kind,
        source_ref=source_ref,
        candidate_state=candidate_state,
        touched_at=touched_at,
        rendered=rendered,
        search_text=search_text,
        canonical_key=canonical_key,
        dedupe_fingerprint=dedupe_fingerprint,
        payload=payload,
    )


def _render_entry(*, kind: str, title: str, summary: str, payload: dict[str, Any]) -> str:
    if kind == "case":
        situation = str(payload.get("situation") or payload.get("situation_text") or "").strip()
        task_text = str(payload.get("task") or payload.get("task_text") or "").strip()
        action = str(payload.get("action") or payload.get("action_text") or "").strip()
        result = str(payload.get("result") or payload.get("result_text") or "").strip()
        parts = [
            summary,
            f"Situation: {situation}" if situation else "",
            f"Task: {task_text}" if task_text else "",
            f"Action: {action}" if action else "",
            f"Result: {result}" if result else "",
        ]
        rendered = "\n".join(part for part in parts if part)
        return rendered.strip() or title
    return (summary or title).strip()


def _search_text_from_entry(*, kind: str, title: str, summary: str, payload: dict[str, Any]) -> str:
    if kind == "case":
        parts = [
            title,
            summary,
            str(payload.get("situation") or payload.get("situation_text") or "").strip(),
            str(payload.get("task") or payload.get("task_text") or "").strip(),
            str(payload.get("action") or payload.get("action_text") or "").strip(),
            str(payload.get("result") or payload.get("result_text") or "").strip(),
        ]
    else:
        parts = [title, summary]
        fact_text = str(payload.get("fact_text") or "").strip()
        if fact_text:
            parts.append(fact_text)
    return "\n".join(part for part in parts if part).strip()


def _stable_entry_fingerprint(
    *,
    kind: str,
    scope: str,
    task_id: str | None,
    title: str,
    summary: str,
    payload: dict[str, Any],
    canonical_key: str | None,
) -> str:
    normalized = {
        "canonical_key": canonical_key or "",
        "kind": kind,
        "payload": payload,
        "scope": scope,
        "summary": summary,
        "task_id": task_id or "",
        "title": title,
    }
    blob = json.dumps(normalized, ensure_ascii=True, sort_keys=True, separators=(",", ":"))
    return hashlib.sha256(blob.encode("utf-8")).hexdigest()


def _counts_against_l2_capacity(entry: L2Entry) -> bool:
    return entry.kind in {"fact", "case"}


def _is_summary_entry(entry: L2Entry) -> bool:
    return entry.kind == "summary" or entry.entry_id == SUMMARY_ENTRY_ID


def _is_summary_entry_by_id(entry_id: str) -> bool:
    return entry_id == SUMMARY_ENTRY_ID


def _should_retire_entry(entry: L2Entry) -> bool:
    if entry.kind not in {"fact", "case"}:
        return False
    if entry.candidate_state != "stable":
        return False
    # A successful explicit L3 commit already persisted this projection.
    # Eviction must not remember it again (especially cases without event IDs).
    return entry.source_kind not in {"l3_recall", "explicit_commit"}


def _is_memory_projection_entry(entry: L2Entry) -> bool:
    kind = str(getattr(entry, "kind", "") or "").strip()
    scope = str(getattr(entry, "scope", "") or "").strip()
    source_kind = str(getattr(entry, "source_kind", "") or "").strip()
    return scope != "behavior" and kind != "behavior_rule" and source_kind != "behavior_advice"


def _transcript_turn_id(transcript: list[L1TranscriptMessage]) -> str:
    for message in transcript:
        value = str(dict(message.payload or {}).get("_pal_turn_id") or "").strip()
        if value:
            return value
    return ""


def _turn_from_transcript(turn_id: str, transcript: list[L1TranscriptMessage]) -> L1TurnIR:
    messages: list[LLMMessageIR] = []
    for item in transcript:
        role = MessageRole(str(item.role or "user"))
        metadata = dict(item.payload or {})
        parts: list[Any] = []
        if item.content:
            parts.append(TextPartIR(str(item.content)))
        if role == MessageRole.ASSISTANT:
            for call in item.tool_calls or ():
                function = call.get("function") if isinstance(call, dict) else None
                function = function if isinstance(function, dict) else call
                if not isinstance(function, dict):
                    continue
                raw = function.get("arguments") or function.get("args") or {}
                if isinstance(raw, str):
                    try:
                        raw = json.loads(raw)
                    except json.JSONDecodeError:
                        raw = {}
                parts.append(
                    new_tool_call(
                        name=str(function.get("name") or ""),
                        arguments=dict(raw) if isinstance(raw, dict) else {},
                        call_id=str(call.get("id") or call.get("call_id") or "") or None,
                    )
                )
        elif role == MessageRole.TOOL:
            call_id = str(item.tool_call_id or "").strip()
            if call_id:
                result_state = metadata.get("_pal_result_state")
                result_state = (
                    dict(result_state)
                    if isinstance(result_state, dict)
                    else {}
                )
                parts.append(
                    ToolResultIR(
                        call_id=call_id,
                        name=str(metadata.get("tool_name") or "tool"),
                        content=str(item.content or ""),
                        ok=bool(result_state.get("ok", True)),
                        status=str(
                            result_state.get("kind")
                            or result_state.get("status")
                            or "ok"
                        ),
                        structured=result_state or None,
                        snapshot_refs=tuple(ResultSnapshotRef.from_dict(r) for r in result_state.get("snapshot_refs", ())),
                        replay_result_ref=str(
                            result_state.get("replay_result_ref") or ""
                        ),
                        effect=next((item for item in EffectOutcome
                                     if item.value == result_state.get("effect")), None),
                    )
                )
        messages.append(
            LLMMessageIR(
                role=role,
                parts=tuple(parts),
                semantic_kind=str(item.kind or ""),
                instruction_scope=InstructionScopeIR(metadata.pop("_pal_instruction_scope", "persistent")),
                metadata=metadata,
            )
        )
    active = L1TurnIR(turn_id=turn_id, messages=tuple(messages))
    if active.pending_call_ids:
        raise L1TurnProtocolError("legacy L1 transcript contains unresolved tool calls")
    return active.settle()


def _transcript_from_turn(turn: L1TurnIR) -> list[L1TranscriptMessage]:
    transcript: list[L1TranscriptMessage] = []
    for message in turn.messages:
        payload: dict[str, Any] = _mutable_mapping(message.metadata)
        if message.instruction_scope != InstructionScopeIR.PERSISTENT:
            payload["_pal_instruction_scope"] = message.instruction_scope.value
        tool_calls = None
        if message.tool_calls:
            tool_calls = [
                {
                    "id": call.call_id,
                    "type": "function",
                    "function": {
                        "name": call.name,
                        "arguments": json.dumps(_mutable_mapping(call.arguments), ensure_ascii=False),
                    },
                }
                for call in message.tool_calls
            ]
        results = [part for part in message.parts if isinstance(part, ToolResultIR)]
        if results:
            result = results[0]
            payload["tool_name"] = result.name
            structured = (
                dict(result.structured)
                if isinstance(result.structured, Mapping)
                else {}
            )
            payload["_pal_result_state"] = {
                "ok": bool(result.ok),
                "kind": str(structured.get("kind") or result.status or "ok"),
                "effect": result.effect.value if result.effect is not None else str(structured.get("effect") or ""),
                "replay_result_ref": result.replay_result_ref,
                "snapshot_refs": [r.to_dict() for r in result.snapshot_refs],
            }
            transcript.append(
                L1TranscriptMessage(
                    role="tool",
                    content=result.content,
                    kind=message.semantic_kind or L1MessageKind.TOOL_RESULT,
                    tool_call_id=result.call_id,
                    payload=payload,
                )
            )
        else:
            artifact_refs = [
                part for part in message.parts if isinstance(part, ArtifactRefPartIR)
            ]
            content = message.text
            if artifact_refs:
                summaries = [
                    f"[artifact {ref.artifact_id}: {ref.file_name or '<unknown>'}; "
                    f"kind={ref.kind or '<unknown>'}; status={ref.status or 'unavailable'}; "
                    f"summary={ref.summary or '<none>'}]"
                    for ref in artifact_refs
                ]
                content = "\n".join([item for item in (content, *summaries) if item])
                payload["artifact_refs"] = [
                    {
                        "artifact_id": ref.artifact_id,
                        "kind": ref.kind,
                        "file_name": ref.file_name,
                        "summary": ref.summary,
                        "status": ref.status,
                    }
                    for ref in artifact_refs
                ]
            transcript.append(
                L1TranscriptMessage(
                    role=message.role.value,
                    content=content,
                    kind=message.semantic_kind,
                    tool_calls=tool_calls,
                    payload=payload,
                )
            )
    return transcript


def _mutable_mapping(value: Mapping[Any, Any]) -> dict[Any, Any]:
    return {key: _mutable_value(item) for key, item in value.items()}


def _mutable_value(value: Any) -> Any:
    if isinstance(value, Mapping):
        return _mutable_mapping(value)
    if isinstance(value, (list, tuple)):
        return [_mutable_value(item) for item in value]
    if isinstance(value, (set, frozenset)):
        return [_mutable_value(item) for item in value]
    return value
