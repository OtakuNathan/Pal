from __future__ import annotations

from pal.shared.tool_protocol import ToolContextMessageIR, ToolResultIR, ToolSuccessHint
from pal.shared import IntrospectionCall, IntrospectionResult
from pal.shared.ports import PortKey
from pal.memory.history_contracts import HistoryReadPort, HistoryRootPort, OpeningEffortPolicy
from pal.memory.backend_contracts import SqliteGenerationPort

from abc import ABC, abstractmethod
from collections.abc import Callable, Iterable, Iterator, Sequence
from dataclasses import dataclass, field
from enum import IntEnum, StrEnum
from typing import Any, Protocol, runtime_checkable

if False:  # pragma: no cover - typing-only names without runtime import cycles
    from pal.llm.ir import NativeControlHistory
    from pal.llm.ir import LLMMessageIR, NativeAssistantDelta, LLMRequestIR, NativeHistoryBatch, NativeRightMessages
    from pal.memory.native_selection import NativeSettledHistory
    from pal.foundation.native_ir_pin import NativeIRPin
    from pal.llm.compaction_engine import CompactionSnapshot, CompactionClockKind, CompactionCommitHooks
    from pal.memory.history_contracts import LeftSnapshot
    from pal.memory.turn_ir import L1TurnIR
    from pal.memory.compaction_candidate import CompactionCandidate
    from pal.memory.native_selection import NativeActiveTurn
    from pal.memory.turn_storage import NativeToolPublication
    from pal.memory.context_view import L1ContextView
    from pal.memory.visibility_values import PreamblePin, RoundSafetyEvidence

from pal.foundation import (
    DEFAULT_GHOST_TTL,
    DEFAULT_HOT_TTL,
    MAX_RENEWAL_COUNT,
    HeatLevel,
    HeatState,
)


# -- L2 Heat State Machine --
L2HeatLevel = HeatLevel
L2HeatState = HeatState


@dataclass(frozen=True, slots=True)
class RegisteredOpeningBody:
    handle: object
    semantic_kind: str
    read: Callable[[], LLMMessageIR]


@dataclass(frozen=True, slots=True)
class OpeningInput:
    user_text: str
    user_message: LLMMessageIR | None
    metadata: dict[str, Any]
    conversation_timestamp: str | None
    effort_update: dict[str, Any] | None
    registered_body: RegisteredOpeningBody | None = None

    def authored_message(self) -> LLMMessageIR | None:
        return self.registered_body.read() if self.registered_body is not None else self.user_message


class RegisteredOpeningOwner(ABC):
    """Memory owners opting in to a detached, read-on-demand opening body."""

    def try_publish_opening(self, turn_id: str, opening: OpeningInput, *, effort: OpeningEffortPolicy | None = None) -> bool:
        return False

    @abstractmethod
    def admit_l1_turn(self, turn_id: str, opening: OpeningInput) -> None: ...


class NativeControlHistoryOwner(ABC):
    """Optional exact native model-switch history, no base-port change."""

    @abstractmethod
    def native_control_history(self) -> "NativeControlHistory | None": ...


class StandaloneRequestSeedOwner(ABC):
    """Optional memory capability for projecting an installed seed through native history."""

    @abstractmethod
    def standalone_request_seed(self, source_id: str, settled: NativeSettledHistory,
                                stable: Sequence[LLMMessageIR], right: tuple[LLMMessageIR, ...] | NativeRightMessages
                                ) -> tuple[NativeHistoryBatch, Callable[[], LLMMessageIR]] | None: ...


class OpeningPublishedError(RuntimeError):
    """The opening reached L1 before its reference observer failed."""


@dataclass(frozen=True, slots=True)
class RegisteredInterjectionPrefix:
    handle: object
    count: int


@runtime_checkable
class RegisteredInterjectionPublisher(Protocol):
    def publish_registered_interjection(self, turn_id: str, prefix: RegisteredInterjectionPrefix,
        members: tuple[tuple["LLMMessageIR", str], ...], *, track_sources: bool) -> bool: ...


class InterjectionRejectedError(RuntimeError):
    """The native owner refused to prepare the prefix before any L1 publication."""

    def __init__(self, kind: str, diagnostic: str) -> None:
        super().__init__(diagnostic)
        self.kind = kind


class InterjectionPublishedError(RuntimeError):
    """L1 published the complete prefix before an observer failed."""


class L3RecallView(StrEnum):
    SUMMARY = "summary"
    ORIGIN = "origin"


class L1MessageKind(StrEnum):
    USER_REQUEST = "user_request"
    ASSISTANT_REPLY = "assistant_reply"
    ASSISTANT_TOOL_CALL = "assistant_tool_call"
    TOOL_RESULT = "tool_result"
    TURN_INTERRUPTED = "turn_interrupted"
    TURN_ABORTED = "turn_aborted"
    RUNTIME_CONTEXT_MEMORY = "runtime_context_memory"
    RUNTIME_CONTEXT_BEHAVIOR = "runtime_context_behavior"
    RUNTIME_CONTEXT_SKILL = "runtime_context_skill"
    RUNTIME_CONTEXT_ARTIFACT = "runtime_context_artifact"
    RUNTIME_CONTEXT_SUMMARY = "runtime_context_summary"


RECALL_PROMOTION_THRESHOLD = 0.3


@dataclass(frozen=True)
class L1TranscriptMessage:
    role: str
    content: str
    kind: L1MessageKind | str = ""
    tool_calls: list[dict[str, Any]] | None = None
    tool_call_id: str | None = None
    payload: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True)
class MemoryQuery:
    level: str = "warm"
    queries: list[str] = field(default_factory=list)
    task_id: str | None = None
    topic_scope: list[str] = field(default_factory=list)
    limit: int = 8
    kind: str | None = None
    scope: str | None = None
    view: L3RecallView = L3RecallView.SUMMARY
    mem_ref: str | None = None


@dataclass(frozen=True)
class L2Entry:
    entry_id: str
    kind: str
    scope: str
    title: str
    summary: str
    task_id: str | None = None
    source_kind: str = "l3_recall"
    source_ref: str = ""
    candidate_state: str = "candidate"
    touched_at: str = ""
    rendered: str = ""
    search_text: str = ""
    canonical_key: str | None = None
    dedupe_fingerprint: str | None = None
    payload: dict[str, Any] = field(default_factory=dict)
    heat_state: L2HeatState | None = None


@dataclass(frozen=True)
class L3RecallResult:
    hits: list[dict[str, Any]] = field(default_factory=list)
    projected_entries: list[L2Entry] = field(default_factory=list)
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True)
class L3CommitRequest:
    kind: str
    mutation_id: str | None = None
    title: str = ""
    summary: str = ""
    search_text: str = ""
    scope: str = "system"
    task_id: str | None = None
    canonical_key: str | None = None
    dedupe_fingerprint: str | None = None
    payload: dict[str, Any] = field(default_factory=dict)
    topics: list[str] = field(default_factory=list)
    situation_text: str = ""
    task_text: str = ""
    action_text: str = ""
    result_text: str = ""


@dataclass(frozen=True)
class MemoryCase:
    canonical_key: str
    title: str
    situation: str
    task: str
    action: str
    result: str
    topics: tuple[str, ...] = ()
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True)
class L3CorrectRequest:
    document_id: str
    mutation_id: str | None = None
    title: str | None = None
    summary: str | None = None
    search_text: str | None = None
    payload_patch: dict[str, Any] = field(default_factory=dict)
    topics: list[str] | None = None
    situation_text: str | None = None
    task_text: str | None = None
    action_text: str | None = None
    result_text: str | None = None


@dataclass(frozen=True)
class L3DeleteRequest:
    document_id: str
    reason: str = ""
    mutation_id: str | None = None


@dataclass(frozen=True)
class L3MutationResult:
    status: str
    document_id: str
    hit: dict[str, Any] = field(default_factory=dict)
    projected_entry: L2Entry | None = None
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True)
class L3BatchCommitRequest:
    batch_id: str
    items: tuple[L3CommitRequest, ...]


@dataclass(frozen=True)
class L3BatchCommitResult:
    status: str
    results: tuple[L3MutationResult, ...] = ()
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True, slots=True)
class L3BatchReceipt:
    request_hash: str
    results_json: str


class L3ReviewProviderPort(Protocol):
    """Provider-owned receipt lookup and atomic review submission."""

    def read_batch_receipt(self, batch_id: str) -> L3BatchReceipt | None: ...

    def commit_review_batch(self, request: L3BatchCommitRequest,
                            source_refs: tuple[str, ...]) -> L3BatchCommitResult: ...


@dataclass(frozen=True)
class L3RetireResult:
    status: str
    document_ids: list[str] = field(default_factory=list)
    reused_document_ids: list[str] = field(default_factory=list)
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True)
class MemoryPackRequest:
    turn_kind: str = "chat"
    task_id: str | None = None
    work_order_id: str | None = None
    active_input_id: str | None = None
    include_l1_recent_context: bool = True
    native_history_projection: bool = False
    preserve_scoped_instructions: bool = False
    # Internal history consumers can request only the published summary
    # identity; the ordinary public pack still includes presentation.
    include_summary_presentation: bool = True


@dataclass(frozen=True)
class MemoryPack:
    l1_recent_context: list[L1TranscriptMessage] = field(default_factory=list)
    l1_turns: Sequence["L1TurnIR"] = field(default_factory=list)
    current_summary: L2Entry | None = None
    l2_working_memory: list[L2Entry] = field(default_factory=list)
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True)
class MemoryCompactRequest:
    """Removed with the v2 whole-source install path (capture_left is the
    only capture producer).  Kept as a named tombstone so stale imports fail
    loudly with a clear AttributeError instead of an opaque missing name."""

    __slots__ = ()


@dataclass(frozen=True)
class CompactionReceipt:
    """The single durable install fact for one compaction transaction."""

    op_id: str
    status: str
    epoch_before: int
    epoch_after: int
    summary_source_id: str
    source_stamp: str
    successor_turn_id: str
    successor_revision: int
    removed_turn_ids: tuple[str, ...]
    removed_result_refs: tuple[str, ...]
    cleanup_status: str = "ok"
    created_at: str = ""


@dataclass(frozen=True)
class MemoryCompactResult:
    summary: str
    projected_entries: list[L2Entry] = field(default_factory=list)
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True)
class MemoryCommitRequest:
    turn_id: str
    transcript: list[L1TranscriptMessage] = field(default_factory=list)
    metadata: dict[str, Any] = field(default_factory=dict)


@dataclass(frozen=True)
class MemoryCommitResult:
    status: str
    committed_transcript: list[L1TranscriptMessage] = field(default_factory=list)
    metadata: dict[str, Any] = field(default_factory=dict)


class L1Store(Protocol):
    def append(self, item: list[L1TranscriptMessage]) -> None:
        ...


class L2Store(Protocol):
    def list_entries(self) -> list[L2Entry]:
        ...


class L3ProviderPort(Protocol):
    provider_id: str
    mounted: bool

    @property
    def generation_port(self) -> SqliteGenerationPort | None: ...

    @property
    def review_port(self) -> L3ReviewProviderPort | None: ...

    def attach(self, call: IntrospectionCall) -> IntrospectionResult: ...

    def detach(self, call: IntrospectionCall) -> IntrospectionResult: ...

    def inspect(self) -> dict[str, Any]:
        ...

    def recall(self, query: MemoryQuery) -> L3RecallResult:
        ...

    def commit(self, request: L3CommitRequest) -> L3MutationResult:
        ...

    def commit_batch(self, request: L3BatchCommitRequest) -> L3BatchCommitResult:
        ...

    def correct(self, request: L3CorrectRequest) -> L3MutationResult:
        ...

    def delete(self, request: L3DeleteRequest) -> L3MutationResult:
        ...

    def retire_entries(self, entries: list[L2Entry]) -> L3RetireResult:
        ...

    def refresh_indexes(self, *, limit: int = 8, retry_failed: bool = False) -> dict[str, Any]:
        ...


L3ProviderResolver = Callable[[str], L3ProviderPort]


class L1CloseKind(IntEnum):
    SETTLE = 1
    INTERRUPT = 2
    ABORT = 3


@runtime_checkable
class ToolHintPublicationPort(Protocol):
    """Optional owner-side success guidance, independent of legacy memory ports."""

    def publish_hinted_l1_tool_result(self, turn_id: str, result: ToolResultIR, hint: ToolSuccessHint,
                                      *, rollback: bool) -> "NativeToolPublication | None": ...

    def append_hinted_l1_tool_result(self, turn_id: str, result: ToolResultIR, hint: ToolSuccessHint) -> "L1TurnIR": ...


class HandoffIds(Protocol):
    def __contains__(self, item: object) -> bool: ...
    def __iter__(self) -> Iterator[str]: ...
    def __len__(self) -> int: ...
    def add(self, value: str) -> None: ...
    def update(self, *values: Iterable[str]) -> None: ...
    def difference_update(self, *values: Iterable[str]) -> None: ...


class MemoryServicePort(Protocol):
    def remember_case(self, case: MemoryCase) -> L3MutationResult: ...

    def register_l3_provider(self, provider: L3ProviderPort) -> None: ...

    def validate_l3_provider(self, provider: L3ProviderPort, *, module_id: str) -> None: ...

    def unregister_l3_provider(self, provider: L3ProviderPort) -> None: ...

    def borrow_context(self) -> MemoryServicePort: ...

    def begin_left_compaction(self, run_id: str, *, reason: str,
        parent_turn_id: str = "", deadline_at: float | None = None,
        include_completed_tail: bool = False, allow_summary: bool = False) -> LeftSnapshot: ...

    def capture_compaction(self, left_snapshot: LeftSnapshot, *, target_input_budget: int,
        reserved_output_tokens: int, clock_kind: CompactionClockKind, clock_value: int,
        metadata: dict[str, Any] | None = None, replay_request: LLMRequestIR | None = None,
        next_request: LLMRequestIR | None = None, replay_dialect: str = "",
        replay_wire_shape: str = "") -> CompactionSnapshot: ...

    async def install_compaction(self, snapshot: CompactionSnapshot, *, summary_entry: L2Entry | CompactionCandidate,
        after_commit: Callable[[], None] | None = None, commit_guard: Callable[[], bool] | None = None,
        commit_hooks: CompactionCommitHooks | None = None) -> MemoryCompactResult | Exception: ...

    def compaction_result(self, run_id: str) -> MemoryCompactResult | None: ...

    def close_compaction(self, run_id: str, *, cancelled: bool, reason: str) -> None: ...

    def cancel_active_compaction(self, *, reason: str) -> Any: ...

    def interrupt_compaction_for_turn(self, turn_id: str | None) -> str: ...

    def prepare_l1_prompt_context_record(self, turn_id: str, stable: Sequence[LLMMessageIR],
        candidates: list[dict[str, Any]], *, boundary: str,
        checklist: dict[str, Any] | None = None,
        settled_turns: Sequence[L1TurnIR] = (), freeze_preamble: bool = False) -> tuple[tuple[LLMMessageIR, ...], L1TurnIR | NativeActiveTurn]: ...

    def prepare_l1_prompt_context(self, turn_id: str, stable: list[LLMMessageIR],
        candidates: list[dict[str, Any]], *, boundary: str,
        checklist: dict[str, Any] | None = None,
        settled_turns: Sequence[L1TurnIR] = (), freeze_preamble: bool = False) -> tuple[tuple[LLMMessageIR, ...], L1TurnIR]: ...

    @property
    def history(self) -> HistoryReadPort: ...

    @property
    def history_root(self) -> HistoryRootPort: ...

    def tick_heat(self) -> None: ...

    def left_transcripts(self) -> list[list[L1TranscriptMessage]]: ...

    def settled_transcripts(self) -> list[list[L1TranscriptMessage]]: ...

    def l2_entries(self) -> tuple[L2Entry, ...]: ...

    def upsert_l2_entries(self, entries: list[L2Entry], *, touch: bool, top_of_mind: bool = False) -> list[L2Entry]: ...

    def admit_l1_turn(self, turn_id: str, opening: OpeningInput) -> None: ...

    def begin_l1_turn(
        self,
        turn_id: str,
        *,
        user_text: str = "",
        user_message: "LLMMessageIR | None" = None,
        metadata: dict[str, Any] | None = None,
    ) -> "L1TurnIR":
        ...

    def has_successful_tool(self, alias: str) -> bool: ...

    def frozen_preamble_value(self) -> PreamblePin | None: ...

    def frozen_preamble(self) -> tuple[LLMMessageIR, ...] | None: ...

    def round_safety(self, turn_id: str) -> RoundSafetyEvidence: ...

    def active_l1_record(self, turn_id: str) -> "L1TurnIR | NativeActiveTurn | None": ...

    def has_active_l1_turn(self, turn_id: str) -> bool: ...

    def active_l1_turn(self, turn_id: str) -> "L1TurnIR | None":
        ...

    def publish_native_l1_user(self, turn_id: str, message: "LLMMessageIR") -> bool: ...

    def publish_native_interjection(self, turn_id: str, members: tuple[tuple["LLMMessageIR", str], ...], *, track_sources: bool) -> bool: ...

    def publish_native_l1_user_contexts(
        self, turn_id: str, messages: tuple["LLMMessageIR", ...], *, coverage_namespace: str = "",
        coverage: dict[str, Any] | None = None, expected_revision: int | None = None,
    ) -> bool: ...

    def publish_native_l1_tool_contexts(
        self, turn_id: str, pin: "NativeIRPin", groups: tuple[tuple[ToolContextMessageIR, ...], ...],
    ) -> bool: ...

    def publish_native_l1_prompt_contexts(
        self, turn_id: str, messages: tuple["LLMMessageIR", ...], state: dict[str, Any] | None,
        *, expected_revision: int,
    ) -> bool: ...

    def append_l1_user(
        self,
        turn_id: str,
        message: "LLMMessageIR",
    ) -> "L1TurnIR":
        ...

    async def append_interjection(self, turn_id: str, message: LLMMessageIR) -> L1TurnIR: ...

    @property
    def background_handoff_ids(self) -> HandoffIds: ...

    def append_l1_user_contexts(
        self,
        turn_id: str,
        messages: tuple["LLMMessageIR", ...],
        *, coverage_namespace: str = "", coverage: dict[str, Any] | None = None,
        expected_revision: int | None = None,
    ) -> "L1TurnIR":
        ...

    def append_l1_prompt_contexts(self, turn_id: str, messages: tuple["LLMMessageIR", ...],
                                  state: dict[str, Any], *, expected_revision: int) -> "L1TurnIR":
        ...

    def l1_context_view(self, active_turn_id: str, settled_turns: Sequence[L1TurnIR] | None = None) -> "L1ContextView":
        ...

    def project_continuity(self, messages: list["LLMMessageIR"]) -> list["LLMMessageIR"]:
        ...

    def contains_l1_message(self, turn_id: str, message_id: str) -> bool:
        ...

    def stream_native_delta(self, turn_id: str, delta: "NativeAssistantDelta") -> bool:
        ...

    def stream_native_response(self, turn_id: str, message: "LLMMessageIR", *, provisional: bool = False) -> bool:
        ...

    def stream_l1_assistant(self, turn_id: str, message: "LLMMessageIR") -> None:
        ...

    def record_conversation_reply(self, turn_id: str, text: str, *, timestamp: str, partial: bool = False) -> None:
        ...

    def upsert_l1_assistant(self, turn_id: str, message: "LLMMessageIR") -> "L1TurnIR":
        ...

    def discard_l1_assistant(self, turn_id: str, message_id: str) -> "L1TurnIR":
        ...

    def publish_native_l1_discard(self, turn_id: str, message_id: str, *, if_present: bool = False) -> bool:
        ...

    def publish_native_l1_close(self, turn_id: str, kind: L1CloseKind, *, reason: str = "",
                                context_messages: tuple["LLMMessageIR", ...] = (),
                                filter_committed: bool = False,
                                after_commit: Callable[[], None] | None = None) -> bool:
        ...

    def publish_native_l1_tool_result(self, turn_id: str, result: "ToolResultIR",
                                      *, rollback: bool) -> "NativeToolPublication | None":
        ...

    def rollback_native_l1_tool_result(self, publication: "NativeToolPublication") -> None:
        ...

    def append_l1_tool_result(self, turn_id: str, result: "ToolResultIR") -> "L1TurnIR":
        ...

    def rollback_l1_tool_result(
        self,
        turn_id: str,
        *,
        previous: "L1TurnIR",
        call_id: str,
    ) -> "L1TurnIR":
        ...

    def settle_l1_turn(
        self,
        turn_id: str,
        *,
        after_commit: Callable[[], None] | None = None,
    ) -> "L1TurnIR":
        ...

    def interrupt_l1_turn(
        self,
        turn_id: str,
        *,
        reason: str = "",
        context_messages: tuple["LLMMessageIR", ...] = (),
        after_commit: Callable[[], None] | None = None,
    ) -> "L1TurnIR":
        ...

    def abort_l1_turn(
        self,
        turn_id: str,
        *,
        reason: str = "",
        context_messages: tuple["LLMMessageIR", ...] = (),
        after_commit: Callable[[], None] | None = None,
    ) -> "L1TurnIR":
        ...

    def commit_l1(self, request: MemoryCommitRequest) -> MemoryCommitResult:
        ...

    async def acommit_l1(self, request: MemoryCommitRequest) -> MemoryCommitResult:
        ...

    def build_pack(self, request: MemoryPackRequest) -> MemoryPack:
        ...

    async def abuild_pack(self, request: MemoryPackRequest) -> MemoryPack:
        ...

    def project_l2_entries(self, entries: list[L2Entry], *, touch: bool, top_of_mind: bool = True) -> None:
        ...

    def project_l3_entries(self, entries: list[L2Entry], *, touch: bool, top_of_mind: bool = True) -> None:
        ...

    def soft_reset(self) -> None:
        ...

    async def asoft_reset(self) -> None:
        ...


MEMORY = PortKey[MemoryServicePort]("memory:memory", MemoryServicePort)
