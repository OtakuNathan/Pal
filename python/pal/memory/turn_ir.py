from __future__ import annotations

from pal.memory.contracts import OpeningInput, OpeningPublishedError

import asyncio
from types import MappingProxyType

from pal.shared.tool_protocol import ToolContextMessageIR, ToolCallIR, ToolResultIR, ToolSuccessHint
from pal.shared.json_values import freeze_json_mapping, thaw_json
from pal.memory.history_contracts import CutPosition, SnapshotReferenceSource, CompactReferenceSource, EffortHistorySource, OpeningEffortPolicy
from pal.memory.continuity import ANCHOR_KEY, Continuity
from pal.memory.persistence.contracts import NativeRecoveryHistory, EMPTY_HISTORY_CURSOR, HistoryCursor, NativeHistoryCapture, NativeArchiveCapture, NativeResetArchiveCapture
from pal.memory.visibility_values import LegacyPreambleSource, IndexedMessages, PreamblePin, RoundSafetyEvidence
from pal.memory.native_submission import NativeDiagnosticRight, NativeCompactRestriction, NativeFrozenSource, NativeFrozenSpan
from pal.foundation.native_ir_pin import NativeIRPin
from pal.memory.contracts import InterjectionPublishedError
from pal.memory.turn_storage import ConversationKeys, ContextAppend, InterjectionAppend, PromptPlanRequest, RecordAction, NativeRecordPublication, NativeColdRestore, L1TurnProtocolError, NativeToolMutation, NativeToolPublication, NativeControlSelectionPort, NativeControlProjectionPort, PythonTurnTable, TurnChange, TurnTableFactory, _protocol_ids
from pal.shared.result_snapshot import NativeHistoryReferenceFacts, NativeHistoryReplacementFacts
from pal.llm.compaction import is_native_window
from pal.llm.serde import message_to_payload

from dataclasses import dataclass, field, replace
from enum import StrEnum
from typing import Callable, Any, Iterable, Mapping, TYPE_CHECKING

if TYPE_CHECKING:
    from pal.memory.history_owner import StampTuple
    from pal.memory.context_view import L1ContextView
    from pal.memory.native_selection import NativeActiveRead, NativeActiveSelection, NativeActiveTurn, NativeSettledHistory
    from pal.memory.native_submission import NativeSubmissionMessages, NativeSubmissionSelection, SubmissionFence

from pal.llm.ir import (
    LLMMessageIR, NativeAssistantDelta, NativeRightMessages, NativeHistoryBatch, NativeControlHistory,
    MessageRole,
    MessageState,
    TextPartIR,
)


class L1TurnState(StrEnum):
    ACTIVE = "active"
    SETTLED = "settled"
    INTERRUPTED = "interrupted"
    ABORTED = "aborted"


@dataclass(frozen=True)
class L1TurnIR:
    turn_id: str
    messages: tuple[LLMMessageIR, ...]
    state: L1TurnState = L1TurnState.ACTIVE
    revision: int = 0
    metadata: Mapping[str, Any] = field(default_factory=dict)

    def __post_init__(self) -> None:
        if not str(self.turn_id or "").strip():
            raise ValueError("L1 turn_id must be non-empty")
        object.__setattr__(self, "state", L1TurnState(self.state))
        if int(self.revision) < 0:
            raise ValueError("L1 turn revision must be non-negative")
        object.__setattr__(self, "revision", int(self.revision))
        object.__setattr__(self, "messages", tuple(self.messages))
        object.__setattr__(self, "metadata", freeze_json_mapping(self.metadata))
        _validate_protocol(self.messages, allow_pending=self.state == L1TurnState.ACTIVE)
        if self.state != L1TurnState.ACTIVE:
            for message in self.messages:
                if message.state == MessageState.IN_PROGRESS:
                    raise L1TurnProtocolError("settled L1 turn contains an in-progress message")

    @classmethod
    def begin(
        cls,
        turn_id: str,
        *,
        user_text: str = "",
        user_message: LLMMessageIR | None = None,
        metadata: Mapping[str, Any] | None = None,
    ) -> "L1TurnIR":
        if user_message is not None and str(user_text or ""):
            raise ValueError("provide user_message or user_text, not both")
        if user_message is not None and user_message.role != MessageRole.USER:
            raise ValueError("initial L1 message must have user role")
        messages: tuple[LLMMessageIR, ...] = ()
        if user_message is not None:
            messages = (user_message,)
        elif str(user_text or ""):
            messages = (
                LLMMessageIR(
                    role=MessageRole.USER,
                    parts=(TextPartIR(str(user_text)),),
                    semantic_kind="user_request",
                ),
            )
        return cls(turn_id=str(turn_id), messages=messages, metadata=dict(metadata or {}))

    @property
    def pending_call_ids(self) -> frozenset[str]:
        calls, results = _protocol_ids(self.messages)
        return frozenset(calls - results)

    @property
    def semantic_delta_seen(self) -> bool:
        return any(
            message.role == MessageRole.ASSISTANT
            and bool(message.parts)
            for message in self.messages
        )

    def append(self, message: LLMMessageIR) -> "L1TurnIR":
        self._require_active()
        return replace(self, messages=(*self.messages, message), revision=self.revision + 1)

    def append_user_once(self, message: LLMMessageIR) -> "L1TurnIR":
        """Idempotently append one user message by its stable message ID."""

        self._require_active()
        if message.role != MessageRole.USER:
            raise L1TurnProtocolError("only user messages can use append_user_once")
        matches = [item for item in self.messages if item.message_id == message.message_id]
        if len(matches) > 1:
            raise L1TurnProtocolError("user message id is duplicated in L1")
        if matches:
            if matches[0] != message:
                raise L1TurnProtocolError(
                    "user message id already belongs to different L1 content"
                )
            return self
        return replace(self, messages=(*self.messages, message), revision=self.revision + 1)

    def append_user_contexts(self, messages: tuple[LLMMessageIR, ...], *,
                             coverage_namespace: str = "", coverage: dict[str, Any] | None = None) -> "L1TurnIR":
        """Atomically append idempotent user-role context messages."""

        self._require_active()
        if coverage_namespace and self.pending_call_ids:
            raise L1TurnProtocolError("context requires a closed tool batch")
        updated = self
        for message in tuple(messages):
            updated = updated.append_user_once(message)
        if coverage_namespace:
            metadata = thaw_json(updated.metadata)
            namespaces = metadata.setdefault("observation_coverage", {})
            if namespaces.get(coverage_namespace) != coverage:
                namespaces[coverage_namespace] = coverage
                updated = replace(updated, metadata=metadata, revision=updated.revision + 1)
        return updated

    def append_prompt_contexts(self, messages: tuple[LLMMessageIR, ...], state: dict[str, Any]) -> "L1TurnIR":
        """Commit immutable context records and coverage in one L1 revision."""
        self._require_active()
        STATE_KEY, CONTEXT_KIND = "prompt_context_state", "pal_prompt_context"
        existing = {m.message_id: m for m in self.messages}
        additions = []
        for message in messages:
            if message.semantic_kind != CONTEXT_KIND or message.role not in {MessageRole.USER, MessageRole.DEVELOPER}:
                raise L1TurnProtocolError("invalid prompt context record")
            old = existing.get(message.message_id)
            if old is not None:
                if old != message:
                    raise L1TurnProtocolError("context identity reused with different content")
                continue
            existing[message.message_id] = message
            additions.append(message)
        metadata = {**thaw_json(self.metadata), STATE_KEY: state}
        if not additions and metadata == thaw_json(self.metadata):
            return self
        if self.pending_call_ids:
            raise L1TurnProtocolError("context requires a closed tool batch")
        return replace(self, messages=(*self.messages, *additions), metadata=metadata,
                       revision=self.revision + 1)

    def upsert_assistant(self, message: LLMMessageIR) -> "L1TurnIR":
        self._require_active()
        if message.role != MessageRole.ASSISTANT:
            raise L1TurnProtocolError("only assistant messages can be streamed into L1")
        messages = list(self.messages)
        matches = [index for index, item in enumerate(messages) if item.message_id == message.message_id]
        if len(matches) > 1:
            raise L1TurnProtocolError("assistant message id is duplicated in L1")
        if matches:
            index = matches[0]
            if messages[index].role != MessageRole.ASSISTANT:
                raise L1TurnProtocolError("message id belongs to a non-assistant message")
            messages[index] = message
        else:
            messages.append(message)
        return replace(self, messages=tuple(messages), revision=self.revision + 1)

    def discard_assistant(self, message_id: str) -> "L1TurnIR":
        """Discard one unconsumed assistant response from an active turn.

        This is used when a provider reports that the response was truncated.
        No tool result can have consumed the response yet; rejecting a response
        after any of its tool calls were consumed would break the L1 protocol.
        """

        self._require_active()
        normalized = str(message_id or "").strip()
        if not normalized:
            raise L1TurnProtocolError("assistant message id is required")
        matches = [
            message
            for message in self.messages
            if message.role == MessageRole.ASSISTANT
            and str(message.message_id or "") == normalized
        ]
        if len(matches) != 1:
            raise L1TurnProtocolError(
                f"assistant message id must identify exactly one L1 message: {normalized}"
            )
        discarded_calls = {
            part.call_id
            for part in matches[0].parts
            if isinstance(part, ToolCallIR)
        }
        _, result_ids = _protocol_ids(self.messages)
        consumed = discarded_calls & result_ids
        if consumed:
            raise L1TurnProtocolError(
                f"cannot discard assistant response with consumed tool calls: {sorted(consumed)}"
            )
        messages = tuple(
            message
            for message in self.messages
            if not (
                message.role == MessageRole.ASSISTANT
                and str(message.message_id or "") == normalized
            )
        )
        return replace(self, messages=messages, revision=self.revision + 1)

    def append_tool_result(self, result: ToolResultIR) -> "L1TurnIR":
        self._require_active()
        if result.call_id not in self.pending_call_ids:
            raise L1TurnProtocolError(
                f"late, duplicate, or unknown tool result rejected: {result.call_id}"
            )
        return self.append(
            LLMMessageIR(
                role=MessageRole.TOOL,
                parts=(result,),
                semantic_kind="tool_result",
            )
        )

    def settle(self, *, keep_prefix: int = 0) -> "L1TurnIR":
        """Close the turn, optionally freezing a cut-covered prefix verbatim.

        ``keep_prefix`` head messages keep their exact IR objects — no
        reasoning strip, no closure rewrite: once the root's cut covers them
        they are immutable left-span content and must survive R-side
        settlement byte-for-byte (F2).
        """
        self._require_active()
        if self.pending_call_ids:
            raise L1TurnProtocolError("cannot settle L1 turn with unresolved tool calls")
        frozen = max(0, min(int(keep_prefix), len(self.messages)))
        messages = _ensure_assistant_closure(
            (*self.messages[:frozen],
             *(_close_message(message) for message in self.messages[frozen:]))
        )
        return replace(
            self,
            messages=messages,
            state=L1TurnState.SETTLED,
            revision=self.revision + 1,
        )

    def interrupt(self, *, reason: str = "") -> "L1TurnIR":
        return self._close_incomplete(L1TurnState.INTERRUPTED, reason=reason)

    def abort(self, *, reason: str = "") -> "L1TurnIR":
        return self._close_incomplete(L1TurnState.ABORTED, reason=reason)

    def _close_incomplete(self, state: L1TurnState, *, reason: str) -> "L1TurnIR":
        self._require_active()
        pending = self.pending_call_ids
        closed: list[LLMMessageIR] = []
        drafts: list[LLMMessageIR] = []
        for message in self.messages:
            if message.role == MessageRole.ASSISTANT:
                if message.state == MessageState.IN_PROGRESS:
                    # Provider item commits are not acceptance of the whole
                    # response. Never turn a live draft (including its opaque
                    # native envelope) into a completed replay at cancellation.
                    draft_calls = {part.call_id for part in message.tool_calls}
                    if draft_calls - pending:
                        raise L1TurnProtocolError("unaccepted response has consumed tool calls")
                    drafts.append(message)
                    continue
                parts = tuple(
                    part
                    for part in message.parts
                    if not isinstance(part, ToolCallIR) or part.call_id not in pending
                )
                if not parts and not is_native_window(message):
                    continue
                protocol_changed = parts != message.parts
                message = replace(
                    message,
                    parts=parts,
                    # Revoke unresolved calls without destroying independent
                    # reasoning or the original native source.
                    replay=(
                        _repair_replay(message.replay, parts) if protocol_changed else message.replay
                    ),
                    semantic_kind=(
                        "assistant_reply"
                        if not any(isinstance(part, ToolCallIR) for part in parts)
                        else message.semantic_kind
                    ),
                )
            closed.append(_close_message(message))
        metadata = retain_assistant_drafts(self.metadata, drafts)
        if reason:
            metadata["settlement_reason"] = str(reason)
        return replace(
            self,
            messages=_ensure_assistant_closure(tuple(closed)),
            state=state,
            revision=self.revision + 1,
            metadata=metadata,
        )

    def _require_active(self) -> None:
        if self.state != L1TurnState.ACTIVE:
            raise L1TurnProtocolError(
                f"L1 turn {self.turn_id} is already {self.state.value}; late update rejected"
            )


ReferenceCallback = Callable[[str, NativeHistoryReferenceFacts], None]
ReferenceHooks = tuple[ReferenceCallback, ReferenceCallback]
ReplacementReferenceCallback = Callable[[NativeHistoryReplacementFacts], None]
ReplacementReferenceHooks = tuple[ReplacementReferenceCallback, ReplacementReferenceCallback]


class L1TurnStore(SnapshotReferenceSource, CompactReferenceSource, EffortHistorySource, LegacyPreambleSource):
    """L1 owns streaming rounds; immutable history is indexed only for a request."""

    def __init__(self, turns: Iterable[L1TurnIR] = (), *, table_factory: TurnTableFactory | None = None) -> None:
        self._table_factory = table_factory or PythonTurnTable
        self._records = self._table_factory()
        if isinstance(self._records, SnapshotReferenceSource):
            self.capture_snapshot_references = self._records.capture_snapshot_references
        if isinstance(self._records, CompactReferenceSource):
            self.compact_references = self._records.compact_references
        if isinstance(self._records, LegacyPreambleSource):
            self.read_legacy_prefix = self._records.read_legacy_prefix
        if isinstance(self._records, EffortHistorySource):
            self.effort_reader = self._records.effort_reader
        self._change_listeners = []
        self._change_validators = []
        self._reference_hooks: list[ReferenceHooks | None] = []
        self._replacement_reference_hooks: list[ReplacementReferenceHooks | None] = []
        self._view_sources = None
        self._view = None
        self._continuity_view: Continuity | None = None
        self._continuity_view_key: tuple[str, str, int] | None = None
        self._portable_summary_turn_id = ""
        self.replace_all(turns)

    def round_safety(self, turn_id: str) -> RoundSafetyEvidence:
        return self._records.round_safety(turn_id)

    def frozen_preamble_value(self, epoch: str) -> PreamblePin | None:
        return self._records.frozen_preamble(epoch)

    def frozen_preamble(self, epoch: str) -> tuple[LLMMessageIR, ...] | None:
        pin = self.frozen_preamble_value(epoch)
        return pin.messages if pin is not None else None

    def has_successful_tool(self, alias: str) -> bool:
        return self._records.has_successful_tool(alias)

    def native_active_projection(self, turn: L1TurnIR | NativeActiveTurn, *, preserve_scoped: bool = False, dynamic_id: str = "") -> NativeActiveSelection | None:
        return self._records.native_active_projection(turn, preserve_scoped=preserve_scoped, dynamic_id=dynamic_id)

    def native_projection_batch(self, turn: L1TurnIR, *, preserve_scoped: bool = False) -> NativeHistoryBatch | None:
        return self._records.native_projection_batch(turn, preserve_scoped=preserve_scoped)

    def project_request_seed(self, turn_id: str, source: NativeHistoryBatch, head: NativeHistoryBatch) -> NativeHistoryBatch | None:
        return self._records.project_request_seed(turn_id, source, head)

    @property
    def supports_selected_seed(self) -> bool:
        return self._records.supports_selected_seed

    def project_selected_request_seed(self, source_id: str, settled: NativeSettledHistory, cut: CutPosition,
                                      active: NativeHistoryBatch | None, tail_header: bool
                                      ) -> tuple[NativeHistoryBatch, Callable[[], LLMMessageIR]] | None:
        return self._records.project_selected_request_seed(source_id, settled, cut, active, tail_header)

    def select_native_history(self, input_id: str, *, preserve_scoped: bool = False) -> "NativeSettledHistory | None":
        return self._records.select_native_history(input_id, preserve_scoped=preserve_scoped)

    def select_native_control_history(self) -> "tuple[NativeSettledHistory, bool, bool] | None":
        return (self._records.select_native_control_history()
                if isinstance(self._records, NativeControlSelectionPort) else None)

    @property
    def supports_native_control_projection(self) -> bool:
        return (isinstance(self._records, NativeControlProjectionPort)
                and self._records.supports_native_control_projection)

    def select_native_control_projection(self, cut: CutPosition) -> NativeControlHistory | None:
        return (self._records.select_native_control_projection(cut)
                if isinstance(self._records, NativeControlProjectionPort) else None)

    def native_promotable(self, whole: int, intra: int, include_active: bool) -> tuple[int, int] | None:
        return self._records.native_promotable(whole, intra, include_active)

    def restrict_compact_cut(self, proof: NativeFrozenSpan, whole: int, intra: int) -> NativeCompactRestriction | None:
        return self._records.restrict_compact_cut(proof, whole, intra)

    def project_compact_successor(self, proof: NativeFrozenSpan, stable: tuple[LLMMessageIR, ...]) -> NativeRightMessages | None:
        return self._records.project_compact_successor(proof, stable)

    def capture_frozen_source(self, whole: int, intra: int, suffix: str) -> NativeFrozenSource | None:
        return self._records.capture_frozen_source(whole, intra, suffix)

    def capture_diagnostic_right(self, whole: int, intra: int) -> NativeDiagnosticRight | None:
        return self._records.capture_diagnostic_right(whole, intra)

    def capture_frozen_span(self, whole: int, intra: int, stamp: str) -> NativeFrozenSpan | None:
        return self._records.capture_frozen_span(whole, intra, stamp)

    def validate_frozen_span(self, proof: NativeFrozenSpan) -> bool:
        return self._records.validate_frozen_span(proof)

    def prepare_native_submission(self, fence: SubmissionFence, ids: frozenset[str]) -> NativeSubmissionSelection | None:
        return self._records.prepare_native_submission(fence, ids)

    def validate_native_submission(self, proof: NativeSubmissionMessages, fence: SubmissionFence,
                                   whole: int, intra: int, ids: tuple[str, ...]) -> bool:
        return self._records.validate_native_submission(proof, fence, whole, intra, ids)

    def restored_cut_extent(self, position: int, include_boundary: bool) -> tuple[int, int]:
        return self._records.restored_cut_extent(position, include_boundary)

    def prepare_restored_root(self, original: list[Mapping[str, Any]], raw: Any) -> StampTuple | None:
        return self._records.prepare_restored_root(original, raw)

    def capture_native_archive(self, prior: HistoryCursor = EMPTY_HISTORY_CURSOR, *,
                               identities_only: bool = False) -> NativeArchiveCapture | None:
        return self._records.checkpoint_archive(prior, identities_only)

    def capture_native_reset_archive(self, request: tuple[str, str, str]) -> NativeResetArchiveCapture | None:
        return self._records.checkpoint_reset_archive(request)

    def capture_complete_native_history(self) -> NativeHistoryCapture | None:
        """A full detached checkpoint of the selected owner, not an L1 IR view."""
        return self._records.checkpoint_native(EMPTY_HISTORY_CURSOR)

    def checkpoint_native(self, prior: HistoryCursor) -> NativeHistoryCapture:
        capture = self._records.checkpoint_native(prior)
        if capture is None:
            raise L1TurnProtocolError("native checkpoint requires the native L1 owner")
        return capture

    def new_like(self, turns: Iterable[L1TurnIR] = ()) -> L1TurnStore:
        return L1TurnStore(turns, table_factory=self._table_factory)

    def restore_cold_records(self, original: list[Mapping[str, Any]]) -> frozenset[str] | None:
        restored = self.restore_cold_snapshot(original, None)
        return restored[0] if restored is not None else None

    def restore_cold_snapshot(self, original: list[Mapping[str, Any]], raw_root: Any) -> tuple[frozenset[str], StampTuple | None] | None:
        """Only a private, empty candidate can import detached history records."""
        self._require_cold_candidate()
        result = self._records.prepare_cold_records(original, raw_root)
        return self._publish_cold_candidate(result) if result is not None else None

    def restore_cold_recovery(self, history: NativeRecoveryHistory) -> tuple[frozenset[str], StampTuple | None]:
        self._require_cold_candidate()
        return self._publish_cold_candidate(self._records.prepare_cold_recovery(history))

    def _require_cold_candidate(self) -> None:
        if self._records.ids() or self._change_listeners or self._change_validators or self._reference_hooks or self._replacement_reference_hooks:
            raise L1TurnProtocolError("cold history import requires a detached empty candidate")

    def _publish_cold_candidate(self, result: NativeColdRestore) -> tuple[frozenset[str], StampTuple | None]:
        with result.reservation:
            continuity = result.summary
            result.reservation.publish()
        self._remember_summary(result.summary_turn, continuity)
        self._invalidate_view()
        return result.conversation_turns, result.stamp

    def add_change_listener(self, listener, *, validate=None,
                            validate_references: ReferenceCallback | None = None,
                            changed_references: ReferenceCallback | None = None,
                            validate_replacement_references: ReplacementReferenceCallback | None = None,
                            changed_replacement_references: ReplacementReferenceCallback | None = None) -> None:
        """Register a core ownership hook, not an extension notification.

        Validation may reject before publication. The ownership hook runs
        inside publication and must handle ordinary failures conservatively
        without raising. Extension notifications belong after root commit
        (MemoryService's after_commit or Core's event bus).
        """
        if (validate_references is None) != (changed_references is None):
            raise ValueError("native history reference hooks must be registered as a pair")
        if (validate_replacement_references is None) != (changed_replacement_references is None):
            raise ValueError("native compact reference hooks must be registered as a pair")
        if listener not in self._change_listeners:
            self._change_listeners.append(listener)
            self._change_validators.append(validate)
            self._reference_hooks.append((validate_references, changed_references)
                                         if validate_references is not None and changed_references is not None else None)
            self._replacement_reference_hooks.append((validate_replacement_references, changed_replacement_references)
                if validate_replacement_references is not None and changed_replacement_references is not None else None)

    def remove_change_listener(self, listener) -> None:
        if listener in self._change_listeners:
            position = self._change_listeners.index(listener)
            self._change_validators.pop(position)
            self._reference_hooks.pop(position)
            self._replacement_reference_hooks.pop(position)
            self._change_listeners.remove(listener)

    def _validate_change(self, turns) -> None:
        for validate in self._change_validators:
            if validate is not None:
                validate(turns)

    def _notify_change(self, old, new) -> None:
        for listener in self._change_listeners:
            listener(old, new)

    def _invalidate_view(self) -> None:
        self._view_sources = None
        self._view = None

    @property
    def turns(self) -> tuple[L1TurnIR, ...]:
        return tuple(self.get(turn_id) for turn_id in self._records.ids())

    def read_range(self, start: int, stop: int | None = None) -> tuple[int, tuple[L1TurnIR, ...]]:
        """Detached index extent plus only the requested physical records."""
        total, selected = self._records.id_range(start, stop)
        values = []
        for identity in selected:
            value = self.get(identity)
            if value is None:
                raise L1TurnProtocolError("indexed L1 record disappeared")
            values.append(value)
        return total, tuple(values)

    def read_boundary(self, position: int, count: int, *, prefix: bool) -> L1TurnIR | None:
        identity = self._records.identity_at(position)
        if identity is None:
            raise L1TurnProtocolError("intra-turn cut outside history")
        return self._records.read_boundary(identity, count, prefix=prefix)

    def prefix_contains_turn(self, turn_id: str, cut: CutPosition) -> bool:
        return self._records.prefix_contains_turn(turn_id, cut)

    def turn_identity_at(self, position: int) -> str | None:
        """Read the physical identity index, not the frozen record payload."""
        return self._records.identity_at(position)

    def is_active(self, turn_id: str) -> bool:
        return self._records.is_active(str(turn_id or "").strip())

    @property
    def conversation_stamps_owned(self) -> bool:
        return self._records.conversation_stamps_owned

    def conversation_membership(self, keys: ConversationKeys) -> bytes:
        return self._records.conversation_membership(keys)

    def contains_message(self, turn_id: str, identity: str) -> bool:
        return self._records.contains_message(str(turn_id or "").strip(), identity)

    @property
    def summary_turn_id(self) -> str:
        """The published owner of the compact seed."""
        identity = self._records.summary_identity()
        return self._portable_summary_turn_id if identity is None else identity[0]

    @property
    def continuity_identity(self) -> tuple[str, str, int]:
        """Observe the committed seed coordinates without reading its body."""
        identity = self._records.summary_identity()
        if identity is not None:
            return identity
        return (self._portable_summary_turn_id,
                self._continuity_view.source_id if self._continuity_view is not None else "", 0)

    @property
    def continuity_source_id(self) -> str:
        return self.continuity_identity[1]

    @property
    def continuity(self) -> Continuity | None:
        # Native publication, not this presentation cache, selects the
        # summary source. Resolve just that exact record on a cache miss.
        identity = self._records.summary_identity()
        return self.continuity_for_identity(identity)

    def continuity_for_identity(self, identity: tuple[str, str, int] | None) -> Continuity | None:
        if identity is None or identity == self._continuity_view_key:
            return self._continuity_view
        turn_id, source_id, _ = identity
        if not source_id:
            self._continuity_view, self._continuity_view_key = None, identity
            return None
        view = self._records.summary_presentation(identity)
        if view is None or view.source_id != source_id or self._records.summary_identity() != identity:
            raise L1TurnProtocolError("native summary identity changed during presentation")
        self._continuity_view, self._continuity_view_key = view, identity
        return view

    def _remember_summary(self, turn_id: str, view: Continuity | None) -> None:
        identity = self._records.summary_identity()
        if identity is None:
            self._portable_summary_turn_id = turn_id
            self._continuity_view = view
            self._continuity_view_key = None
        elif identity[:2] == (turn_id, view.source_id if view is not None else ""):
            self._continuity_view, self._continuity_view_key = view, identity
        else:
            # A cache cannot publish or override a native selection.
            self._continuity_view, self._continuity_view_key = None, None

    def append(self, turn: L1TurnIR) -> None:
        previous = self.continuity
        continuity = previous or self._read_continuity(turn)
        with self._records.prepare(TurnChange.APPEND, (turn,)) as prepared:
            self._validate_change((turn,))
            prepared.publish()
        self._notify_change((), (turn,))
        if self._records.summary_identity() is None:
            if self._continuity_view is None and continuity is not None:
                self._remember_summary(turn.turn_id, continuity)
        elif previous is None and continuity is not None:
            self._remember_summary(turn.turn_id, continuity)
        self._invalidate_view()

    @staticmethod
    def _read_continuity(turn: L1TurnIR) -> Continuity | None:
        message = next((m for m in turn.messages
                        if m.semantic_kind == "runtime_context_summary" and (m.text.strip() or is_native_window(m))), None)
        return Continuity.from_message(message, turn.metadata) if message is not None else None

    def project_continuity(self, messages: list[LLMMessageIR]) -> list[LLMMessageIR]:
        continuity = self.continuity
        if continuity is None:
            return messages
        if continuity.native_window is not None:
            return continuity.project_standalone(messages)
        if not continuity.anchor:
            identity = self.continuity_identity
            hooks = self._native_mutation_hooks()
            selected = self._records.prepare_continuity_anchor(identity, tuple(m.message_id for m in messages),
                                                               references=bool(hooks))
            if selected is not None:
                old = updated = None
                mutation = selected.mutation
                if mutation is not None:
                    if hooks is not None:
                        self._publish_native_mutation(identity[0], mutation, hooks)
                    else:
                        # A legacy observer is entitled to the same detached
                        # old/new summary DTOs, not a scan of the entire L1.
                        with mutation.reservation:
                            old = self.get(identity[0])
                            if old is None:
                                raise L1TurnProtocolError("native continuity record disappeared")
                            updated = replace(old, revision=old.revision + 1,
                                              metadata={**old.metadata, ANCHOR_KEY: selected.anchor})
                            self._validate_change((updated,))
                            if self.get(identity[0]) is not old:
                                raise L1TurnProtocolError("continuity changed during publication preparation")
                            mutation.reservation.publish()
                        self._invalidate_view()
                observed = self._records.summary_identity()
                if observed != (identity[0], identity[1], selected.token):
                    raise L1TurnProtocolError("native continuity anchor publication identity changed")
                continuity = replace(continuity, anchor=selected.anchor)
                self._continuity_view, self._continuity_view_key = continuity, observed
                if old is not None and updated is not None:
                    self._notify_change((old,), (updated,))
            else:
                # Explicit portable/older comparison store.
                from pal.memory.continuity import is_summary_projection
                visible = {m.message_id for m in messages}
                anchor = next((m.message_id for turn in self.turns for m in turn.messages
                               if m.message_id in visible and m.role == MessageRole.USER
                               and m.semantic_kind != "pal_prompt_context" and not is_summary_projection(m)),
                              continuity.standalone_id)
                source = self.get(self.summary_turn_id)
                self.replace(replace(source, revision=source.revision + 1,
                                     metadata={**source.metadata, ANCHOR_KEY: anchor}))
                continuity = self.continuity
        return continuity.project(messages)

    def begin(self, turn_id: str, *, user_text: str = "", user_message: LLMMessageIR | None = None,
              metadata: Mapping[str, Any] | None = None) -> L1TurnIR:
        turn = L1TurnIR.begin(str(turn_id or "").strip(), user_text=user_text,
                              user_message=user_message, metadata=metadata)
        self.append(turn)
        return turn

    def get(self, turn_id: str) -> L1TurnIR | None:
        key = str(turn_id or "").strip()
        return self._records.get(key)

    def native_active_record(self, turn_id: str) -> NativeActiveRead | None:
        return self._records.active_record(str(turn_id or "").strip())

    def active_record(self, turn_id: str) -> L1TurnIR | NativeActiveTurn | None:
        key = str(turn_id or "").strip()
        receipt = self.native_active_record(key)
        if receipt is not None:
            return receipt.value
        turn = self.get(key)
        return turn if turn is not None and turn.state == L1TurnState.ACTIVE else None

    def require_active(self, turn_id: str) -> L1TurnIR:
        turn = self.get(turn_id)
        if turn is None:
            raise L1TurnProtocolError(f"unknown L1 turn: {turn_id}")
        turn._require_active()
        return turn

    def _native_mutation_hooks(self) -> tuple[ReferenceHooks, ...] | None:
        # A legacy observer explicitly requires a whole L1 snapshot. Select
        # the compatibility path before admitting a native mutation.
        if any(hook is None for hook in self._reference_hooks):
            return None
        return tuple(hook for hook in self._reference_hooks if hook is not None)

    def _publish_native_mutation(self, turn_id: str, prepared: NativeToolMutation,
                                      hooks: tuple[ReferenceHooks, ...]) -> None:
        facts = prepared.references
        with prepared.reservation:
            if hooks:
                if facts is None:
                    raise L1TurnProtocolError("native history reference facts missing")
                for validate, _ in hooks:
                    validate(turn_id, facts)
            if self._native_mutation_hooks() != hooks:
                raise L1TurnProtocolError("history reference ownership changed during L1 preparation")
            prepared.reservation.publish()
        self._invalidate_view()
        if facts is not None:
            for _, changed in hooks:
                changed(turn_id, facts)

    def publish_native_opening(self, turn_id: str, request: OpeningInput, *, effort: OpeningEffortPolicy | None = None) -> bool:
        # Summary seeds install a Continuity object through the compatibility append hook.
        kind = (request.registered_body.semantic_kind if request.registered_body is not None else
                request.user_message.semantic_kind if request.user_message is not None else "")
        if kind == "runtime_context_summary":
            return False
        hooks = self._native_mutation_hooks()
        if hooks is None:
            return False
        key = str(turn_id or "").strip()
        if effort is None:
            receipt = self._records.prepare_opening(key, request, references=bool(hooks))
        else:
            receipt = self._records.prepare_opening(key, request, references=bool(hooks), effort=effort)
        if receipt is None:
            return False
        if receipt.mutation is not None:
            try:
                self._publish_native_mutation(key, receipt.mutation, hooks)
            except (Exception, asyncio.CancelledError) as error:
                if receipt.mutation.reservation.published:
                    raise OpeningPublishedError("opening observer failed after publication") from error
                raise
        return True

    def publish_native_context(self, turn_id: str, request: ContextAppend | InterjectionAppend) -> bool:
        key = str(turn_id or "").strip()
        hooks = self._native_mutation_hooks()
        if hooks is None:
            return False
        receipt = self._records.prepare_context(key, request, references=bool(hooks))
        if receipt is None:
            return False
        if receipt.mutation is not None:
            try:
                self._publish_native_mutation(key, receipt.mutation, hooks)
            except (Exception, asyncio.CancelledError) as error:
                if isinstance(request, InterjectionAppend) and receipt.mutation.reservation.published:
                    raise InterjectionPublishedError("interjection observer failed after publication") from error
                raise
        return True

    def publish_native_tool_contexts(self, turn_id: str, pin: NativeIRPin,
                                     groups: tuple[tuple[ToolContextMessageIR, ...], ...]) -> bool:
        key = str(turn_id or "").strip()
        hooks = self._native_mutation_hooks()
        if hooks is None:
            return False
        receipt = self._records.prepare_tool_contexts(key, pin, groups, references=bool(hooks))
        if receipt is None:
            return False
        if receipt.mutation is not None:
            self._publish_native_mutation(key, receipt.mutation, hooks)
        return True

    def publish_native_prompt_plan(self, turn_id: str, request: PromptPlanRequest) -> tuple[LLMMessageIR, ...] | None:
        key = str(turn_id or "").strip()
        hooks = self._native_mutation_hooks()
        if hooks is None:
            return None
        receipt = self._records.prepare_prompt_plan(key, request, references=bool(hooks))
        if receipt is None:
            return None
        if receipt.mutation is not None:
            self._publish_native_mutation(key, receipt.mutation, hooks)
        if request.epoch:
            pin = self._records.frozen_preamble(request.epoch)
            if pin is None:
                raise L1TurnProtocolError("published context lost frozen preamble")
            return pin.messages
        if receipt.frozen is None:
            raise L1TurnProtocolError("native context plan lost frozen instructions")
        return receipt.frozen

    def publish_native_record_action(self, turn_id: str, action: RecordAction) -> NativeRecordPublication | None:
        key = str(turn_id or "").strip()
        hooks = self._native_mutation_hooks()
        if hooks is None:
            return None
        receipt = self._records.prepare_record_action(key, action, references=bool(hooks))
        if receipt is None:
            return None
        if receipt.mutation is None:
            return NativeRecordPublication(key, False)
        self._publish_native_mutation(key, receipt.mutation, hooks)
        return NativeRecordPublication(key, True, receipt.mutation.rollback)

    def rollback_native_record(self, publication: NativeRecordPublication) -> None:
        hooks = self._native_mutation_hooks()
        if hooks is None:
            raise L1TurnProtocolError("history reference ownership changed before closure rollback")
        prepared = self._records.prepare_record_rollback(publication, references=bool(hooks))
        self._publish_native_mutation(publication.turn_id, prepared, hooks)

    def publish_native_tool_result(self, turn_id: str, result: ToolResultIR, timestamp: str,
                                   *, rollback: bool, hint: ToolSuccessHint | None = None) -> NativeToolPublication | None:
        key = str(turn_id or "").strip()
        hooks = self._native_mutation_hooks()
        if hooks is None:
            return None
        prepared = self._records.prepare_tool_result(key, result, timestamp, rollback=rollback, references=bool(hooks), hint=hint)
        if prepared is None:
            return None
        self._publish_native_mutation(key, prepared, hooks)
        return NativeToolPublication(key, result.call_id, prepared.rollback)

    def rollback_native_tool_result(self, publication: NativeToolPublication) -> None:
        hooks = self._native_mutation_hooks()
        if hooks is None:
            raise L1TurnProtocolError("history reference ownership changed before native rollback")
        prepared = self._records.prepare_tool_rollback(publication, references=bool(hooks))
        self._publish_native_mutation(publication.turn_id, prepared, hooks)

    def stream_native_delta(self, turn_id: str, delta: NativeAssistantDelta, timestamp: str, *, owned_stamp: bool = False) -> bool:
        key = str(turn_id or "").strip()
        accepted = self._records.stream_native_delta(key, delta, timestamp, owned_stamp=owned_stamp)
        if accepted:
            self._invalidate_view()
        return accepted

    def stream_native_response(self, turn_id: str, message: LLMMessageIR, provisional: bool, timestamp: str, *, owned_stamp: bool = False) -> bool:
        key = str(turn_id or "").strip()
        accepted = self._records.stream_native_response(key, message, provisional, timestamp, owned_stamp=owned_stamp)
        if accepted:
            self._invalidate_view()
        return accepted

    def stream_assistant(self, turn_id: str, message: LLMMessageIR, *, owned_stamp: bool = False) -> None:
        key = str(turn_id or "").strip()
        self._records.stream_assistant(key, message, owned_stamp=owned_stamp)
        self._invalidate_view()

    def message(self, turn_id: str, message_id: str) -> LLMMessageIR | None:
        return self._records.message(str(turn_id or "").strip(), message_id)

    def replace(self, turn: L1TurnIR, *, before_publish: Callable[[], None] | None = None, after_publish: Callable[[], None] | None = None) -> None:
        current = self.get(turn.turn_id)
        if current is None:
            raise L1TurnProtocolError(f"unknown L1 turn: {turn.turn_id}")
        if turn.revision <= current.revision:
            raise L1TurnProtocolError("L1 replacement did not advance revision")
        self.restore_turn(turn, expected=current, before_publish=before_publish,
                          after_publish=after_publish)

    def restore_turn(self, turn: L1TurnIR, *, expected: L1TurnIR,
                     before_publish: Callable[[], None] | None = None, after_publish: Callable[[], None] | None = None) -> None:
        """Snapshot/rollback boundary with optional root-owned publication hooks.

        Validation and the final root guard precede physical publication.
        The root's prepared no-fail metadata commit runs before listeners;
        no external callback may acquire a second writer in that section.
        """
        if self.get(turn.turn_id) is not expected:
            raise L1TurnProtocolError("L1 changed during rollback")
        summary_turn = self.summary_turn_id
        continuity = self._read_continuity(turn) if turn.turn_id == summary_turn else self.continuity
        with self._records.prepare(TurnChange.REPLACE, (turn,)) as prepared:
            self._validate_change((turn,))
            if before_publish is not None:
                before_publish()
            if self.get(turn.turn_id) is not expected:
                raise L1TurnProtocolError("L1 changed during replacement preparation")
            prepared.publish()
        self._remember_summary(summary_turn, continuity)
        self._invalidate_view()
        if after_publish is not None:
            after_publish()
        self._notify_change((expected,), (turn,))

    def has_open_round(self, turn_id: str) -> bool:
        """True while an assistant streaming round is live for this turn.

        Round-safety evidence for compaction admission: an open round means
        the provider stream or its decoder bookkeeping has not closed yet.
        """
        return self._records.has_open_round(turn_id)

    def _native_replacement_hooks(self) -> tuple[ReplacementReferenceHooks, ...] | None:
        if any(hook is None for hook in self._replacement_reference_hooks):
            return None
        return tuple(hook for hook in self._replacement_reference_hooks if hook is not None)

    def native_compact_install_available(self, seed: L1TurnIR, proof: NativeFrozenSpan | None) -> bool:
        return (type(proof) is NativeFrozenSpan and self._records.compact_install_enabled
            and self._native_replacement_hooks() is not None and seed.state is L1TurnState.SETTLED
            and self._read_continuity(seed) is not None)

    def install_native_compact(self, seed: L1TurnIR, proof: NativeFrozenSpan, *,
                               before_publish: Callable[[], None], after_publish: Callable[[], None]) -> None:
        hooks = self._native_replacement_hooks()
        continuity = self._read_continuity(seed)
        if hooks is None or continuity is None or not self._records.compact_install_enabled:
            raise L1TurnProtocolError("selected native compact authority changed")
        prepared = self._records.prepare_compact_install(seed, proof, references=bool(hooks))
        with prepared.reservation:
            for validate, _ in hooks:
                validate(prepared.facts)
            if self._native_replacement_hooks() != hooks:
                raise L1TurnProtocolError("compact reference ownership changed during preparation")
            before_publish()
            if self._native_replacement_hooks() != hooks:
                raise L1TurnProtocolError("compact reference ownership changed before publication")
            # The native prepared ticket rejects any intervening table epoch;
            # no Python read of the unaffected R is needed for that fence.
            prepared.reservation.publish()
        self._remember_summary(seed.turn_id, continuity)
        self._invalidate_view()
        after_publish()
        for _, changed in hooks:
            changed(prepared.facts)

    def replace_all(self, turns: Iterable[L1TurnIR], *, before_publish: Callable[[], None] | None = None,
                    after_publish: Callable[[], None] | None = None) -> None:
        values = tuple(turns)
        summary_turn_id, continuity = "", None
        for turn in values:
            continuity = self._read_continuity(turn)
            if continuity is not None:
                summary_turn_id = turn.turn_id
                break
        previous = self.turns
        with self._records.prepare(TurnChange.REPLACE_ALL, values) as prepared:
            self._validate_change(values)
            if before_publish is not None:
                before_publish()
            current = self.turns
            if len(current) != len(previous) or any(a is not b for a, b in zip(current, previous)):
                raise L1TurnProtocolError("L1 changed during replacement preparation")
            prepared.publish()
        self._remember_summary(summary_turn_id, continuity)
        self._invalidate_view()
        if after_publish is not None:
            after_publish()
        self._notify_change(previous, values)

    def context_view(self, active_turn_id: str, settled_turns: Iterable[L1TurnIR] = ()) -> "L1ContextView":
        from pal.memory.context_view import L1ContextView, TurnView, projected_messages
        from pal.memory.native_selection import NativeActiveSelection, NativeActiveTurn, NativeSettledHistory
        active = self.active_record(active_turn_id)
        if active is None:
            active = self.get(active_turn_id)  # explicit compatibility read of missing/closed IDs
        selection = settled_turns if isinstance(settled_turns, NativeSettledHistory) else None
        selected = tuple(settled_turns) if selection is None else ()
        sources = (*selected, *((active,) if active is not None else ()))
        cache_sources = (selection, *sources) if selection is not None else sources
        old = self._view_sources
        if old is not None and old[0] == active_turn_id and len(old[1]) == len(cache_sources) and all(
            left is right for left, right in zip(old[1], cache_sources)
        ):
            return self._view
        views, coverage = {}, {}
        if selection is not None:
            for record in selection.records:
                views[record.turn_id] = record.context_view()
                for namespace, key, proof in record.facts.coverage:
                    coverage.setdefault((namespace, key), []).append((record.turn_id, proof))
        for turn in sources:
            if isinstance(turn, NativeActiveTurn):
                views[turn.turn_id] = turn.context_view()
                for namespace, key, proof in turn.facts.coverage:
                    coverage.setdefault((namespace, key), []).append((turn.turn_id, proof))
                continue
            facts = self._records.context_facts(turn, settled=turn is not active)
            if facts is not None:
                views[turn.turn_id] = TurnView(IndexedMessages(turn.messages, facts.positions), MappingProxyType(dict(facts.tool_results)))
                for namespace, key, proof in facts.coverage:
                    coverage.setdefault((namespace, key), []).append((turn.turn_id, proof))
                continue
            messages = projected_messages(turn, settled=turn is not active)
            calls = {part.call_id: m.message_id for m in messages for part in m.parts
                     if isinstance(part, ToolResultIR)}
            views[turn.turn_id] = TurnView.build(messages, calls)
            for namespace, value in turn.metadata.get("observation_coverage", {}).items():
                for key, proof in value.get("states", {}).items():
                    coverage.setdefault((namespace, key), []).append((turn.turn_id, proof))
        self._view = L1ContextView(views, {key: tuple(proofs) for key, proofs in coverage.items()})
        self._view_sources = (active_turn_id, cache_sources)
        return self._view

    def clear(self) -> None:
        self.replace_all(())


def source_stamp_for_turns(turns: Iterable["L1TurnIR"]) -> str:
    """Owner-issued digest over the ordered L1 turn identities.

    Capture and install verification share this function so a caller can
    never substitute a self-reported block count for the real stamp.
    """
    import hashlib

    parts: list[str] = []
    for turn in turns:
        state = str(getattr(turn.state, "value", turn.state) or "")
        message_ids = ";".join(
            str(message.message_id or "") for message in turn.messages
        )
        parts.append(
            f"{turn.turn_id}:{state}:{int(turn.revision)}:"
            f"{len(turn.messages)}:{message_ids}"
        )
    return hashlib.sha256("\n".join(parts).encode("utf-8")).hexdigest()


def left_message_digest(message: LLMMessageIR) -> str:
    import hashlib

    return hashlib.sha256(
        f"{message.role}|{message.state}|{message.parts!r}"
        f"|{message.semantic_kind}"
        f"|{message.prompt_region}|{message.replay!r}"
        f"|{message.metadata!r}|{message.instruction_scope}".encode("utf-8")
    ).hexdigest()


def left_span_stamp(turns: Iterable["L1TurnIR"]) -> str:
    """Owner-issued digest over immutable left-span message identity (F2).

    Unlike :func:`source_stamp_for_turns` (whole-history identity including
    per-turn state/revision), this basis is invariant to legal right-side
    growth inside the boundary turn — revision bumps and R-side settlement
    cannot invalidate a captured left — while any same-id change (parts,
    message state, semantic kind, replay envelope, delivery metadata)
    still rewrites the digest.  Whole-turn state/revision stay excluded so
    legal R growth never re-enters the identity.
    """
    import hashlib

    lines: list[str] = []
    for turn in turns:
        lines.append(turn.turn_id)
        for message in turn.messages:
            lines.append(f"{message.message_id}:{left_message_digest(message)}")
    return hashlib.sha256("\n".join(lines).encode("utf-8")).hexdigest()


def _repair_replay(replay, parts):
    from pal.llm.replay_acceptance import repair_replay_calls

    return repair_replay_calls(replay, {part.call_id for part in parts if isinstance(part, ToolCallIR)})


def retain_assistant_drafts(
    metadata: Mapping[str, Any], drafts: Iterable[LLMMessageIR],
) -> dict[str, Any]:
    """Keep interrupted source evidence outside executable/replayable messages."""
    value = thaw_json(metadata)
    for draft in drafts:
        value.setdefault("discarded_assistant_drafts", []).append(message_to_payload(draft))
    return value


def _close_message(message: LLMMessageIR) -> LLMMessageIR:
    # Closure changes lifecycle state, never the accepted model input.
    return replace(message, state=MessageState.COMPLETE)


def _ensure_assistant_closure(
    messages: tuple[LLMMessageIR, ...],
) -> tuple[LLMMessageIR, ...]:
    """Keep closed tool protocol legal for providers requiring role alternation."""

    if not messages or messages[-1].role != MessageRole.TOOL:
        return messages
    return (
        *messages,
        LLMMessageIR(
            role=MessageRole.ASSISTANT,
            parts=(
                TextPartIR(
                    "Tool interaction closed without a further assistant reply."
                ),
            ),
            semantic_kind="runtime_generated_closure",
            metadata={"pal_authored": True},
        ),
    )


def _validate_protocol(messages: tuple[LLMMessageIR, ...], *, allow_pending: bool) -> None:
    calls, results = _protocol_ids(messages)
    unknown = results - calls
    if unknown:
        raise L1TurnProtocolError(f"orphan tool results in L1: {sorted(unknown)}")
    if not allow_pending and calls != results:
        raise L1TurnProtocolError("settled L1 tool protocol is not closed")
