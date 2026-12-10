"""History ownership data and read/transaction ports, independent of storage."""
from __future__ import annotations

from dataclasses import dataclass, field
from enum import StrEnum
from typing import Any, Callable, Iterable, Mapping, NamedTuple, Protocol, TYPE_CHECKING
from uuid import uuid4

from pal.llm.compaction import is_native_window
from pal.llm.ir import LLMMessageIR, NativeHistoryBatch
from pal.memory.native_submission import NativeDiagnosticRight, FrozenReplayFacts, NativeFrozenSource, NativeFrozenSpan, NativeSubmissionMessages
from pal.shared.tool_protocol import ToolResultIR
from pal.shared.result_snapshot import NativeHistoryReferenceFacts, NativeHistoryReplacementFacts

if TYPE_CHECKING:
    from pal.memory.turn_ir import L1TurnIR
    from pal.memory.native_selection import NativeActiveSelection, NativeActiveTurn
    from pal.memory.continuity import Continuity


class HistoryRootError(RuntimeError):
    """Base error carrying identity facts, never a bare ERROR string."""

    def __init__(self, message: str, **detail: Any) -> None:
        super().__init__(message)
        self.detail: dict[str, Any] = dict(detail)

    def __repr__(self) -> str:  # pragma: no cover - debugging aid
        return f"{type(self).__name__}({self.detail or str(self)})"


class CompactLaneBusy(HistoryRootError):
    """A second compact run cannot open while one is live (I06)."""


class NoBeneficialCompaction(HistoryRootError):
    """L is empty or already the minimal summary seed (L08)."""


class FrozenLeftDuringCompact(HistoryRootError):
    """The cut cannot move while a compact run is live (I04, F05, L07)."""


class LeftChangedSinceCapture(HistoryRootError):
    """L no longer matches the snapshot captured for this run (CAS)."""


class TerminalClosed(HistoryRootError):
    """The run already reached a terminal state; late events hold no power."""

    def __init__(self, message: str, *, run_id: str, phase: str, winner: str) -> None:
        super().__init__(message, run_id=run_id, phase=phase, winner=winner)
        self.run_id = run_id
        self.phase = phase
        self.winner = winner


class StaleRun(HistoryRootError):
    """The referenced run is not the current run (X04)."""


class CandidateConflict(HistoryRootError):
    """A different candidate already won this run's READY slot (C07)."""


class StaleProducer(HistoryRootError):
    """Producer token belongs to an earlier session incarnation (X05)."""


class CompactPhase(StrEnum):
    RUNNING = "running"
    READY = "ready"
    COMMITTED = "committed"
    CANCELLED = "cancelled"
    FAILED = "failed"

    @property
    def terminal(self) -> bool:
        return self in (CompactPhase.COMMITTED, CompactPhase.CANCELLED, CompactPhase.FAILED)


@dataclass(frozen=True)
class CutPosition:
    """Logical L/R boundary over the store's ordered turns.

    ``turn_count`` turns are wholly in L; when ``intra_messages > 0`` the
    boundary turn ``turns[turn_count]`` contributes its first
    ``intra_messages`` messages to L (closed-round prefix of an active turn).
    """

    turn_count: int
    intra_messages: int = 0
    revision: int = 0
    cut_id: str = ""

    def advanced(self, *, turn_count: int, intra_messages: int) -> "CutPosition":
        return CutPosition(
            turn_count=turn_count,
            intra_messages=intra_messages,
            revision=self.revision + 1,
            cut_id=f"cut-{uuid4().hex[:12]}",
        )


class _SnapshotTurns:
    """Dataclass field descriptor preserving the public tuple on a cold read."""

    def __get__(self, snapshot: LeftSnapshot | None, owner: type | None = None) -> tuple[L1TurnIR, ...]:
        if snapshot is None:
            raise AttributeError("turns")  # Required constructor argument.
        records = snapshot._frozen_records
        return records.materialize() if isinstance(records, NativeFrozenSource) else records

    def __set__(self, snapshot: LeftSnapshot, records: tuple[L1TurnIR, ...] | NativeFrozenSource) -> None:
        object.__setattr__(snapshot, "_frozen_records", records)


class _SnapshotFields:
    _frozen_records: tuple[L1TurnIR, ...] | NativeFrozenSource


@dataclass(frozen=True)
class LeftSnapshot(_SnapshotFields):
    """Frozen view of L captured when a compact run opens (I04, I10)."""

    run_id: str
    cut: CutPosition
    turns: _SnapshotTurns
    if not TYPE_CHECKING:
        turns = _SnapshotTurns()  # __get__ marks this as a required dataclass field.
    stamp: str
    native_span: NativeFrozenSpan | None = field(default=None, repr=False, compare=False)

    @property
    def native_source(self) -> NativeFrozenSource | None:
        records = self._frozen_records
        return records if isinstance(records, NativeFrozenSource) else None

    def replay_messages(self) -> tuple[LLMMessageIR, ...]:
        records = self._frozen_records
        if isinstance(records, NativeFrozenSource):
            if not records.replay_facts.bindings:
                return ()
            records = records.materialize()
        return tuple(message for turn in records for message in turn.messages if message.replay is not None)

    def replay_facts(self) -> FrozenReplayFacts:
        records = self._frozen_records
        if isinstance(records, NativeFrozenSource):
            return records.replay_facts
        messages = self.replay_messages()
        bindings = {(m.replay.wire_shape.value, m.replay.endpoint_id, m.replay.model_id)
                    for m in messages if m.replay is not None}
        return FrozenReplayFacts(any(is_native_window(m) for m in messages), tuple(sorted(bindings)))

    def message_ids(self) -> tuple[str, ...]:
        records = self._frozen_records
        if isinstance(records, NativeFrozenSource):
            return records.message_ids()
        return tuple(message.message_id for turn in records for message in turn.messages)


@dataclass(frozen=True)
class CompactRunState:
    """Value receipt from the selected phase authority, not a writer."""
    phase: CompactPhase
    candidate_id: str = ""
    committed_left_revision: int | None = None


@dataclass
class CompactRun:
    run_id: str
    reason: str
    parent_turn_id: str
    snapshot: LeftSnapshot
    _read_state: Callable[[str], CompactRunState] | None
    candidate: Any | None = None
    terminal_detail: str = ""
    deadline_at: float | None = None
    _terminal_state: CompactRunState | None = None

    @property
    def state(self) -> CompactRunState:
        if self._terminal_state is not None:
            return self._terminal_state
        if self._read_state is None:
            raise HistoryRootError("compact run has no phase authority", run_id=self.run_id)
        return self._read_state(self.run_id)

    @property
    def phase(self) -> CompactPhase:
        return self.state.phase

    @property
    def candidate_id(self) -> str:
        return self.state.candidate_id

    @property
    def winner(self) -> str:
        phase = self.phase
        return phase.value if phase.terminal else "none"

    @property
    def committed_left_revision(self) -> int | None:
        return self.state.committed_left_revision

    def _seal_terminal(self, state: CompactRunState) -> None:
        """Keep only an immutable receipt once the payload retires."""
        if not state.phase.terminal or self._terminal_state is not None:
            raise HistoryRootError("invalid terminal receipt", run_id=self.run_id)
        self._terminal_state = state
        self._read_state = None

    @property
    def terminal(self) -> bool:
        return self.phase.terminal


@dataclass(frozen=True)
class CompactOutcome:
    run_id: str
    status: str
    left_revision: int
    seed_turn_id: str = ""
    replayed: bool = False
    detail: str = ""


@dataclass(frozen=True)
class ProducerToken:
    """Identity an R producer keeps across left replacement but not reset."""

    incarnation: str
    turn_id: str


@dataclass(frozen=True)
class PreparedHistorySubmission:
    incarnation: str
    cut: CutPosition
    target: CutPosition
    messages: tuple[LLMMessageIR, ...] | NativeSubmissionMessages
    required_ids: frozenset[str]


class EffortRoute(NamedTuple):
    model: str
    shape: str
    origin: str
    endpoints: tuple[str, ...]


class GenerationEffort(NamedTuple):
    route: EffortRoute
    incarnation: str
    generation: int
    allowed: tuple[str, ...]
    supports_updates: bool


class OpeningEffortPolicy(NamedTuple):
    route: EffortRoute
    incarnation: str
    generation: int
    desired: str
    allowed: tuple[str, ...]
    append_from: tuple[str, ...]
    supports_updates: bool


class EffortHistoryReader(Protocol):
    def latest_pin(self, route: EffortRoute) -> dict[str, Any] | None: ...
    def has_update(self, route: EffortRoute, include_window: bool) -> bool: ...


class GenerationEffortReader(EffortHistoryReader, Protocol):
    def generation_level(self, turn_id: str, token: int, policy: GenerationEffort) -> str | None: ...


class EffortHistorySource:
    """Optional owner-local metadata reads selected at table composition."""
    effort_reader: EffortHistoryReader | None = None


@dataclass(frozen=True, slots=True)
class InitialSnapshotReferences:
    facts: NativeHistoryReplacementFacts
    check_current: Callable[[], None]


class SnapshotReferenceSource:
    capture_snapshot_references: Callable[[], InitialSnapshotReferences] | None = None


class CompactReferenceReader(Protocol):
    def result_ids(self) -> tuple[str, ...]: ...
    def artifact_ids(self) -> tuple[str, ...]: ...


class CompactReferenceSource:
    compact_references: CompactReferenceReader | None = None


class HistoryReadPort(Protocol):
    def native_active_projection(self, turn: L1TurnIR | NativeActiveTurn) -> NativeActiveSelection | None: ...
    def native_projection_batch(self, turn: L1TurnIR) -> NativeHistoryBatch | None: ...
    @property
    def turns(self) -> tuple[L1TurnIR, ...]: ...
    @property
    def continuity(self) -> Continuity | None: ...
    @property
    def summary_turn_id(self) -> str: ...
    @property
    def continuity_identity(self) -> tuple[str, str, int]: ...
    def get(self, turn_id: str) -> L1TurnIR | None: ...
    def has_open_round(self, turn_id: str) -> bool: ...
    def add_change_listener(
        self, listener: Callable[[tuple[L1TurnIR, ...], tuple[L1TurnIR, ...]], None], *,
        validate: Callable[[tuple[L1TurnIR, ...]], None] | None = None,
        validate_references: Callable[[str, NativeHistoryReferenceFacts], None] | None = None,
        changed_references: Callable[[str, NativeHistoryReferenceFacts], None] | None = None,
        validate_replacement_references: Callable[[NativeHistoryReplacementFacts], None] | None = None,
        changed_replacement_references: Callable[[NativeHistoryReplacementFacts], None] | None = None,
    ) -> None:
        """Core ownership hooks only: validation may reject before publish;
        listener must handle ordinary failures without raising. Extension
        notifications use the post-root-commit service hook or Core event bus.
        Process-control BaseExceptions are outside the no-throw contract.
        """
        ...
    def remove_change_listener(
        self, listener: Callable[[tuple[L1TurnIR, ...], tuple[L1TurnIR, ...]], None],
    ) -> None: ...


# Detached checkpoint stamp and diagnostic-only abandoned compact run.
HistoryCheckpointFacts = tuple[tuple[str, str, int, int, int, int], tuple[str, str] | None]


class HistoryRootPort(Protocol):
    def checkpoint_facts(self) -> HistoryCheckpointFacts:
        ...


    @property
    def incarnation(self) -> str:
        ...

    @property
    def cut(self) -> CutPosition:
        ...

    @property
    def left_revision(self) -> int:
        ...

    @property
    def left_generation(self) -> int:
        ...

    @property
    def active_run(self) -> CompactRun | None:
        ...

    @property
    def last_run(self) -> CompactRun | None:
        ...

    def run_record(self, run_id: str) -> CompactRun | None:
        ...

    def all_turns(self) -> tuple[L1TurnIR, ...]:
        ...

    def left_contains_turn(self, turn_id: str) -> bool:
        ...

    def left_turns(self) -> tuple[L1TurnIR, ...]:
        ...

    def right_turns(self, *, after: CutPosition | None = None) -> tuple[L1TurnIR, ...]:
        ...

    def left_messages(self) -> tuple[LLMMessageIR, ...]:
        ...

    def capture_diagnostic_right(self) -> NativeDiagnosticRight | None:
        ...

    def right_messages(self) -> tuple[LLMMessageIR, ...]:
        ...

    def owner_state(self) -> dict[str, Any]:
        ...

    def restore_owner_state(self, *, incarnation: str, cut: CutPosition, left_generation: int) -> None:
        ...

    def producer_token(self, turn_id: str) -> ProducerToken:
        ...

    def begin_right_turn(self, turn_id: str, *, user_text: str='', user_message: LLMMessageIR | None=None, metadata: Mapping[str, Any] | None=None) -> L1TurnIR:
        ...

    def stream_right_assistant(self, turn_id: str, message: LLMMessageIR) -> None:
        ...

    def append_right_tool_result(self, token: ProducerToken, result: ToolResultIR) -> L1TurnIR:
        ...

    def append_right_user(self, turn_id: str, message: LLMMessageIR) -> L1TurnIR:
        ...

    def boundary_keep_prefix(self, turn_id: str) -> int:
        ...

    def settle_right_turn(self, turn_id: str) -> L1TurnIR:
        ...

    def interrupt_right_turn(self, turn_id: str, *, reason: str='') -> L1TurnIR:
        ...

    def prepare_submission(self, message_ids: Iterable[str]) -> PreparedHistorySubmission:
        ...

    def commit_submission(self, prepared: PreparedHistorySubmission, message_ids: Iterable[str]) -> bool:
        ...

    def promotable_turn_count(self, *, include_active: bool=False) -> tuple[int, int]:
        ...

    def promote(self, *, include_active: bool=False, budget_guard: Callable[[CutPosition], bool] | None=None) -> CutPosition:
        ...

    def begin_compact(self, run_id: str, *, reason: str, parent_turn_id: str='', deadline_at: float | None=None) -> LeftSnapshot:
        ...

    def restrict_compaction_to_left(self, run_id: str) -> LeftSnapshot:
        ...

    def mark_ready(self, run_id: str, candidate: Any, *, candidate_id: str='') -> None:
        ...

    def close_run(self, run_id: str, *, cancelled: bool, reason: str='') -> CompactOutcome | None:
        ...

    def cancel(self, run_id: str, *, reason: str='') -> CompactOutcome:
        ...

    def fail(self, run_id: str, *, reason: str='') -> CompactOutcome:
        ...

    def expire_deadline(self, now: float) -> CompactOutcome | None:
        ...

    def commit(self, run_id: str, *, build_summary_turn: Callable[[Any], L1TurnIR]=...) -> CompactOutcome:
        ...

    def interrupt_compaction_for_turn(self, turn_id: str) -> str:
        ...

    def reset(self) -> str:
        ...
