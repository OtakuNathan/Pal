"""Selected physical base/round owner; prepared table writes are detached."""
from __future__ import annotations

from dataclasses import dataclass, field, replace
from enum import IntEnum
from typing import Any, TYPE_CHECKING, Callable, Protocol, Mapping, Sequence, runtime_checkable

from pal.llm.ir import LLMMessageIR, MessageRole, NativeAssistantDelta, NativeRightMessages, NativeHistoryBatch, NativeControlHistory
from pal.foundation.native_ir_pin import NativeIRPin
from pal.llm.serde import message_from_payload
from pal.shared.json_values import thaw_json, freeze_json_mapping
from pal.memory.contracts import L1CloseKind, OpeningInput, RegisteredInterjectionPrefix
from pal.memory.history_contracts import CutPosition, OpeningEffortPolicy
from pal.memory.persistence.contracts import NativeRecoveryHistory, HistoryCursor, NativeHistoryCapture, NativeArchiveCapture, NativeResetArchiveCapture
from pal.memory.native_selection import NativeActiveRead, NativeActiveSelection, NativeActiveTurn, NativeSettledHistory
from pal.memory.native_submission import NativeDiagnosticRight, NativeCompactRestriction, NativeFrozenSource, NativeFrozenSpan, NativeSubmissionMessages, NativeSubmissionSelection, SubmissionFence
from pal.memory.visibility_values import ContextRecordFacts, PreamblePin, RoundSafetyEvidence, portable_round_safety
from pal.shared.tool_protocol import ToolCallIR, ToolContextMessageIR, ToolResultIR, ToolSuccessHint, invoked_tool_alias
from pal.shared.result_snapshot import NativeHistoryReferenceFacts, NativeHistoryReplacementFacts

if TYPE_CHECKING:
    from pal.memory.continuity import Continuity
    from pal.memory.history_owner import StampTuple
    from pal.memory.turn_ir import L1TurnIR


class L1TurnProtocolError(RuntimeError):
    pass


def boundary_slice(turn: L1TurnIR | None, count: int, *, prefix: bool) -> L1TurnIR | None:
    if turn is None:
        raise L1TurnProtocolError("indexed boundary record disappeared")
    if count <= 0:
        raise L1TurnProtocolError("empty intra-turn cut")
    if count > len(turn.messages) or (not prefix and count == len(turn.messages)):
        return None
    return replace(turn, messages=turn.messages[:count] if prefix else turn.messages[count:])


class TurnChange(IntEnum):
    APPEND = 1
    REPLACE = 2
    REPLACE_ALL = 3


class TurnReservation:
    """Abort a detached candidate unless its publication succeeded."""

    def __init__(self, publish: Callable[[], None], abort: Callable[[], None]) -> None:
        self._publish = publish
        self._abort = abort
        self._published = False

    @property
    def published(self) -> bool:
        return self._published

    def __enter__(self) -> TurnReservation:
        return self

    def publish(self) -> None:
        self._publish()
        self._published = True

    def __exit__(self, exc_type, exc, traceback) -> None:
        if not self._published:
            self._abort()


@dataclass(frozen=True, slots=True)
class NativeColdRestore:
    reservation: TurnReservation
    conversation_turns: frozenset[str]
    summary_turn: str
    summary: Continuity | None
    stamp: StampTuple | None = None


@dataclass(frozen=True, slots=True)
class NativeCompactMutation:
    reservation: TurnReservation
    facts: NativeHistoryReplacementFacts


@dataclass(frozen=True, slots=True)
class NativeToolPublication:
    """The exact native publication, with optional owner-issued rollback proof."""

    turn_id: str
    call_id: str
    rollback: object | None = field(repr=False, compare=False)


@dataclass(frozen=True, slots=True)
class NativeToolMutation:
    reservation: TurnReservation
    references: NativeHistoryReferenceFacts | None
    rollback: object | None = field(repr=False, compare=False)


@dataclass(frozen=True, slots=True)
class NativeContinuityAnchor:
    anchor: str
    token: int
    mutation: NativeToolMutation | None


class ContextAppendKind(IntEnum):
    USER = 1
    USER_BATCH = 2
    PROMPT = 3
    PROMPT_KEEP_STATE = 4


@dataclass(frozen=True, slots=True)
class ContextAppend:
    kind: ContextAppendKind
    messages: tuple[LLMMessageIR, ...]
    expected_revision: int | None = None
    coverage_namespace: str = ""
    metadata: Mapping[str, Any] | None = None
    timestamp: str = ""


@dataclass(frozen=True, slots=True)
class InterjectionAppend:
    members: tuple[tuple[LLMMessageIR, str], ...]
    track_sources: bool
    timestamp: str
    prefix: RegisteredInterjectionPrefix | None = None


@dataclass(frozen=True, slots=True)
class NativeContextReceipt:
    mutation: NativeToolMutation | None  # None denotes an exact unchanged receipt.


@dataclass(frozen=True, slots=True)
class PromptPlanRequest:
    stable: Sequence[LLMMessageIR]
    candidates: tuple[Mapping[str, Any], ...]
    boundary: str
    epoch: str
    checklist: Mapping[str, Any] | None
    settled: Sequence[L1TurnIR]


@dataclass(frozen=True, slots=True)
class NativePromptPlanReceipt:
    mutation: NativeToolMutation | None
    # A frozen epoch resolves from the native preamble pin after publication.
    frozen: tuple[LLMMessageIR, ...] | None


@dataclass(frozen=True, slots=True)
class RecordDiscard:
    message_id: str
    if_present: bool = False


@dataclass(frozen=True, slots=True)
class ConversationReply:
    text: str
    timestamp: str
    partial: bool


@dataclass(frozen=True, slots=True)
class CloseRecord:
    kind: L1CloseKind
    keep_prefix: int = 0
    reason: str = ""
    contexts: tuple[LLMMessageIR, ...] = ()
    filter_committed: bool = False
    capture_rollback: bool = False


RecordAction = RecordDiscard | ConversationReply | CloseRecord


@dataclass(frozen=True, slots=True)
class NativeRecordReceipt:
    mutation: NativeToolMutation | None


@dataclass(frozen=True, slots=True)
class NativeRecordPublication:
    turn_id: str
    changed: bool
    rollback: object | None = field(repr=False, compare=False, default=None)


ConversationKeys = tuple[tuple[str, tuple[str, ...]], ...]


def portable_conversation_membership(keys: ConversationKeys, read: Callable[[str], L1TurnIR | None]) -> bytes:
    present = bytearray()
    for turn_id, candidates in keys:
        turn = read(turn_id)
        messages = turn.messages if turn is not None else ()
        present.append(bool(messages))
        if candidates:
            visible = {message.message_id for message in messages}
            present.extend(identity in visible for identity in candidates)
    return bytes(present)


@runtime_checkable
class NativeControlSelectionPort(Protocol):
    def select_native_control_history(self) -> tuple[NativeSettledHistory, bool, bool] | None: ...

@runtime_checkable
class NativeControlProjectionPort(Protocol):
    @property
    def supports_native_control_projection(self) -> bool: ...
    def select_native_control_projection(self, cut: CutPosition) -> NativeControlHistory | None: ...


class TurnTable(Protocol):
    conversation_stamps_owned: bool
    def prefix_contains_turn(self, turn_id: str, cut: CutPosition) -> bool: ...
    def conversation_membership(self, keys: ConversationKeys) -> bytes: ...
    def active_record(self, turn_id: str) -> NativeActiveRead | None: ...
    def native_active_projection(self, turn: L1TurnIR | NativeActiveTurn, *, preserve_scoped: bool = False, dynamic_id: str = "") -> NativeActiveSelection | None: ...
    def native_projection_batch(self, turn: L1TurnIR, *, preserve_scoped: bool = False) -> NativeHistoryBatch | None: ...
    def project_request_seed(self, turn_id: str, source: NativeHistoryBatch, head: NativeHistoryBatch) -> NativeHistoryBatch | None: ...
    @property
    def supports_selected_seed(self) -> bool: ...
    def project_selected_request_seed(self, source_id: str, settled: NativeSettledHistory, cut: CutPosition,
                                      active: NativeHistoryBatch | None, tail_header: bool
                                      ) -> tuple[NativeHistoryBatch, Callable[[], LLMMessageIR]] | None: ...
    def prepare_continuity_anchor(self, identity: tuple[str, str, int], visible: tuple[str, ...], *,
                                  references: bool) -> NativeContinuityAnchor | None: ...
    def select_native_history(self, input_id: str, *, preserve_scoped: bool = False) -> NativeSettledHistory | None: ...
    def native_promotable(self, whole: int, intra: int, include_active: bool) -> tuple[int, int] | None: ...
    @property
    def compact_install_enabled(self) -> bool: ...
    def prepare_compact_install(self, seed: L1TurnIR, proof: NativeFrozenSpan, *, references: bool) -> NativeCompactMutation: ...
    def restrict_compact_cut(self, proof: NativeFrozenSpan, whole: int, intra: int) -> NativeCompactRestriction | None: ...
    def project_compact_successor(self, proof: NativeFrozenSpan, stable: tuple[LLMMessageIR, ...]) -> NativeRightMessages | None: ...
    def capture_frozen_source(self, whole: int, intra: int, suffix: str) -> NativeFrozenSource | None: ...
    def capture_diagnostic_right(self, whole: int, intra: int) -> NativeDiagnosticRight | None: ...
    def capture_frozen_span(self, whole: int, intra: int, stamp: str) -> NativeFrozenSpan | None: ...
    def validate_frozen_span(self, proof: NativeFrozenSpan) -> bool: ...
    def prepare_native_submission(self, fence: SubmissionFence, ids: frozenset[str]) -> NativeSubmissionSelection | None: ...
    def validate_native_submission(self, proof: NativeSubmissionMessages, fence: SubmissionFence,
                                   whole: int, intra: int, ids: tuple[str, ...]) -> bool: ...
    def has_successful_tool(self, alias: str) -> bool: ...
    def frozen_preamble(self, epoch: str) -> PreamblePin | None: ...
    def context_facts(self, turn: L1TurnIR, *, settled: bool) -> ContextRecordFacts | None: ...
    def round_safety(self, turn_id: str) -> RoundSafetyEvidence: ...
    def restored_cut_extent(self, position: int, include_boundary: bool) -> tuple[int, int]: ...
    def prepare_restored_root(self, original: list[Mapping[str, Any]], raw: Any) -> StampTuple | None: ...
    def prepare_cold_records(self, original: list[Mapping[str, Any]], raw_root: Any = None) -> NativeColdRestore | None: ...
    def prepare_cold_recovery(self, history: NativeRecoveryHistory) -> NativeColdRestore: ...
    def checkpoint_native(self, prior: HistoryCursor) -> NativeHistoryCapture | None: ...
    def checkpoint_archive(self, prior: HistoryCursor, identities_only: bool) -> NativeArchiveCapture | None: ...
    def checkpoint_reset_archive(self, request: tuple[str, str, str]) -> NativeResetArchiveCapture | None: ...
    def id_range(self, start: int, stop: int | None) -> tuple[int, tuple[str, ...]]: ...
    def summary_identity(self) -> tuple[str, str, int] | None: ...
    def summary_presentation(self, identity: tuple[str, str, int]) -> Continuity | None: ...
    def ids(self) -> tuple[str, ...]: ...
    def read_boundary(self, turn_id: str, count: int, *, prefix: bool) -> L1TurnIR | None: ...
    def identity_at(self, position: int) -> str | None: ...
    def is_active(self, turn_id: str) -> bool: ...
    def contains_message(self, turn_id: str, identity: str) -> bool: ...
    def get(self, turn_id: str) -> L1TurnIR | None: ...
    def prepare(self, kind: TurnChange, turns: tuple[L1TurnIR, ...]) -> TurnReservation: ...
    def prepare_opening(self, turn_id: str, request: OpeningInput, *, references: bool, effort: OpeningEffortPolicy | None = None) -> NativeContextReceipt | None: ...
    def prepare_context(self, turn_id: str, request: ContextAppend | InterjectionAppend, *, references: bool) -> NativeContextReceipt | None: ...
    def prepare_tool_contexts(self, turn_id: str, pin: NativeIRPin, groups: tuple[tuple[ToolContextMessageIR, ...], ...],
                              *, references: bool) -> NativeContextReceipt | None: ...
    def prepare_prompt_plan(self, turn_id: str, request: PromptPlanRequest, *, references: bool) -> NativePromptPlanReceipt | None: ...
    def prepare_record_action(self, turn_id: str, action: RecordAction, *, references: bool) -> NativeRecordReceipt | None: ...
    def prepare_record_rollback(self, publication: NativeRecordPublication, *, references: bool) -> NativeToolMutation: ...
    def prepare_tool_result(self, turn_id: str, result: ToolResultIR, timestamp: str,
                            *, rollback: bool, references: bool, hint: ToolSuccessHint | None = None) -> NativeToolMutation | None: ...
    def prepare_tool_rollback(self, publication: NativeToolPublication, *, references: bool) -> NativeToolMutation: ...
    def stream_native_delta(self, turn_id: str, delta: NativeAssistantDelta, timestamp: str, *, owned_stamp: bool = False) -> bool: ...
    def stream_native_response(self, turn_id: str, message: LLMMessageIR, provisional: bool, timestamp: str, *, owned_stamp: bool = False) -> bool: ...
    def stream_assistant(self, turn_id: str, message: LLMMessageIR, *, owned_stamp: bool = False) -> None: ...
    def has_open_round(self, turn_id: str) -> bool: ...
    def message(self, turn_id: str, message_id: str) -> LLMMessageIR | None: ...


TurnTableFactory = Callable[[], TurnTable]


def _protocol_ids(messages: tuple[LLMMessageIR, ...]) -> tuple[set[str], set[str]]:
    calls: set[str] = set()
    results: set[str] = set()
    for message in messages:
        for part in message.parts:
            if isinstance(part, ToolCallIR):
                if part.call_id in calls:
                    raise L1TurnProtocolError(f"duplicate tool call id: {part.call_id}")
                calls.add(part.call_id)
            elif isinstance(part, ToolResultIR):
                if part.call_id in results:
                    raise L1TurnProtocolError(f"duplicate tool result id: {part.call_id}")
                results.add(part.call_id)
    return calls, results


def preamble_data(turn: L1TurnIR) -> tuple[str, PreamblePin] | None:
    state = turn.metadata.get("prompt_context_state", {})
    if not isinstance(state, Mapping):
        return None
    epoch = state.get("preamble_epoch")
    if epoch is None:
        return None
    stable = state.get("stable")
    if not isinstance(epoch, str) or not epoch or not isinstance(stable, (tuple, list)):
        raise L1TurnProtocolError("invalid frozen prompt epoch")
    messages = tuple(message_from_payload(thaw_json(value)) for value in stable)
    if any(message.role not in {MessageRole.SYSTEM, MessageRole.DEVELOPER} for message in messages):
        raise L1TurnProtocolError("non-instruction in frozen prompt")
    sources = state.get("preamble_sources", {})
    if not isinstance(sources, Mapping):
        raise L1TurnProtocolError("invalid frozen prompt sources")
    if any(not isinstance(source, Mapping) or not isinstance(source.get("digest"), str)
           or source.get("instruction") is not True or source.get("prefix") is not True for source in sources.values()):
        raise L1TurnProtocolError("invalid frozen instruction evidence")
    return epoch, PreamblePin(messages, freeze_json_mapping(sources))


def successful_tools(turn: L1TurnIR) -> frozenset[str]:
    """The real invocation alias of every successful paired result."""
    calls = {}
    for message in turn.messages:
        for part in message.parts:
            if isinstance(part, ToolCallIR):
                alias = invoked_tool_alias(part)
                if alias:
                    calls[part.call_id] = alias
    return frozenset(calls[part.call_id] for message in turn.messages for part in message.parts
                     if isinstance(part, ToolResultIR) and part.ok and part.call_id in calls)


def apply_tool_success_hint(turn: L1TurnIR, result: ToolResultIR, hint: ToolSuccessHint,
                            seen: Callable[[str], bool]) -> ToolResultIR:
    """Explicit portable/old-image publication projection, not a second ledger."""
    actual = next((invoked_tool_alias(part) for message in turn.messages for part in message.parts
                   if isinstance(part, ToolCallIR) and part.call_id == result.call_id), "")
    if actual != hint.alias:
        raise L1TurnProtocolError("invalid success hint or paired invocation alias")
    if result.ok and not seen(actual):
        return replace(result, content=result.content + '\n\nTool result metadata: {"next_tool_hints":' + hint.body + '}')
    return result


class _ActiveRound:
    """L1-owned streaming record; frozen predecessors are never visited by update()."""

    def __init__(self, base: L1TurnIR, message: LLMMessageIR) -> None:
        base._require_active()
        matches = [i for i, item in enumerate(base.messages) if item.message_id == message.message_id]
        if matches and (len(matches) != 1 or matches[0] != len(base.messages) - 1
                        or base.messages[-1].role != MessageRole.ASSISTANT):
            raise L1TurnProtocolError("cannot stream into a frozen round or non-assistant record")
        self.base = base
        self.prefix = base.messages[:-1] if matches else base.messages
        self.calls, results = _protocol_ids(self.prefix)
        if self.calls != results:
            raise L1TurnProtocolError("cannot start a round with unresolved tool calls")
        self.message = None
        self.revision = base.revision
        self.cached = None
        self.update(message)

    def update(self, message: LLMMessageIR) -> None:
        if message.role != MessageRole.ASSISTANT:
            raise L1TurnProtocolError("only assistant messages can be streamed into L1")
        if self.message is not None and message.message_id != self.message.message_id:
            raise L1TurnProtocolError("stream changed round identity")
        calls, results = _protocol_ids((message,))
        if calls & self.calls or results:
            raise L1TurnProtocolError("duplicate tool call or tool result inside assistant stream")
        self.message = message
        self.revision += 1
        self.cached = None

    def snapshot(self) -> L1TurnIR:
        if self.cached is None:
            self.cached = replace(self.base, messages=(*self.prefix, self.message), revision=self.revision)
        return self.cached


class PythonTurnTable:
    """Rollback backend. No native records are constructed on this path."""

    conversation_stamps_owned = False

    def __init__(self) -> None:
        self._records: list[L1TurnIR] = []
        self._positions: dict[str, int] = {}
        self._rounds: dict[str, _ActiveRound] = {}
        self._success_by_turn: dict[str, frozenset[str]] = {}
        self._success_counts: dict[str, int] = {}
        self._preamble_by_turn: dict[str, str] = {}
        self._preambles: dict[str, tuple[PreamblePin, int]] = {}
        self._epoch = 0

    def context_facts(self, turn: L1TurnIR, *, settled: bool) -> ContextRecordFacts | None:
        return None  # Portable projection is the independent reference.

    def round_safety(self, turn_id: str) -> RoundSafetyEvidence:
        return portable_round_safety(self.get(turn_id))

    def frozen_preamble(self, epoch: str) -> PreamblePin | None:
        if not epoch:
            raise L1TurnProtocolError("empty prompt epoch")
        found = self._preambles.get(epoch)
        return found[0] if found is not None else None

    def _add_preamble(self, turn_id: str, value: tuple[str, PreamblePin] | None) -> None:
        if value is None:
            return
        epoch, messages = value
        old = self._preambles.get(epoch)
        self._preamble_by_turn[turn_id] = epoch
        self._preambles[epoch] = (messages, (old[1] if old is not None else 0) + 1)

    def _remove_preamble(self, turn_id: str) -> None:
        epoch = self._preamble_by_turn.pop(turn_id, None)
        if epoch is None:
            return
        messages, count = self._preambles[epoch]
        if count == 1:
            del self._preambles[epoch]
        else:
            self._preambles[epoch] = (messages, count - 1)

    def has_successful_tool(self, alias: str) -> bool:
        if not alias:
            raise L1TurnProtocolError("empty tool alias")
        return alias in self._success_counts

    def _add_successes(self, turn_id: str, facts: frozenset[str]) -> None:
        self._success_by_turn[turn_id] = facts
        for alias in facts:
            self._success_counts[alias] = self._success_counts.get(alias, 0) + 1

    def _remove_successes(self, turn_id: str) -> None:
        for alias in self._success_by_turn.pop(turn_id):
            count = self._success_counts[alias] - 1
            if count:
                self._success_counts[alias] = count
            else:
                del self._success_counts[alias]

    def active_record(self, turn_id: str) -> NativeActiveRead | None:
        return None

    def native_active_projection(self, turn: L1TurnIR | NativeActiveTurn, *, preserve_scoped: bool = False, dynamic_id: str = "") -> NativeActiveSelection | None:
        return None

    def native_projection_batch(self, turn: L1TurnIR, *, preserve_scoped: bool = False) -> NativeHistoryBatch | None:
        return None  # Python history has no native batch authority.

    def project_request_seed(self, turn_id: str, source: NativeHistoryBatch, head: NativeHistoryBatch) -> NativeHistoryBatch | None:
        return None

    @property
    def supports_selected_seed(self) -> bool:
        return False

    def project_selected_request_seed(self, source_id: str, settled: NativeSettledHistory, cut: CutPosition,
                                      active: NativeHistoryBatch | None, tail_header: bool
                                      ) -> tuple[NativeHistoryBatch, Callable[[], LLMMessageIR]] | None:
        return None

    def prepare_continuity_anchor(self, identity: tuple[str, str, int], visible: tuple[str, ...], *,
                                  references: bool) -> NativeContinuityAnchor | None:
        return None

    def select_native_history(self, input_id: str, *, preserve_scoped: bool = False) -> NativeSettledHistory | None:
        return None  # explicitly not a native record owner

    def native_promotable(self, whole: int, intra: int, include_active: bool) -> tuple[int, int] | None:
        return None

    @property
    def compact_install_enabled(self) -> bool:
        return False

    def prepare_compact_install(self, seed: L1TurnIR, proof: NativeFrozenSpan, *, references: bool) -> NativeCompactMutation:
        raise L1TurnProtocolError("native compact install unavailable")

    def restrict_compact_cut(self, proof: NativeFrozenSpan, whole: int, intra: int) -> NativeCompactRestriction | None:
        return None

    def project_compact_successor(self, proof: NativeFrozenSpan, stable: tuple[LLMMessageIR, ...]) -> NativeRightMessages | None:
        return None

    def capture_frozen_source(self, whole: int, intra: int, suffix: str) -> NativeFrozenSource | None:
        return None

    def capture_diagnostic_right(self, whole: int, intra: int) -> NativeDiagnosticRight | None:
        return None

    def capture_frozen_span(self, whole: int, intra: int, stamp: str) -> NativeFrozenSpan | None:
        return None

    def validate_frozen_span(self, proof: NativeFrozenSpan) -> bool:
        raise L1TurnProtocolError("native frozen span cannot be validated by the portable owner")

    def prepare_native_submission(self, fence: SubmissionFence, ids: frozenset[str]) -> NativeSubmissionSelection | None:
        return None

    def validate_native_submission(self, proof: NativeSubmissionMessages, fence: SubmissionFence,
                                   whole: int, intra: int, ids: tuple[str, ...]) -> bool:
        return False  # another backend's proof has no authority here

    def restored_cut_extent(self, position: int, include_boundary: bool) -> tuple[int, int]:
        total = len(self._records)
        count = len(self._records[position].messages) if include_boundary and position < total else 0
        return total, count

    def prepare_cold_records(self, original: list[Mapping[str, Any]], raw_root: Any = None) -> NativeColdRestore | None:
        return None  # explicit portable history composition

    def prepare_cold_recovery(self, history: NativeRecoveryHistory) -> NativeColdRestore:
        raise L1TurnProtocolError("detached native recovery requires a native history owner")

    def prepare_restored_root(self, original: list[Mapping[str, Any]], raw: Any) -> StampTuple | None:
        return None

    def checkpoint_native(self, prior: HistoryCursor) -> NativeHistoryCapture | None:
        return None  # Explicitly unsupported on the Python table.

    def checkpoint_archive(self, prior: HistoryCursor, identities_only: bool) -> NativeArchiveCapture | None:
        return None

    def checkpoint_reset_archive(self, request: tuple[str, str, str]) -> NativeResetArchiveCapture | None:
        return None

    def id_range(self, start: int, stop: int | None) -> tuple[int, tuple[str, ...]]:
        return len(self._records), tuple(turn.turn_id for turn in self._records[start:stop])

    def summary_identity(self) -> tuple[str, str, int] | None:
        return None

    def summary_presentation(self, identity: tuple[str, str, int]) -> Continuity | None:
        return None

    def ids(self) -> tuple[str, ...]:
        return tuple(turn.turn_id for turn in self._records)

    def read_boundary(self, turn_id: str, count: int, *, prefix: bool) -> L1TurnIR | None:
        return boundary_slice(self.get(turn_id), count, prefix=prefix)

    def prefix_contains_turn(self, turn_id: str, cut: CutPosition) -> bool:
        if cut.intra_messages and cut.turn_count >= len(self._records):
            raise L1TurnProtocolError("intra-turn cut outside history")
        position = self._positions.get(turn_id)
        if position is None or position > cut.turn_count:
            return False
        if position < cut.turn_count:
            return True
        return bool(cut.intra_messages and self.read_boundary(turn_id, cut.intra_messages, prefix=True) is not None)

    def identity_at(self, position: int) -> str | None:
        return self._records[position].turn_id if 0 <= position < len(self._records) else None

    def conversation_membership(self, keys: ConversationKeys) -> bytes:
        return portable_conversation_membership(keys, self.get)

    def is_active(self, turn_id: str) -> bool:
        value = self.get(turn_id)
        return value is not None and value.state.value == "active"

    def contains_message(self, turn_id: str, identity: str) -> bool:
        return self.message(turn_id, identity) is not None

    def get(self, turn_id: str) -> L1TurnIR | None:
        current = self._rounds.get(turn_id)
        if current is not None:
            return current.snapshot()
        position = self._positions.get(turn_id)
        return self._records[position] if position is not None else None

    def prepare_opening(self, turn_id: str, request: OpeningInput, *, references: bool, effort: OpeningEffortPolicy | None = None) -> NativeContextReceipt | None:
        return None

    def prepare_context(self, turn_id: str, request: ContextAppend | InterjectionAppend, *, references: bool) -> NativeContextReceipt | None:
        return None

    def prepare_tool_contexts(self, turn_id: str, pin: NativeIRPin, groups: tuple[tuple[ToolContextMessageIR, ...], ...],
                              *, references: bool) -> NativeContextReceipt | None:
        return None

    def prepare_prompt_plan(self, turn_id: str, request: PromptPlanRequest, *, references: bool) -> NativePromptPlanReceipt | None:
        return None

    def prepare_record_action(self, turn_id: str, action: RecordAction, *, references: bool) -> NativeRecordReceipt | None:
        return None

    def prepare_record_rollback(self, publication: NativeRecordPublication, *, references: bool) -> NativeToolMutation:
        raise L1TurnProtocolError("native record rollback unavailable")

    def prepare_tool_result(self, turn_id: str, result: ToolResultIR, timestamp: str,
                            *, rollback: bool, references: bool, hint: ToolSuccessHint | None = None) -> NativeToolMutation | None:
        return None

    def prepare_tool_rollback(self, publication: NativeToolPublication, *, references: bool) -> NativeToolMutation:
        raise L1TurnProtocolError("native tool rollback requires its original owner")

    def stream_native_delta(self, turn_id: str, delta: NativeAssistantDelta, timestamp: str, *, owned_stamp: bool = False) -> bool:
        if owned_stamp:
            raise L1TurnProtocolError("native conversation stamp owner not selected")
        return False

    def stream_native_response(self, turn_id: str, message: LLMMessageIR, provisional: bool, timestamp: str, *, owned_stamp: bool = False) -> bool:
        if owned_stamp:
            raise L1TurnProtocolError("native conversation stamp owner not selected")
        return False

    def stream_assistant(self, turn_id: str, message: LLMMessageIR, *, owned_stamp: bool = False) -> None:
        if owned_stamp:
            raise L1TurnProtocolError("native conversation stamp owner not selected")
        current = self._rounds.get(turn_id)
        if current is not None and current.message.message_id == message.message_id:
            current.update(message)
        else:
            base = self.get(turn_id)
            if base is None:
                raise L1TurnProtocolError(f"unknown L1 turn: {turn_id}")
            replacement = _ActiveRound(base, message)
            self._records[self._positions[turn_id]] = base
            self._rounds[turn_id] = replacement
        self._epoch += 1

    def has_open_round(self, turn_id: str) -> bool:
        return turn_id in self._rounds

    def message(self, turn_id: str, message_id: str) -> LLMMessageIR | None:
        current = self._rounds.get(turn_id)
        if current is not None and current.message.message_id == message_id:
            return current.message
        turn = self.get(turn_id)
        return next((m for m in turn.messages if m.message_id == message_id), None) if turn else None

    def prepare(self, kind: TurnChange, turns: tuple[L1TurnIR, ...]) -> TurnReservation:
        epoch = self._epoch
        if kind is TurnChange.REPLACE_ALL:
            records = list(turns)
            positions = {turn.turn_id: i for i, turn in enumerate(records)}
            if len(positions) != len(records):
                raise L1TurnProtocolError("duplicate L1 turn id")
        elif len(turns) != 1:
            raise L1TurnProtocolError("single turn change requires one record")
        else:
            turn = turns[0]
            exists = turn.turn_id in self._positions
            if kind is TurnChange.APPEND and exists:
                raise L1TurnProtocolError(f"L1 turn already exists: {turn.turn_id}")
            if kind is TurnChange.REPLACE and not exists:
                raise L1TurnProtocolError(f"unknown L1 turn: {turn.turn_id}")

        successes = {turn.turn_id: successful_tools(turn) for turn in turns}
        preambles = {turn.turn_id: preamble_data(turn) for turn in turns}
        prepared_epochs: dict[str, PreamblePin] = {}
        for value in preambles.values():
            if value is None:
                continue
            key, messages = value
            old = self.frozen_preamble(key)
            if (old is not None and old != messages) or (key in prepared_epochs and prepared_epochs[key] != messages):
                raise L1TurnProtocolError("frozen prompt changed within its epoch")
            prepared_epochs[key] = messages

        def publish() -> None:
            if self._epoch != epoch:
                raise L1TurnProtocolError("L1 changed during replacement preparation")
            if kind is TurnChange.REPLACE_ALL:
                self._records, self._positions = records, positions
                self._rounds.clear()
                self._success_by_turn.clear()
                self._success_counts.clear()
                self._preamble_by_turn.clear()
                self._preambles.clear()
                for turn_id, facts in successes.items():
                    self._add_successes(turn_id, facts)
                    self._add_preamble(turn_id, preambles[turn_id])
            elif kind is TurnChange.APPEND:
                self._positions[turn.turn_id] = len(self._records)
                self._records.append(turn)
                self._add_successes(turn.turn_id, successes[turn.turn_id])
                self._add_preamble(turn.turn_id, preambles[turn.turn_id])
            else:
                self._records[self._positions[turn.turn_id]] = turn
                self._rounds.pop(turn.turn_id, None)
                self._remove_successes(turn.turn_id)
                self._add_successes(turn.turn_id, successes[turn.turn_id])
                self._remove_preamble(turn.turn_id)
                self._add_preamble(turn.turn_id, preambles[turn.turn_id])
            self._epoch += 1

        return TurnReservation(publish, lambda: None)
