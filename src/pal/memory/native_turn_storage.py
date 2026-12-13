"""Owner-local Portal compatibility for the typed C++ L1 record table."""
from __future__ import annotations

from pal.memory.contracts import OpeningInput
from pal.memory.history_contracts import CutPosition, InitialSnapshotReferences, SnapshotReferenceSource, CompactReferenceSource, EffortHistorySource, EffortRoute, GenerationEffort, OpeningEffortPolicy

import json
import re
from dataclasses import replace
from pathlib import Path
from types import MappingProxyType
from uuid import uuid4
from enum import IntEnum
from functools import partial
from typing import Any, Mapping, Callable, NamedTuple, Protocol, TypeVar, cast, TYPE_CHECKING
from weakref import WeakValueDictionary, ref

if TYPE_CHECKING:
    from pal.memory.history_owner import StampTuple

from pal.llm.ir import NativeFrozenPreamble, LLMMessageIR, MessageRole, NativeAssistantDelta, NativeCompactBatch, NativeCompactPayload, NativeRightMessages, NativeHistoryBatch, NativeHistoryFacts, NativeHistorySeries, NativeHistoryRange, NativeRangeInput, NativeRangeComposer, NativeControlHistory
from pal.llm.native_message_envelope import MessageBodyPins, NativeMessageEnvelopeError, native_message_shell
from pal.llm.serde import message_from_payload, message_to_payload, part_from_payload, part_to_payload
from pal.memory.turn_ir import L1TurnIR, L1TurnState, left_message_digest
from pal.memory.continuity import Continuity
from pal.memory.turn_storage import apply_tool_success_hint, ConversationKeys, portable_conversation_membership, ContextAppend, ContextAppendKind, InterjectionAppend, boundary_slice, L1TurnProtocolError, NativeContextReceipt, NativeColdRestore, NativeCompactMutation, NativePromptPlanReceipt, PromptPlanRequest, NativeRecordReceipt, NativeRecordPublication, RecordAction, RecordDiscard, ConversationReply, CloseRecord, NativeToolMutation, NativeToolPublication, NativeContinuityAnchor, TurnChange, TurnReservation, TurnTableFactory, successful_tools, preamble_data
from pal.shared.json_values import thaw_json
from pal.shared.result_snapshot import NativeHistoryReplacementFacts, NativeHistoryReferenceFacts, ResultSnapshotRef, turn_snapshot_refs
from pal.shared.tool_protocol import EffectOutcome, ToolContextMessageIR, ToolResultIR, ToolSuccessHint
from pal.foundation.native_ir_pin import NativeIRPin, NativeIRPinKind
from pal.foundation.native_contracts import bind_native_factory, require_native_version
from pal.memory.persistence.contracts import NativeRecoveryHistory, HistoryCursor, NativeHistoryCapture, NativeArchiveCapture, NativeArchiveRows, NativeResetArchive, NativeResetArchiveCapture, NativeResetRecovery, NativeCheckpointPayload
from pal.memory.native_selection import NativeActiveMetadata, NativeActiveRead, NativeActiveSelection, NativeActiveTurn, NativeSelectedTurn, NativeSettledHistory
from pal.memory.native_ingress import InterjectionMemberWire, _interjection_member, _metadata_payload, _plain_user_text
from pal.memory.native_prompt_inputs import PromptPlanWire, encode_candidate, encode_checklist, encode_stable, _encode_message
from pal.memory.contracts import InterjectionRejectedError, L1CloseKind
from pal.memory.context_view import projected_messages
from pal.memory.native_submission import NativeDiagnosticRight, FrozenReplayFacts, NativeCompactRestriction, NativeFrozenSource, NativeFrozenSpan, NativeSubmissionMessages, NativeSubmissionSelection, SubmissionFence
from pal.memory.visibility_values import ContextRecordFacts, LegacyPreambleSource, LegacyPrefixReceipt, LegacyStableInstructions, PreamblePin, RoundSafetyEvidence, RoundSafetyKind, portable_round_safety
from pal.shared.json_values import freeze_json_mapping


class TableCode(IntEnum):
    OK = 0
    MISSING = 1
    DUPLICATE = 2
    STALE = 3
    INVALID = 4
    WRONG_OWNER = 5
    EXHAUSTED = 6
    WRONG_TICKET = 7
    SYNTAX = 8
    LIMIT = 9
    SCHEMA = 10
    UNSUPPORTED = 11
    PLAN = 12


class NativeTurnTableError(L1TurnProtocolError):
    def __init__(self, operation: str, code: TableCode, diagnostic: str) -> None:
        super().__init__(f"native L1 {operation} refused: {code.name.lower()}: {diagnostic}")
        self.code = code
        self.operation = operation


OpeningWire = (tuple[str, str | tuple[str, str, str, str] | None, str | None, str | OpeningEffortPolicy]
               | tuple[str, object, bool, str | OpeningEffortPolicy])
RecordActionWire = tuple[int, str, bool] | tuple[int, str, str, bool] | tuple[int, int, int, str, str, tuple[str, ...], bool, bool]
RecordReceiptWire = tuple[int, str, int, int, bool, object | None, object | None, bool, int]
ToolSnapshotWire = tuple[str, str, str, int, str, str]
ToolResultWire = tuple[str, str, str, bool, str, str | None, str | None, str, tuple[ToolSnapshotWire, ...], int | None, tuple[str, str] | None]
_TOOL_EFFECT_WIRE = {EffectOutcome.NONE: 0, EffectOutcome.NOT_STARTED: 1, EffectOutcome.NOT_APPLIED: 2,
                     EffectOutcome.APPLIED: 3, EffectOutcome.UNKNOWN: 4}
_TOOL_SURROGATE = re.compile(r"[\ud800-\udfff]")
_TOOL_SURROGATE_PAIR = re.compile(r"[\ud800-\udbff][\udc00-\udfff]")


def _encode_tool_open_object(value: Mapping[str, Any] | None) -> str | None:
    if value is None:
        return None
    if not value:
        return "{}"
    payload = json.dumps(thaw_json(value), separators=(",", ":"), allow_nan=False)
    if freeze_json_mapping(json.loads(payload)) != value:
        raise L1TurnProtocolError("tool result is not a lossless canonical IR value")
    return payload


def _tool_result_text(value: str) -> str:
    if not isinstance(value, str):
        raise L1TurnProtocolError("tool result is not a lossless canonical IR value")
    # JSON's decoder combines surrogate pairs; standalone surrogates cannot
    # enter a native UTF-8 value. Preserve the old two distinct refusals.
    if not value.isascii() and _TOOL_SURROGATE.search(value):
        if _TOOL_SURROGATE_PAIR.search(value):
            raise L1TurnProtocolError("tool result is not a lossless canonical IR value")
        raise NativeTurnTableError("prepare_tool_result", TableCode.SYNTAX, "invalid canonical IR JSON")
    return value


def _typed_tool_result_wire(result: ToolResultIR, hint: ToolSuccessHint | None) -> ToolResultWire:
    # The old whole-envelope round trip normalized types. Validate its fixed
    # fields directly; only genuinely open objects require JSON serialization.
    if not result.status or not isinstance(result.snapshot_refs, tuple):
        raise L1TurnProtocolError("tool result is not a lossless canonical IR value")
    if type(result.ok) is not bool:
        if bool(result.ok) != result.ok:
            raise L1TurnProtocolError("tool result is not a lossless canonical IR value")
        raise NativeTurnTableError("prepare_tool_result", TableCode.SCHEMA, "expected IR boolean")
    refs: list[ToolSnapshotWire] = []
    for ref in result.snapshot_refs:
        if type(ref) is not ResultSnapshotRef:
            raise L1TurnProtocolError("tool result is not a lossless canonical IR value")
        if not isinstance(ref.size_bytes, int) or isinstance(ref.size_bytes, bool) or not 0 <= ref.size_bytes < 2**64:
            raise NativeTurnTableError("prepare_tool_result", TableCode.SCHEMA, "invalid snapshot byte extent")
        refs.append((_tool_result_text(ref.snapshot_id), _tool_result_text(ref.path), _tool_result_text(ref.digest), int(ref.size_bytes),
                     _tool_result_text(ref.origin_call_id), _tool_result_text(ref.coverage)))
    return (_tool_result_text(result.call_id), _tool_result_text(result.name), _tool_result_text(result.content), result.ok, _tool_result_text(result.status),
            _encode_tool_open_object(result.structured), _encode_tool_open_object(result.context_delivery), _tool_result_text(result.replay_result_ref),
            tuple(refs), _TOOL_EFFECT_WIRE[result.effect] if result.effect is not None else None,
            (hint.alias, hint.body) if hint is not None else None)


InterjectionWire = tuple[tuple[InterjectionMemberWire, ...], bool, str] | tuple[tuple[InterjectionMemberWire, ...], bool, str, object, int]


_ActiveMetadata = TypeVar("_ActiveMetadata")
ActiveRecordWire = tuple[
    int, str, int, int, _ActiveMetadata, int | None, tuple[str, ...], tuple[str, ...], tuple[int, ...],
    tuple[int, str, tuple[tuple[str, int], ...], tuple[tuple[str, str], ...], tuple[tuple[str, str, str], ...]],
    tuple[tuple[str, int], ...], tuple[tuple[str, int], ...], object | None]


CompactReferenceWire = tuple[int, str, tuple[str, ...], tuple[tuple[int, str], ...]]


BorrowedFrozenTurn = tuple[int, str, int, int]
FrozenSourceWire = tuple[int, str, str, bool, object | None]
CompleteFrozenSource = Callable[[object, tuple[str, ...]], FrozenSourceWire]


ProjectionFactsWire = tuple[bool, bool, bool, bool, tuple[tuple[str, str, str], ...]] | tuple[bool, bool, bool, bool, tuple[tuple[str, str, str], ...], bool]
CompactInputFacts = ProjectionFactsWire
CompactInputWire = tuple[int, str, tuple[str, ...], object | None, object | None, CompactInputFacts]
ProjectCompactInput = Callable[[object, str, bool], CompactInputWire]
InsertCompactSeed = Callable[[object, str], CompactInputWire]
InsertPinnedCompactSeed = Callable[[object, str, object], CompactInputWire]
ReadCompactInput = Callable[[object], tuple[int, str, str]]
PinnedHistoryWire = tuple[str, str, MessageBodyPins]
HistoryRangeWire = tuple[object, object, int, int, str | None] | tuple[str, str] | PinnedHistoryWire
HistoryRangesWire = tuple[HistoryRangeWire, ...]
ComposeHistoryRanges = Callable[[HistoryRangesWire], CompactInputWire]
WarmSuffixCommand = tuple[tuple[object, ...], tuple[str, ...] | None, tuple[str, ...] | None, str, str]
WarmSuffixReceipt = tuple[int, tuple[tuple[int, int, int], ...]]
WarmSuffixPlanner = Callable[[WarmSuffixCommand], WarmSuffixReceipt]


SelectionFacts = ProjectionFactsWire
SelectionRows = tuple[tuple[str, tuple[int, str, int, int, tuple[str, ...], object | None, SelectionFacts],
    tuple[int, str, tuple[tuple[str, int], ...], tuple[tuple[str, str], ...], tuple[tuple[str, str, str], ...]], object,
    tuple[tuple[str, int], ...], tuple[tuple[str, int], ...]], ...]
SelectionWire = (tuple[int, str, int, bool, SelectionRows]
                 | tuple[int, str, int, bool, SelectionRows, tuple[object, SelectionFacts, int] | None])
ControlBatchWire = tuple[int, str, int, int, tuple[str, ...], object | None, SelectionFacts]
ControlSeedWire = tuple[ControlBatchWire, object]
ControlAdjustmentWire = tuple[int, int, bool, ControlBatchWire, object, object, SelectionFacts, int]
ControlProjectionWire = (tuple[int, str, bool, bool, ControlSeedWire | None]
                         | tuple[int, str, bool, bool, ControlSeedWire | None, ControlAdjustmentWire | None])


SummaryPresentationRow = tuple[int, str, str, str, str, str, str, str]
ColdRecordReply = tuple[int, str, int, tuple[int, ...], tuple[str, ...], str, SummaryPresentationRow | None]


class NativeTableBinding(Protocol):
    def initial_snapshot_references(self) -> tuple[int, str, int, tuple[str | tuple[str, object, bool, int], ...]]: ...
    def check_snapshot_epoch(self, expected: int) -> tuple[int, str]: ...
    def compact_result_ids(self) -> CompactReferenceWire: ...
    def compact_artifact_ids(self) -> CompactReferenceWire: ...
    def conversation_membership(self, keys: ConversationKeys) -> tuple[int, str, bytes]: ...
    def latest_effort_pin(self, route: EffortRoute) -> tuple[int, str, str]: ...
    def has_effort_update(self, route: EffortRoute, include_window: bool) -> tuple[int, str, bool]: ...
    def has_successful_tool(self, alias: str) -> tuple[int, str, bool]: ...
    def preamble_batch(self, epoch: str, token: int) -> tuple[int, str, object | None, object | None, bool]: ...
    def legacy_preamble(self, incarnation: str, generation: int, expected: int, materialize: bool) -> tuple[int, str, int, str]: ...
    def frozen_preamble(self, epoch: str, known: int) -> tuple[int, str, int, str]: ...
    def view_context(self, turn_id: str, token: int, settled: bool) -> tuple[int, str,
        tuple[tuple[str, int], ...], tuple[tuple[str, str], ...], tuple[tuple[str, str, str], ...]]: ...
    def round_safety(self, turn_id: str) -> tuple[int, str, int, tuple[str, ...]]: ...
    def project_settled(self, turn_id: str, token: int) -> tuple[int, str, int, int, tuple[str, ...], object | None]: ...
    def active_record(self, turn_id: str, token: int) -> ActiveRecordWire[str]: ...
    def active_record_facts(self, turn_id: str, token: int) -> ActiveRecordWire[tuple[bool, bool | None]]: ...
    def generation_effort(self, turn_id: str, token: int, policy: GenerationEffort) -> tuple[int, str, str | None]: ...
    def project_active(self, turn_id: str, token: int) -> tuple[
        tuple[int, str, int, int, tuple[str, ...], object | None, ProjectionFactsWire], object | None]: ...
    def project_scoped_active(self, turn_id: str, token: int, dynamic_id: str) -> tuple[
        tuple[int, str, int, int, tuple[str, ...], object | None, ProjectionFactsWire], object | None]: ...
    def project_scoped_settled(self, turn_id: str, token: int) -> tuple[int, str, int, int, tuple[str, ...], object | None,
        ProjectionFactsWire]: ...
    def project_request_seed(self, turn_id: str, token: int, head: object) -> tuple[
        tuple[int, str, int, int, tuple[str, ...], object | None, ProjectionFactsWire], object | None]: ...
    def project_selected_request_seed(self, query: tuple[object, str, int, int, object | None, bool]) -> tuple[
        tuple[int, str, int, int, tuple[str, ...], object | None, ProjectionFactsWire], object | None]: ...
    def project_settled_with_facts(self, turn_id: str, token: int) -> tuple[int, str, int, int, tuple[str, ...], object | None,
        ProjectionFactsWire]: ...
    def promotable(self, whole: int, intra: int, include_active: bool) -> tuple[int, str, int, int]: ...
    def submission_candidates(self, whole: int, intra: int) -> tuple[int, str, int, tuple[str, ...]]: ...
    def prepare_submission(self, fence: SubmissionFence, ids: tuple[str, ...], expected: int) -> tuple[int, str, int, int, int, tuple[str, ...], object | None]: ...
    def validate_submission(self, pin: object, fence: SubmissionFence, whole: int, intra: int, ids: tuple[str, ...]) -> tuple[int, str, bool]: ...
    def select_history(self, input_id: str, known: int) -> SelectionWire: ...
    def select_history_identity(self, input_id: str, known: int, preserve: bool) -> (
        tuple[SelectionWire, tuple[int, str, str, str, int]] |
        tuple[SelectionWire, tuple[int, str, str, str, int], object | None]): ...
    def select_scoped_history(self, input_id: str, known: int) -> SelectionWire: ...
    def control_selection(self, token: int) -> tuple[int, str, bool, bool]: ...
    def control_projection(self, token: int, whole: int, intra: int) -> ControlProjectionWire: ...
    def restored_cut_extent(self, position: int, include_boundary: bool) -> tuple[int, str, int, int]: ...
    def prepare_restored_root(self, original: tuple[str, ...], payload: str) -> tuple[int, str, StampTuple | None]: ...
    def checkpoint(self, prior: HistoryCursor) -> tuple[int, str, int, tuple[tuple[str, int], ...], object, str]: ...
    def checkpoint_reset_archive(self, request: tuple[str, str, str]) -> tuple[tuple[int, str, str, object | None], tuple[int, str, str, object | None]]: ...
    def checkpoint_archive(self, prior: HistoryCursor, identities_only: bool) -> tuple[tuple[int, str, int, tuple[tuple[str, int], ...], object, str], tuple[int, str, str, tuple[str, ...], str, int, int, bool]]: ...
    def index(self) -> tuple[int, str, tuple[tuple[str, int], ...]]: ...
    def is_active(self, turn_id: str) -> tuple[int, str, bool]: ...
    def contains_message(self, turn_id: str, identity: str) -> tuple[int, str, bool]: ...
    def prefix_contains_turn(self, turn_id: str, whole: int, intra: int) -> tuple[int, str, bool]: ...
    def identity_at(self, position: int) -> tuple[int, str, str]: ...
    def restrict_compact_cut(self, pin: object, whole: int, intra: int) -> tuple[int, str, int, int]: ...
    def summary_identity(self) -> tuple[int, str, str, str, int]: ...
    def read_summary(self, turn: str, source: str, token: int) -> SummaryPresentationRow: ...
    def lookup(self, turn_id: str) -> tuple[int, str, int]: ...
    def read(self, turn_id: str, token: int) -> tuple[int, str, str]: ...
    def open_round(self, turn_id: str) -> tuple[int, str, int]: ...
    def read_boundary(self, turn_id: str, token: int, count: int, prefix: bool) -> tuple[int, str, str | None]: ...
    def index_range(self, selection: slice) -> tuple[int, str, int, tuple[str, ...]]: ...
    def read_base(self, turn_id: str, token: int) -> tuple[int, str, str]: ...
    def read_round(self, turn_id: str, token: int) -> tuple[int, str, tuple[int, int, int, str, str] | None]: ...
    def prepare_compact_install(self, pin: object, whole: int, intra: int, stamp: str, seed: str, references: bool) -> tuple[int, str, int, int, tuple[tuple[str, object, bool, int], ...], tuple[str, ...]]: ...
    def prepare_pinned_compact_install(self, pin: object, whole: int, intra: int, stamp: str, seed: str, references: bool, output: object) -> tuple[int, str, int, int, tuple[tuple[str, object, bool, int], ...], tuple[str, ...]]: ...
    def project_compact_successor(self, pin: object, stable: str) -> tuple[CompactInputWire, object | None]: ...
    def capture_frozen_source(self, whole: int, intra: int, suffix: str, borrowed: tuple[int, ...]) -> FrozenSourceWire: ...
    def capture_mixed_source(self, whole: int, intra: int, suffix: str, borrowed: tuple[int, ...]) -> tuple[FrozenSourceWire, object | None, tuple[str | BorrowedFrozenTurn, ...], bool, tuple[tuple[str, str, str], ...]]: ...
    def capture_diagnostic_right(self, whole: int, intra: int) -> tuple[int, str, object | None]: ...
    def capture_frozen_span(self, whole: int, intra: int, stamp: str) -> tuple[int, str, object | None]: ...
    def validate_frozen_span(self, pin: object, whole: int, intra: int, stamp: str) -> tuple[int, str, bool]: ...
    def prepare_tool_contexts(self, turn_id: str, request: tuple[object, tuple[tuple[tuple[str, str, str, tuple[str, ...]], ...], ...]],
                              references: bool) -> tuple[int, str, int, int, bool, object | None, bool, int]: ...
    def prepare_opening(self, turn_id: str, request: OpeningWire,
                        references: bool) -> tuple[int, str, int, int, bool, object | None, bool, int]: ...
    def prepare_interjection(self, turn_id: str, request: InterjectionWire,
                             references: bool) -> tuple[int, str, int, int, bool, object | None, bool, int]: ...
    def prepare_context(self, turn_id: str, request: tuple[int, tuple[str, ...], int | None, str, str, str],
                        references: bool) -> tuple[int, str, int, int, bool, object | None, bool, int]: ...
    def prepare_prompt_plan(self, turn_id: str, request: PromptPlanWire, references: bool) -> tuple[int, str,
        tuple[int, str, int, int, bool, object | None, bool, int], str]: ...
    def prepare_continuity_anchor(self, query: tuple[str, str, int, tuple[str, ...], bool]) -> tuple[
        tuple[int, str, int, int, object | None, object | None, bool, int], str]: ...
    def prepare_record_action(self, turn_id: str, action: RecordActionWire, references: bool) -> RecordReceiptWire: ...
    def prepare_record_rollback(self, turn_id: str, pin: object, references: bool) -> RecordReceiptWire: ...
    def prepare_tool_result(self, turn_id: str, message_id: str, payload: str, timestamp: str, rollback: bool,
                            references: bool) -> tuple[int, str, int, int, object | None, object | None, bool, int]: ...
    def prepare_hinted_tool_result(self, turn_id: str, message_id: str, payload: str, timestamp: str,
                                   hint: tuple[str, str], rollback: bool, references: bool) -> tuple[int, str, int, int, object | None, object | None, bool, int]: ...
    def prepare_typed_tool_result(self, turn_id: str, message_id: str, payload: ToolResultWire, timestamp: str,
                                  rollback: bool, references: bool) -> tuple[int, str, int, int, object | None, object | None, bool, int]: ...
    def prepare_tool_rollback(self, turn_id: str, call_id: str, pin: object, references: bool) -> tuple[int, str, int, int, object | None, object | None, bool, int]: ...
    def stream_delta(self, turn_id: str, message_id: str, sequence: int, pin: object, timestamp: str) -> tuple[int, str, int]: ...
    def stream_response(self, turn_id: str, pin: object, provisional: bool, timestamp: str) -> tuple[int, str, int]: ...
    def stream_assistant(self, turn_id: str, payload: str) -> tuple[int, str, int]: ...
    def stream_delta_owned(self, turn_id: str, message_id: str, sequence: int, pin: object, timestamp: str) -> tuple[int, str, int]: ...
    def stream_response_owned(self, turn_id: str, pin: object, provisional: bool, timestamp: str) -> tuple[int, str, int]: ...
    def stream_assistant_owned(self, turn_id: str, payload: str) -> tuple[int, str, int]: ...
    def prepare(self, kind: int, payloads: tuple[str, ...]) -> tuple[int, str, int, tuple[int, ...]]: ...
    def prepare_cold_records(self, payloads: tuple[str, ...], repair_root: str) -> ColdRecordReply: ...
    def prepare_cold_snapshot(self, payloads: tuple[str, ...], repair_root: str, root: str) -> tuple[
        ColdRecordReply, StampTuple | None]: ...
    def prepare_cold_snapshot_packed(self, payload: bytes, repair_root: str) -> tuple[
        ColdRecordReply, StampTuple | None]: ...
    def prepare_cold_recovery_packed(self, records: bytes, repair_root: str, root: bytes) -> tuple[
        ColdRecordReply, StampTuple | None]: ...
    def publish(self, ticket: int) -> tuple[int, str]: ...
    def abort(self, ticket: int) -> tuple[int, str]: ...


class NativeTableModule(Protocol):
    HISTORY_COLD_RECORD_ENABLED: int
    HISTORY_CONVERSATION_STAMPS_ENABLED: int
    HISTORY_CONTROL_PROJECTION_ENABLED: int
    read_control_seed: Callable[[object], tuple[int, str, str]]
    HISTORY_PAYLOAD_ENABLED: int
    HISTORY_ROUND_ENABLED: int
    HISTORY_PROJECTION_FACTS_ENABLED: int
    HISTORY_TOOL_SUCCESS_ENABLED: int
    HISTORY_EFFORT_ENABLED: int
    HISTORY_GENERATION_FACTS_ENABLED: int
    HISTORY_LEGACY_PREAMBLE_ENABLED: int
    HISTORY_CONVERSATION_MEMBERSHIP_ENABLED: int
    HISTORY_COMPACT_PREFIX_ENABLED: int
    HISTORY_COMPACT_REFERENCES_ENABLED: int
    HISTORY_INITIAL_SNAPSHOT_REFERENCES_ENABLED: int
    HISTORY_SCOPED_PROMPT_ENABLED: int
    read_selected_metadata: Callable[[object], tuple[int, str, str]]
    HISTORY_PREAMBLE_BATCH_ENABLED: int
    HISTORY_PREAMBLE_ENABLED: int
    HISTORY_CONTEXT_FACTS_ENABLED: int
    HistoryTable: Callable[[int], NativeTableBinding]
    HISTORY_SUBMISSION_ENABLED: int
    compact_conversation_ids: Callable[[object], tuple[int, str, int, tuple[str, ...]]]
    HISTORY_COMPACT_PROJECTION_FACTS_ENABLED: int
    HISTORY_WARM_SUFFIX_ENABLED: int
    plan_warm_suffix: WarmSuffixPlanner
    HISTORY_RANGE_COMPOSITION_ENABLED: int
    HISTORY_PINNED_RANGE_ENABLED: int
    compose_history_ranges: ComposeHistoryRanges
    HISTORY_MIXED_SOURCE_ENABLED: int
    HISTORY_COMPACT_SUCCESSOR_ENABLED: int
    insert_compact_seed: InsertCompactSeed
    insert_pinned_compact_seed: InsertPinnedCompactSeed
    HISTORY_FROZEN_COMPACT_INPUT_ENABLED: int
    project_frozen_compact: ProjectCompactInput
    read_compact_input: ReadCompactInput
    HISTORY_FROZEN_COMPACT_REFS_ENABLED: int
    read_frozen_compact_refs: Callable[[object, bool], tuple[int, str, str]]
    complete_frozen_source: CompleteFrozenSource
    HISTORY_FROZEN_SOURCE_ENABLED: int
    HISTORY_ARCHIVE_CHECKPOINT_ENABLED: int
    HISTORY_FROZEN_ARCHIVE_ENABLED: int
    HISTORY_ARCHIVE_REFERENCE_ENABLED: int
    HISTORY_RESET_ARCHIVE_ENABLED: int
    HISTORY_CHECKPOINT_PIN_ENABLED: int
    read_checkpoint_payload: Callable[[object], bytes]
    read_reset_recovery: Callable[[object], tuple[int, str, int, tuple[tuple[str, int], ...], object, str]]
    read_frozen_archive: Callable[[object], tuple[int, str, str]]
    prepare_frozen_archive: Callable[[object, tuple[str, str, str, str, str]], tuple[int, str, bool, str, object | None]]
    read_frozen_turn: Callable[[object, int], tuple[int, str, str]]
    read_frozen_ids: Callable[[object], tuple[int, str, int, tuple[str, ...]]]
    HISTORY_FROZEN_SPAN_ENABLED: int
    HISTORY_DIAGNOSTIC_RIGHT_ENABLED: int
    read_diagnostic_right: Callable[[object], tuple[int, str, str]]
    HISTORY_BOUNDARY_READ_ENABLED: int
    HISTORY_COMPACT_RESTRICTION_ENABLED: int
    HISTORY_COMPACT_INSTALL_ENABLED: int
    read_submission: Callable[[object], tuple[int, str, str]]
    HISTORY_RESPONSE_PIN_ENABLED: int
    HISTORY_ACTIVE_RECORD_ENABLED: int
    HISTORY_REGISTERED_OPENING_ENABLED: int
    HISTORY_OPENING_ENABLED: int
    HISTORY_INTERJECTION_ENABLED: int
    HISTORY_CONTEXT_MUTATION_ENABLED: int
    HISTORY_TOOL_CONTEXT_ENABLED: int
    HISTORY_PROMPT_PLAN_ENABLED: int
    HISTORY_TEXT_CONTEXT_DIGEST_ENABLED: int
    HISTORY_RECORD_ACTION_ENABLED: int
    HISTORY_REPLAY_REPAIR_ENABLED: int
    __file__: str
    HISTORY_TOOL_MUTATION_ENABLED: int
    HISTORY_TOOL_HINT_ENABLED: int
    HISTORY_TYPED_TOOL_RESULT_ENABLED: int
    read_tool_references: Callable[[object], tuple[int, str, str]]
    HISTORY_DELTA_PIN_ENABLED: int
    HISTORY_ACTIVE_PROJECTION_ENABLED: int
    HISTORY_SCOPED_PROJECTION_ENABLED: int
    HISTORY_SELECTION_ENABLED: int
    HISTORY_SELECTION_IDENTITY_ENABLED: int
    HISTORY_SELECTED_SEED_ENABLED: int
    HISTORY_CONTINUITY_ANCHOR_ENABLED: int
    HISTORY_CONTROL_SELECTION_ENABLED: int
    read_selected_turn: Callable[[object], tuple[int, str, str]]
    read_selected_message: Callable[[object, int], tuple[int, str, str]]


def _check(operation: str, code: int, diagnostic: str) -> None:
    try:
        status = TableCode(code)
    except ValueError as exc:
        raise L1TurnProtocolError("unknown native L1 status") from exc
    if status is not TableCode.OK:
        raise NativeTurnTableError(operation, status, diagnostic)


def _encode(turn: L1TurnIR) -> str:
    payload = json.dumps({
        "turn_id": turn.turn_id,
        "state": turn.state.value,
        "revision": turn.revision,
        "metadata": thaw_json(turn.metadata),
        "messages": [message_to_payload(message) for message in turn.messages],
    }, separators=(",", ":"), allow_nan=False)
    # The compatibility view must be equal to its authoritative stored
    # value. Do not cache a permissive Python-only representation that the
    # canonical serializer would silently normalize (e.g. sets/map keys).
    if _decode(payload) != turn:
        raise L1TurnProtocolError("L1 turn is not a lossless canonical IR value")
    return payload


def _decode(payload: str) -> L1TurnIR:
    value = json.loads(payload)
    return L1TurnIR(
        turn_id=value["turn_id"], state=L1TurnState(value["state"]),
        revision=value["revision"], metadata=value["metadata"],
        messages=tuple(message_from_payload(m) for m in value["messages"]),
    )


def _read_selected_turn(read: Callable[[object], tuple[int, str, str]], pin: object) -> L1TurnIR:
    code, diagnostic, payload = read(pin)
    _check("read selected record", code, diagnostic)
    return _decode(payload)


def _read_selected_message(read: Callable[[object, int], tuple[int, str, str]], pin: object, position: int) -> LLMMessageIR:
    code, diagnostic, payload = read(pin, position)
    _check("read selected message", code, diagnostic)
    return message_from_payload(json.loads(payload))


def _read_submission(read: Callable[[object], tuple[int, str, str]], pin: object) -> tuple[LLMMessageIR, ...]:
    code, diagnostic, payload = read(pin)
    _check("read submission", code, diagnostic)
    return tuple(message_from_payload(item) for item in json.loads(payload))


def _selected_metadata(read: Callable[[object], tuple[int, str, str]], pin: object) -> Mapping[str, Any]:
    code, diagnostic, payload = read(pin)
    _check("read selected metadata", code, diagnostic)
    return freeze_json_mapping(json.loads(payload))


def _read_portable_snapshot_refs(pin: object) -> tuple[ResultSnapshotRef, ...]:
    return cast(tuple[ResultSnapshotRef, ...], pin)


class _NativeCompactReferences:
    def __init__(self, table: NativeTableBinding) -> None:
        self.table = table

    def result_ids(self) -> tuple[str, ...]:
        code, detail, ids, legacy = self.table.compact_result_ids()
        _check("compact result references", code, detail)
        if not legacy:
            return ids
        merged: list[str] = []
        start = 0
        for offset, field in legacy:
            if not start <= offset <= len(ids):
                raise L1TurnProtocolError("invalid retained result reference offset")
            merged.extend(ids[start:offset])
            refs = freeze_json_mapping({"refs": json.loads(field)})["refs"]
            merged.extend(str(ref) for ref in refs)
            start = offset
        merged.extend(ids[start:])
        return tuple(dict.fromkeys(merged))

    def artifact_ids(self) -> tuple[str, ...]:
        code, detail, ids, legacy = self.table.compact_artifact_ids()
        _check("compact artifact references", code, detail)
        if legacy:
            raise L1TurnProtocolError("unexpected legacy result field in artifact references")
        return ids


class _NativeEffortReader:
    def __init__(self, table: NativeTableBinding) -> None:
        self.table = table

    def generation_level(self, turn_id: str, token: int, policy: GenerationEffort) -> str | None:
        code, diagnostic, value = self.table.generation_effort(turn_id, token, policy)
        _check("generation effort", code, diagnostic)
        return value

    def latest_pin(self, route: EffortRoute) -> dict[str, Any] | None:
        code, diagnostic, pin = self.table.latest_effort_pin(route)
        _check("latest_effort_pin", code, diagnostic)
        return json.loads(pin) if pin else None

    def has_update(self, route: EffortRoute, include_window: bool) -> bool:
        code, diagnostic, found = self.table.has_effort_update(route, include_window)
        _check("has_effort_update", code, diagnostic)
        return found


def _read_legacy_prefix(table: NativeTableBinding, incarnation: str, generation: int, expected: int, materialize: bool) -> LegacyPrefixReceipt:
    code, diagnostic, token, payload = table.legacy_preamble(incarnation, generation, expected, materialize)
    _check("legacy preamble", code, diagnostic)
    if (expected and token != expected) or (token and materialize and not payload) or (payload and not token):
        raise L1TurnProtocolError("invalid legacy preamble receipt")
    return LegacyPrefixReceipt(token, payload)


class FrozenSourceReaders(NamedTuple):
    turn: Callable[[object, int], tuple[int, str, str]]
    ids: Callable[[object], tuple[int, str, int, tuple[str, ...]]]
    refs: Callable[[object, bool], tuple[int, str, str]] | None
    compact_input: tuple[ProjectCompactInput, ReadCompactInput] | None
    insert_seed: InsertCompactSeed | None = None
    insert_pinned: InsertPinnedCompactSeed | None = None
    prefix_pins: bool = False
    archive: Callable[[object], tuple[int, str, str]] | None = None
    archive_reference: Callable[[object, tuple[str, str, str, str, str]], tuple[int, str, bool, str, object | None]] | None = None


def _project_compact_input(readers: tuple[ProjectCompactInput, ReadCompactInput],
                           conversation_ids: Callable[[object], tuple[str, ...]] | None,
                           composer: NativeRangeComposer | None, pin: object,
                           stable: tuple[LLMMessageIR, ...], require_full_cut: bool) -> NativeRightMessages | None:
    payload = json.dumps([message_to_payload(m) for m in stable], ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    result = readers[0](pin, payload, require_full_cut)
    if result[0] == TableCode.UNSUPPORTED:
        return None
    return _compact_messages(result, readers[1], conversation_ids, composer=composer)


def _compact_messages(result: CompactInputWire, read: ReadCompactInput,
                      conversation_ids: Callable[[object], tuple[str, ...]] | None,
                      insert_seed: Callable[[LLMMessageIR], NativeRightMessages] | None = None, *,
                      composer: NativeRangeComposer | None = None,
                      cold_reader: Callable[[], tuple[LLMMessageIR, ...]] | None = None,
                      scope_clean: bool = True) -> NativeRightMessages:
    code, detail, ids, wire, raw, facts = result
    _check("project compact input", code, detail)
    if wire is None or raw is None:
        raise L1TurnProtocolError("missing frozen compact input")
    def read_messages() -> tuple[LLMMessageIR, ...]:
        status, detail, body = read(raw)
        _check("read frozen compact input", status, detail)
        return tuple(message_from_payload(m) for m in json.loads(body))
    batch = NativeCompactBatch(ids, wire, raw, NativeHistoryFacts(*facts, compact_scope_clean=scope_clean), conversation_ids, insert_seed, composer)
    return NativeRightMessages(batch, (), cold_reader or read_messages)


def _pinned_history_wire(raw: LLMMessageIR, wire: LLMMessageIR) -> PinnedHistoryWire | None:
    """Only serialize the externally authored shell of a native-owned message."""
    try:
        selected = native_message_shell(raw)
    except NativeMessageEnvelopeError as exc:
        raise L1TurnProtocolError(str(exc)) from exc
    if selected is None:
        return None
    if raw.parts is not wire.parts or raw.replay is not wire.replay:
        raise L1TurnProtocolError("pinned raw/wire history changed semantic ownership")
    def encode(message: LLMMessageIR) -> str:
        return json.dumps(message_to_payload(message), ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    return (encode(replace(wire, parts=selected.message.parts, replay=selected.message.replay)),
            encode(selected.message), selected.pins)


class _NativeRangeComposer:
    def __init__(self, compose: ComposeHistoryRanges, read: ReadCompactInput,
                 conversation_ids: Callable[[object], tuple[str, ...]] | None, *, pinned_messages: bool,
                 warm_suffix: WarmSuffixPlanner | None = None) -> None:
        self.compose = compose
        self.read = read
        self.conversation_ids = conversation_ids
        self.supports_pinned_messages = pinned_messages
        self._warm_suffix = warm_suffix

    @property
    def supports_warm_suffix(self) -> bool:
        return callable(self._warm_suffix)

    def plan_warm_suffix(self, batches: tuple[NativeHistoryBatch, ...], left: tuple[str, ...] | None,
                         prefix: tuple[str, ...] | None, anchor: str,
                         continuity_source: str) -> tuple[tuple[int, int, int], ...] | None:
        if self._warm_suffix is None:
            raise L1TurnProtocolError("native warm suffix planner unavailable")
        receipt = self._warm_suffix((tuple(batch.handle for batch in batches), left, prefix, anchor, continuity_source))
        if not isinstance(receipt, tuple) or len(receipt) != 2:
            raise L1TurnProtocolError("invalid native warm suffix receipt")
        code, ranges = receipt
        if type(code) is not int or not isinstance(ranges, tuple):
            raise L1TurnProtocolError("invalid native warm suffix receipt")
        if code == 1 and not ranges:
            return None
        if code != 0:
            raise L1TurnProtocolError("invalid native warm suffix input or receipt")
        previous_batch, previous_end = -1, 0
        for row in ranges:
            if not isinstance(row, tuple) or len(row) != 3:
                raise L1TurnProtocolError("invalid native warm suffix range")
            ordinal, first, count = row
            if (any(type(value) is not int for value in row)
                    or not 0 <= ordinal < len(batches)
                    or first < 0 or count <= 0 or first + count > len(batches[ordinal].message_ids)
                    or ordinal < previous_batch or (ordinal == previous_batch and first < previous_end)):
                raise L1TurnProtocolError("invalid native warm suffix range")
            previous_batch, previous_end = ordinal, first + count
        return ranges

    def __call__(self, ranges: tuple[NativeRangeInput, ...],
                 reader: Callable[[], tuple[LLMMessageIR, ...]]) -> NativeRightMessages:
        value: list[HistoryRangeWire] = []
        expected_ids: list[str] = []
        clean = True
        def encode(messages: list[LLMMessageIR]) -> str:
            return json.dumps([message_to_payload(m) for m in messages], ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        for item in ranges:
            if isinstance(item, NativeHistoryRange):
                value.append((item.batch.handle, item.batch.raw_handle if item.batch.raw_handle is not None else item.batch.handle,
                              item.first, item.count, item.region.value if item.region is not None else None))
                expected_ids.extend(item.batch.message_ids[item.first:item.first + item.count])
                clean &= item.batch.facts is not None and item.batch.facts.compact_scope_clean
            else:
                raw_rows: list[LLMMessageIR] = []
                wire_rows: list[LLMMessageIR] = []
                def flush() -> None:
                    if raw_rows:
                        value.append((encode(wire_rows), encode(raw_rows)))
                        raw_rows.clear()
                        wire_rows.clear()
                for raw, wire in zip(item.raw, item.wire, strict=True):
                    pinned = _pinned_history_wire(raw, wire) if self.supports_pinned_messages else None
                    if pinned is None:
                        raw_rows.append(raw)
                        wire_rows.append(wire)
                    else:
                        flush()
                        value.append(pinned)
                flush()
                expected_ids.extend(m.message_id for m in item.raw)
                clean &= item.compact_scope_clean
        result = self.compose(tuple(value))
        _check("compose history ranges", result[0], result[1])
        expected = tuple(expected_ids)
        if result[2] != expected or len(set(expected)) != len(expected):
            raise L1TurnProtocolError("native history range receipt identity changed")
        return _compact_messages(result, self.read, self.conversation_ids, composer=self, cold_reader=reader, scope_clean=clean)


def _read_frozen_compact_refs(read: Callable[[object, bool], tuple[int, str, str]], pin: object,
                              scope_safe: bool) -> list[dict[str, Any]] | None:
    code, detail, payload = read(pin, scope_safe)
    if code == TableCode.UNSUPPORTED:
        return None  # Historical metadata can require Python's dict/iterable semantics.
    _check("read frozen compact references", code, detail)
    refs = json.loads(payload)
    if not isinstance(refs, list):
        raise L1TurnProtocolError("invalid frozen compact references")
    return refs


def _read_diagnostic_right(read: Callable[[object], tuple[int, str, str]], pin: object) -> list[dict[str, Any]]:
    code, detail, body = read(pin)
    _check("read diagnostic R", code, detail)
    value = json.loads(body)
    if not isinstance(value, list) or any(not isinstance(item, dict) for item in value):
        raise L1TurnProtocolError("invalid diagnostic R snapshot")
    return value


def _archive_row(value: object) -> bool:
    return (isinstance(value, dict) and isinstance(value.get("message_id"), str)
            and isinstance(value.get("text"), str) and type(value.get("redacted")) is bool
            and "timestamp" in value and "_preview_refs" not in value)


def _read_frozen_archive(read: Callable[[object], tuple[int, str, str]], pin: object) -> list[dict[str, Any]]:
    code, detail, payload = read(pin)
    _check("read frozen dialogue archive", code, detail)
    rows = json.loads(payload)
    if not isinstance(rows, list) or not all(_archive_row(row) for row in rows):
        raise L1TurnProtocolError("invalid native frozen dialogue archive")
    return rows


def _prepare_frozen_archive(
    prepare: Callable[[object, tuple[str, str, str, str, str]], tuple[int, str, bool, str, object | None]],
    pin: object, request: tuple[str, str, str, str, str],
) -> tuple[dict[str, Any], object] | None:
    code, diagnostic, legacy, encoded, prepared = prepare(pin, request)
    _check("prepare frozen dialogue archive", code, diagnostic)
    if type(legacy) is not bool:
        raise L1TurnProtocolError("invalid native archive reference receipt")
    if legacy:
        if encoded or prepared is not None:
            raise L1TurnProtocolError("legacy archive reference received conflicting native preparation")
        return None
    header = json.loads(encoded)
    if (prepared is None or not isinstance(header, dict)
            or (header.get("compact_op_id"), header.get("conversation_id"), header.get("source_stamp"), header.get("timezone")) != request[:4]
            or not isinstance(header.get("ranges"), list)
            or not all(isinstance(item, dict) and isinstance(item.get("path"), str) for item in header["ranges"])):
        raise L1TurnProtocolError("invalid native archive reference receipt")
    return header, prepared


def _read_frozen_turn(read: Callable[[object, int], tuple[int, str, str]], pin: object, position: int) -> L1TurnIR:
    code, diagnostic, payload = read(pin, position)
    _check("read frozen turn", code, diagnostic)
    return _decode(payload)


def _read_compact_ids(read: Callable[[object], tuple[int, str, int, tuple[str, ...]]], operation: str, pin: object) -> tuple[str, ...]:
    code, diagnostic, count, ids = read(pin)
    _check(operation, code, diagnostic)
    if len(ids) != count:
        raise L1TurnProtocolError("compact message identity extent changed")
    return ids


class NativeTurnTable(SnapshotReferenceSource, CompactReferenceSource, EffortHistorySource, LegacyPreambleSource):
    """No owning Python copy of native history; weak views preserve identity
    only while a compatibility caller already holds that immutable record.
    """

    def __init__(self, constructor: Callable[[int], NativeTableBinding], *, initial_snapshot_references: bool = False, compact_references: bool = False, conversation_membership: bool = False, conversation_stamps: bool = False, projection_facts: bool = False, compact_id_reader: Callable[[object], tuple[str, ...]] | None = None, range_composer: NativeRangeComposer | None = None, tool_success: bool = False, tool_hint: bool = False, typed_tool_result: bool = False, effort_history: bool = False, metadata_reader: Callable[[object], tuple[int, str, str]] | None = None, scoped_prompt: bool = False, legacy_preamble: bool = False, preamble: bool = False, preamble_batch: bool = False, context_facts: bool = False, active_projection: bool = False, scoped_projection: bool = False, response_pin: bool = False, delta_pin: bool = False, tool_reference_reader: Callable[[object], tuple[int, str, str]] | None = None, context_mutation: bool = False, opening: bool = False, registered_opening: bool = False, interjection: bool = False, tool_context: bool = False, prompt_plan: bool = False, native_text_context_digest: bool = False, record_action: bool = False, replay_repair_root: str = "", active_record: bool = False, frozen_span: bool = False, frozen_readers: FrozenSourceReaders | None = None, complete_source: CompleteFrozenSource | None = None, compact_install: bool = False, compact_restriction: bool = False, boundary_read: bool = False, submission: Callable[[object], tuple[int, str, str]] | None = None, selection: tuple[Callable[[object], tuple[int, str, str]], Callable[[object, int], tuple[int, str, str]]] | None = None, control_selection: bool = False, diagnostic_right_reader: Callable[[object], tuple[int, str, str]] | None = None, archive_checkpoint: bool = False, reset_recovery_reader: Callable[[object], tuple[int, str, int, tuple[tuple[str, int], ...], object, str]] | None = None, checkpoint_payload_reader: Callable[[object], bytes] | None = None, control_seed_reader: Callable[[object], tuple[int, str, str]] | None = None, control_projection_enabled: bool = False, require_passive_contract: bool = False, selection_identity_enabled: bool = False, selected_seed_enabled: bool = False, continuity_anchor_enabled: bool = False) -> None:
        self._native = constructor(0)
        self._archive_checkpoint = archive_checkpoint
        self._reset_recovery_reader = reset_recovery_reader
        self._checkpoint_payload_reader = checkpoint_payload_reader
        self._diagnostic_right_reader = diagnostic_right_reader
        if initial_snapshot_references:
            self.capture_snapshot_references = self._capture_snapshot_references
        if compact_references:
            self.compact_references = _NativeCompactReferences(self._native)
        self._conversation_membership = conversation_membership
        self.conversation_stamps_owned = conversation_stamps
        if conversation_stamps:
            failure = "native conversation stamp contract unavailable"
            bind_native_factory(lambda: ((), self._native.stream_delta_owned), (), failure)
            bind_native_factory(lambda: ((), self._native.stream_response_owned), (), failure)
            bind_native_factory(lambda: ((), self._native.stream_assistant_owned), (), failure)
        if legacy_preamble:
            self.read_legacy_prefix = partial(_read_legacy_prefix, self._native)
        self._scoped_prompt = scoped_prompt
        self._metadata_reader = metadata_reader
        if effort_history:
            self.effort_reader = _NativeEffortReader(self._native)
        self._projection_facts = projection_facts
        self._compact_id_reader = compact_id_reader
        self._range_composer = range_composer
        self._tool_success = tool_success
        self._tool_hint = tool_hint
        self._typed_tool_result = typed_tool_result
        self._preamble_batch = preamble_batch
        self._preamble = preamble
        self._context_facts = context_facts
        self._submission = submission
        self._frozen_span = frozen_span
        try:
            self._prepare_pinned_install = self._native.prepare_pinned_compact_install
        except AttributeError:  # Existing installed images accept the complete compatibility seed.
            self._prepare_pinned_install = None
        self._frozen_readers = frozen_readers
        self._complete_source = complete_source
        try:
            self._prefix_contains = self._native.prefix_contains_turn
        except AttributeError:  # Earlier table images expose the individual index reads.
            self._prefix_contains = None
        try:
            self._project_request_seed = self._native.project_request_seed
        except AttributeError:
            self._project_request_seed = None
        self._boundary_read = boundary_read
        self._compact_restriction = compact_restriction
        self._compact_install = compact_install
        self._selection = selection
        self._continuity_anchor = (bind_native_factory(lambda: ((), self._native.prepare_continuity_anchor), (),
                                                        "native continuity anchor operation unavailable")
                                   if continuity_anchor_enabled else None)
        self._selected_seed = (bind_native_factory(lambda: ((), self._native.project_selected_request_seed), (),
                                                   "native selected seed operation unavailable")
                               if selected_seed_enabled else None)
        self._selection_identity = (bind_native_factory(lambda: ((), self._native.select_history_identity), (),
                                                       "native history selection identity method unavailable")
                                    if selection_identity_enabled else None)
        self._control_selection = control_selection
        self._control_projection: Callable[[int, int, int], ControlProjectionWire] | None
        try:
            self._control_projection = self._native.control_projection
        except AttributeError:
            self._control_projection = None
        self._control_seed_reader = control_seed_reader
        self._control_projection_cache: tuple[int, CutPosition, NativeControlHistory] | None = None
        self._active_projection = active_projection
        self._scoped_projection = scoped_projection
        if control_projection_enabled and not self.supports_native_control_projection:
            raise L1TurnProtocolError("advertised native control projection contract is incomplete")
        if require_passive_contract and not all(callable(method) for method in (
                self._prepare_pinned_install, self._prefix_contains, self._project_request_seed, self._control_projection)):
            raise RuntimeError("native passive history table methods unavailable")
        self._response_pin = response_pin
        self._delta_pin = delta_pin
        self._tool_reference_reader = tool_reference_reader
        self._context_mutation = context_mutation
        self._opening = opening
        self._registered_opening = registered_opening
        self._interjection = interjection
        self._tool_context = tool_context
        self._prompt_plan = prompt_plan
        self._native_text_context_digest = native_text_context_digest
        self._record_action = record_action
        self._replay_repair_root = replay_repair_root
        self._active_record_enabled = active_record
        self._active_record_cache: NativeActiveTurn | None = None
        self._selected_cache: tuple[str, int, NativeSettledHistory] | None = None
        self._selected_scoped_cache: tuple[str, int, NativeSettledHistory] | None = None
        self._cached_preamble: tuple[str, int, PreamblePin] | None = None
        self._views: WeakValueDictionary[int, L1TurnIR] = WeakValueDictionary()
        self._round_views: WeakValueDictionary[int, L1TurnIR] = WeakValueDictionary()
        self._message_views: WeakValueDictionary[int, LLMMessageIR] = WeakValueDictionary()

    def context_facts(self, turn: L1TurnIR, *, settled: bool) -> ContextRecordFacts | None:
        if not self._context_facts:
            return None
        code, diagnostic, token = self._native.lookup(turn.turn_id)
        if code == TableCode.MISSING:
            return None
        _check("context lookup", code, diagnostic)
        if self._views.get(token) is not turn:
            return None  # explicit detached compatibility snapshot
        code, diagnostic, positions, results, coverage = self._native.view_context(turn.turn_id, token, settled)
        _check("context facts", code, diagnostic)
        return ContextRecordFacts(positions, results, tuple((owner, key, freeze_json_mapping(json.loads(proof)))
                                                           for owner, key, proof in coverage))

    def round_safety(self, turn_id: str) -> RoundSafetyEvidence:
        if not self._context_facts:
            return portable_round_safety(self.get(turn_id))
        code, diagnostic, kind, unpaired = self._native.round_safety(turn_id)
        _check("round safety", code, diagnostic)
        return RoundSafetyEvidence(RoundSafetyKind(kind), unpaired)

    def frozen_preamble(self, epoch: str) -> PreamblePin | None:
        if not epoch:
            raise L1TurnProtocolError("empty prompt epoch")
        if self._preamble:
            cached = self._cached_preamble
            known = cached[1] if cached is not None and cached[0] == epoch else 0
            code, diagnostic, token, payload = self._native.frozen_preamble(epoch, known)
            _check("frozen preamble", code, diagnostic)
            if not token:
                self._cached_preamble = None
                return None
            if cached is not None and token == known:
                if payload:
                    raise L1TurnProtocolError("unexpected payload on warm preamble receipt")
                return cached[2]
            if not payload:
                raise L1TurnProtocolError("missing frozen preamble payload")
            raw = json.loads(payload)
            stable, sources = (raw, {}) if isinstance(raw, list) else (raw["stable"], raw["sources"])
            messages = tuple(message_from_payload(value) for value in stable)
            native = None
            if self._preamble_batch and messages:
                code, diagnostic, handle, wire, plain = self._native.preamble_batch(epoch, token)
                _check("preamble batch", code, diagnostic)
                if handle is None:
                    raise L1TurnProtocolError("missing frozen preamble batch")
                native = NativeFrozenPreamble(messages, handle, wire, plain)
            pin = PreamblePin(messages, freeze_json_mapping(sources), native)
            self._cached_preamble = (epoch, token, pin)
            return pin
        # Legacy optional ABI, selected before owner construction.
        for key in reversed(self.ids()):
            turn = self.get(key)
            value = preamble_data(turn) if turn is not None else None
            if value is not None and value[0] == epoch:
                return value[1]
        return None

    def has_successful_tool(self, alias: str) -> bool:
        if not alias:
            raise L1TurnProtocolError("empty tool alias")
        if self._tool_success:
            code, diagnostic, seen = self._native.has_successful_tool(alias)
            _check("tool success", code, diagnostic)
            return seen
        # Explicit legacy ABI compatibility, chosen at construction only.
        return any(alias in successful_tools(turn) for key in self.ids()
                   if (turn := self.get(key)) is not None)

    def active_record(self, turn_id: str) -> NativeActiveRead | None:
        if not self._active_record_enabled:
            return None
        if self._selection is None:
            raise L1TurnProtocolError("active record lacks compatibility pin reader")
        code, diagnostic, token = self._native.lookup(turn_id)
        if code == TableCode.MISSING:
            if self._active_record_cache is not None and self._active_record_cache.turn_id == turn_id:
                self._active_record_cache = None
            return NativeActiveRead(None)
        _check("active record lookup", code, diagnostic)
        cached = self._active_record_cache
        if cached is not None and cached.turn_id == turn_id and cached.token == token:
            return NativeActiveRead(cached)
        read = self._native.active_record_facts if self._metadata_reader is not None else self._native.active_record
        code, diagnostic, returned, revision, metadata, last, ids, excludable, results, context, tools, facts, pin = read(turn_id, token)
        if code == TableCode.UNSUPPORTED:
            if cached is not None and cached.turn_id == turn_id:
                self._active_record_cache = None
            return NativeActiveRead(None)
        _check("active record", code, diagnostic)
        if returned != token or pin is None or (last is None) != (not ids):
            raise L1TurnProtocolError("native active record receipt changed")
        status, detail, positions, tool_results, coverage = context
        _check("active record context", status, detail)
        roles = (MessageRole.SYSTEM, MessageRole.DEVELOPER, MessageRole.USER, MessageRole.ASSISTANT, MessageRole.TOOL)
        if last is not None and not 0 <= last < len(roles):
            raise L1TurnProtocolError("invalid active last role")
        if self._metadata_reader is None and isinstance(metadata, str):
            active_metadata = freeze_json_mapping(json.loads(metadata))
        elif self._metadata_reader is not None and isinstance(self.effort_reader, _NativeEffortReader) and isinstance(metadata, tuple):
            active_metadata = NativeActiveMetadata(*metadata, ref(self.effort_reader),
                partial(_selected_metadata, self._metadata_reader, pin))
        else:
            raise L1TurnProtocolError("invalid active metadata receipt")
        view = NativeActiveTurn(
            turn_id, token, revision, active_metadata, roles[last] if last is not None else None,
            ids, excludable, results, ContextRecordFacts(positions, tool_results, tuple(
                (ns, key, freeze_json_mapping(json.loads(proof))) for ns, key, proof in coverage)),
            pin, partial(_read_selected_turn, self._selection[0]), partial(_read_selected_message, self._selection[1]), tools, facts)
        self._active_record_cache = view
        return NativeActiveRead(view)

    def native_active_projection(self, turn: L1TurnIR | NativeActiveTurn, *, preserve_scoped: bool = False,
                                 dynamic_id: str = "") -> NativeActiveSelection | None:
        if not self._active_projection or (preserve_scoped and not self._scoped_projection):
            return None
        if self._selection is None:
            raise L1TurnProtocolError("active projection lacks compatibility pin reader")
        code, diagnostic, token = self._native.lookup(turn.turn_id)
        if code == TableCode.MISSING:
            return None
        _check("active projection lookup", code, diagnostic)
        if isinstance(turn, NativeActiveTurn):
            if self._active_record_cache is not turn or turn.token != token:
                return None
        elif self._views.get(token) is not turn:
            return None
        projection, raw = (self._native.project_scoped_active(turn.turn_id, token, dynamic_id) if preserve_scoped
                           else self._native.project_active(turn.turn_id, token))
        code, diagnostic, table, returned, ids, handle, facts = projection
        if code == TableCode.UNSUPPORTED:
            return None
        _check("project active", code, diagnostic)
        if returned != token or handle is None or raw is None:
            raise L1TurnProtocolError("active projection receipt changed its source token")
        # Active projections from newer images include the distinct proof
        # that a compact scope cannot expire any of their authored guidance.
        scope_clean = self._compact_id_reader is not None and (len(facts) == 6 or facts[6] is True)
        batch = NativeHistoryBatch(table, token, ids, handle, NativeHistoryFacts(*facts[:6], compact_scope_clean=scope_clean),
                                   self._compact_id_reader, compose_ranges=self._range_composer)
        return NativeActiveSelection(turn.turn_id, batch, raw, partial(_read_selected_turn, self._selection[0]), preserve_scoped, dynamic_id)

    def native_projection_batch(self, turn: L1TurnIR, *, preserve_scoped: bool = False) -> NativeHistoryBatch | None:
        if preserve_scoped and not self._scoped_projection:
            return None
        code, diagnostic, token = self._native.lookup(turn.turn_id)
        if code == TableCode.MISSING:
            return None
        _check("projection lookup", code, diagnostic)
        # The selected compatibility view must be the exact view the
        # table issued for this token. A same-revision reconstruction
        # or a stale replacement cannot claim native provenance.
        if self._views.get(token) is not turn:
            return None
        facts = None
        if self._projection_facts:
            code, diagnostic, table, returned_token, ids, handle, value = (self._native.project_scoped_settled(turn.turn_id, token) if preserve_scoped else self._native.project_settled_with_facts(turn.turn_id, token))
            facts = NativeHistoryFacts(*value, compact_scope_clean=self._compact_id_reader is not None)
        else:
            code, diagnostic, table, returned_token, ids, handle = self._native.project_settled(turn.turn_id, token)
        if code == TableCode.UNSUPPORTED:
            return None
        _check("project settled", code, diagnostic)
        if token != returned_token or handle is None:
            raise L1TurnProtocolError("native projection receipt changed its source token")
        return NativeHistoryBatch(table, token, ids, handle, facts, self._compact_id_reader, compose_ranges=self._range_composer)

    def native_promotable(self, whole: int, intra: int, include_active: bool) -> tuple[int, int] | None:
        if self._submission is None:
            return None
        code, diagnostic, target_whole, target_intra = self._native.promotable(whole, intra, include_active)
        _check("promotable position", code, diagnostic)
        return target_whole, target_intra

    @property
    def compact_install_enabled(self) -> bool:
        return self._compact_install

    def prepare_compact_install(self, seed: L1TurnIR, proof: NativeFrozenSpan, *, references: bool) -> NativeCompactMutation:
        if not self._compact_install or type(proof) is not NativeFrozenSpan:
            raise L1TurnProtocolError("native compact install unavailable")
        replay = seed.messages[0].replay if len(seed.messages) == 1 else None
        if self._prepare_pinned_install is not None and replay is not None and type(replay.payload) is NativeCompactPayload:
            marker, pins = replay.payload.seed_fields(prefix_pins=bool(self._frozen_readers and self._frozen_readers.prefix_pins))
            message = replace(seed.messages[0], replay=replace(replay, payload={"_pal_compaction": marker}))
            reply = self._prepare_pinned_install(proof._pin, proof.whole, proof.intra, proof.stamp,
                _encode(replace(seed, messages=(message,))), references, pins)
        else:
            reply = self._native.prepare_compact_install(proof._pin, proof.whole, proof.intra, proof.stamp, _encode(seed), references)
        code, diagnostic, ticket, token, rows, retired = reply
        _check("prepare_compact_install", code, diagnostic)
        if ticket <= 0:
            raise L1TurnProtocolError("invalid native compact ticket")

        def abort() -> None:
            _check("abort compact install", *self._native.abort(ticket))
            self._views.pop(token, None)

        try:
            if (token <= 0 or (references and not rows) or (not references and rows)
                    or any(pin is None or type(canonical) is not bool or type(count) is not int or count < 0
                           for _, pin, canonical, count in rows)):
                raise L1TurnProtocolError("invalid native compact receipt")
            facts = NativeHistoryReplacementFacts(tuple((identity, NativeHistoryReferenceFacts(pin, canonical, count,
                self._read_tool_reference_facts)) for identity, pin, canonical, count in rows), retired)
            if references and facts.successors[0][0] != seed.turn_id:
                raise L1TurnProtocolError("native compact seed reference missing")
            self._views[token] = seed
        except BaseException:
            abort()
            raise

        def publish() -> None:
            _check("publish compact install", *self._native.publish(ticket))
            self._active_record_cache = None
            self._selected_cache = None
            self._selected_scoped_cache = None
            self._control_projection_cache = None
            self._cached_preamble = None

        return NativeCompactMutation(TurnReservation(publish, abort), facts)

    def restrict_compact_cut(self, proof: NativeFrozenSpan, whole: int, intra: int) -> NativeCompactRestriction | None:
        if not self._compact_restriction:
            return None
        code, detail, target_whole, target_intra = self._native.restrict_compact_cut(proof._pin, whole, intra)
        if code == TableCode.MISSING:
            return NativeCompactRestriction(None)
        _check("restrict compact source", code, detail)
        return NativeCompactRestriction((target_whole, target_intra))

    def _borrowed_frozen_turn(self, item: BorrowedFrozenTurn, whole: int) -> L1TurnIR:
        position, identity, token, count = item
        turn = self.get(identity) if position < whole else self.read_boundary(identity, count, prefix=True)
        code, detail, current = self._native.lookup(identity)
        _check("locate borrowed compact turn", code, detail)
        if token != current:
            raise NativeTurnTableError("read borrowed compact turn", TableCode.STALE, "turn changed after capture")
        if turn is None or len(turn.messages) != count:
            raise L1TurnProtocolError("borrowed compact source extent changed")
        return turn

    def project_compact_successor(self, proof: NativeFrozenSpan, stable: tuple[LLMMessageIR, ...]) -> NativeRightMessages | None:
        readers = self._frozen_readers
        if readers is None or readers.compact_input is None or readers.insert_seed is None:
            return None
        payload = json.dumps([message_to_payload(m) for m in stable], ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        result, successor = self._native.project_compact_successor(proof._pin, payload)
        if result[0] == TableCode.UNSUPPORTED:
            return None
        _check("project compact successor", result[0], result[1])
        if successor is None:
            raise L1TurnProtocolError("missing compact successor receipt")
        read, insert, conversation_ids = readers.compact_input[1], readers.insert_seed, self._compact_id_reader
        insert_pinned = readers.insert_pinned
        def with_seed(seed: LLMMessageIR) -> NativeRightMessages:
            replay = seed.replay
            if insert_pinned is not None and replay is not None and type(replay.payload) is NativeCompactPayload:
                marker, pins = replay.payload.seed_fields(prefix_pins=readers.prefix_pins)
                shell = replace(seed, replay=replace(replay, payload={"_pal_compaction": marker}))
                envelope = json.dumps(message_to_payload(shell), ensure_ascii=False, allow_nan=False, separators=(",", ":"))
                return _compact_messages(insert_pinned(successor, envelope, pins), read, conversation_ids, composer=self._range_composer)
            value = json.dumps(message_to_payload(seed), ensure_ascii=False, allow_nan=False, separators=(",", ":"))
            return _compact_messages(insert(successor, value), read, conversation_ids, composer=self._range_composer)
        return _compact_messages(result, read, conversation_ids, with_seed, composer=self._range_composer)

    def capture_frozen_source(self, whole: int, intra: int, suffix: str) -> NativeFrozenSource | None:
        if self._frozen_readers is None:
            return None
        # Live Python views may carry a facade-specific repr or object identity.
        # Only a borrowed token inside the selected native cut requires that view.
        borrowed = (*self._views.keys(), *self._round_views.keys(), *self._message_views.keys())
        replay = FrozenReplayFacts()
        aliases: dict[int, L1TurnIR] = {}
        if self._complete_source is None:
            receipt = self._native.capture_frozen_source(whole, intra, suffix, borrowed)
        else:
            receipt, draft, payloads, window, bindings = self._native.capture_mixed_source(whole, intra, suffix, borrowed)
            replay = FrozenReplayFacts(window, bindings)
            if draft is not None:
                _check("prepare frozen compact source", receipt[0], receipt[1])
                if not payloads or receipt[4] is not None:
                    raise L1TurnProtocolError("invalid pending compact source")
                digests: list[str] = []
                for payload in payloads:
                    if isinstance(payload, str):
                        messages: tuple[LLMMessageIR, ...] = (message_from_payload(json.loads(payload)),)
                    else:
                        index = payload[0]
                        if index in aliases or not 0 <= index < whole + bool(intra):
                            raise L1TurnProtocolError("invalid borrowed compact turn index")
                        turn = self._borrowed_frozen_turn(payload, whole)
                        aliases[index] = turn
                        messages = turn.messages
                    for message in messages:
                        digests.append(left_message_digest(message))
                receipt = self._complete_source(draft, tuple(digests))
            elif payloads:
                raise L1TurnProtocolError("unbound compact message payloads")
        code, diagnostic, stamp, summary, pin = receipt
        if self._complete_source is None and code == TableCode.UNSUPPORTED:
            return None  # Earlier native images admit only complete ASCII text prefixes.
        _check("capture frozen compact source", code, diagnostic)
        if pin is None or type(summary) is not bool or not suffix or not stamp.endswith(suffix) or len(stamp) != 64 + len(suffix):
            raise L1TurnProtocolError("invalid frozen compact source receipt")
        proof = NativeFrozenSpan(whole, intra, stamp, pin)
        read_refs = self._frozen_readers.refs
        compact_input = self._frozen_readers.compact_input
        archive = self._frozen_readers.archive
        archive_reference = self._frozen_readers.archive_reference
        return NativeFrozenSource(proof, summary, partial(_read_frozen_turn, self._frozen_readers.turn),
                                  partial(_read_compact_ids, self._frozen_readers.ids, "read frozen message identities"), replay, MappingProxyType(aliases),
                                  partial(_read_frozen_compact_refs, read_refs, pin) if read_refs is not None else None,
                                  partial(_project_compact_input, compact_input, self._compact_id_reader, self._range_composer, pin) if compact_input else None,
                                  partial(_read_frozen_archive, archive, pin) if archive else None,
                                  partial(_prepare_frozen_archive, archive_reference, pin) if archive_reference else None)

    def capture_diagnostic_right(self, whole: int, intra: int) -> NativeDiagnosticRight | None:
        if self._diagnostic_right_reader is None:
            return None
        code, detail, pin = self._native.capture_diagnostic_right(whole, intra)
        _check("capture diagnostic R", code, detail)
        if pin is None:
            raise L1TurnProtocolError("native diagnostic R pin missing")
        return NativeDiagnosticRight(pin, partial(_read_diagnostic_right, self._diagnostic_right_reader))

    def capture_frozen_span(self, whole: int, intra: int, stamp: str) -> NativeFrozenSpan | None:
        if not self._frozen_span:
            return None
        if (type(whole) is not int or type(intra) is not int or type(stamp) is not str or not stamp
                or not (0 <= whole < 2**64 and 0 <= intra < 2**64)):
            raise L1TurnProtocolError("invalid frozen span cut or stamp")
        code, diagnostic, pin = self._native.capture_frozen_span(whole, intra, stamp)
        _check("capture_frozen_span", code, diagnostic)
        if pin is None:
            raise L1TurnProtocolError("native frozen span receipt has no proof")
        return NativeFrozenSpan(whole, intra, stamp, pin)

    def validate_frozen_span(self, proof: NativeFrozenSpan) -> bool:
        if (not self._frozen_span or type(proof) is not NativeFrozenSpan
                or type(proof.whole) is not int or type(proof.intra) is not int
                or type(proof.stamp) is not str or not proof.stamp
                or not (0 <= proof.whole < 2**64 and 0 <= proof.intra < 2**64)):
            raise L1TurnProtocolError("native frozen span proof unavailable")
        code, diagnostic, same = self._native.validate_frozen_span(proof._pin, proof.whole, proof.intra, proof.stamp)
        _check("validate_frozen_span", code, diagnostic)
        if type(same) is not bool:
            raise L1TurnProtocolError("invalid native frozen span verdict")
        return same

    def prepare_native_submission(self, fence: SubmissionFence, ids: frozenset[str]) -> NativeSubmissionSelection | None:
        if self._submission is None:
            return None
        code, diagnostic, epoch, candidates = self._native.submission_candidates(fence[3], fence[4])
        _check("submission candidates", code, diagnostic)
        relevant = tuple(identity for identity in candidates if identity in ids)
        code, diagnostic, whole, intra, count, required, pin = self._native.prepare_submission(fence, relevant, epoch)
        _check("prepare submission", code, diagnostic)
        if pin is None or count < len(required):
            raise L1TurnProtocolError("invalid native submission receipt")
        messages = NativeSubmissionMessages(pin, count, partial(_read_submission, self._submission))
        return NativeSubmissionSelection(whole, intra, messages, frozenset(required))

    def validate_native_submission(self, proof: NativeSubmissionMessages, fence: SubmissionFence,
                                   whole: int, intra: int, ids: tuple[str, ...]) -> bool:
        if self._submission is None or min(whole, intra) < 0 or max(whole, intra) >= 2**64:
            return False
        code, diagnostic, valid = self._native.validate_submission(proof._pin, fence, whole, intra, ids)
        _check("validate submission", code, diagnostic)
        return valid

    def project_request_seed(self, turn_id: str, source: NativeHistoryBatch, head: NativeHistoryBatch) -> NativeHistoryBatch | None:
        if self._project_request_seed is None:
            return None
        if source.table_id != head.table_id:
            raise L1TurnProtocolError("continuity projections belong to different tables")
        receipt, raw = self._project_request_seed(turn_id, source.record_token, head.handle)
        code, detail, table, token, ids, wire, facts = receipt
        if code == TableCode.UNSUPPORTED:
            return None
        _check("project request seed", code, detail)
        if table != source.table_id or token != source.record_token or wire is None or raw is None or len(ids) != 1:
            raise L1TurnProtocolError("invalid native continuity projection receipt")
        return NativeHistoryBatch(table, token, ids, wire, NativeHistoryFacts(*facts,
            compact_scope_clean=self._compact_id_reader is not None), self._compact_id_reader, raw, self._range_composer)

    @property
    def supports_selected_seed(self) -> bool:
        return self._selected_seed is not None and self._control_seed_reader is not None

    def project_selected_request_seed(self, source_id: str, settled: NativeSettledHistory, cut: CutPosition,
                                      active: NativeHistoryBatch | None, tail_header: bool
                                      ) -> tuple[NativeHistoryBatch, Callable[[], LLMMessageIR]] | None:
        from pal.memory.continuity import standalone_continuity_id

        project, read = self._selected_seed, self._control_seed_reader
        if project is None or read is None:
            return None
        identity = settled.continuity_identity
        if identity is None or identity[1] != source_id or settled.selected_seed_facts is None:
            raise L1TurnProtocolError("selected continuity identity unavailable")
        if active is not None and settled.batches and active.table_id != settled.batches[0].table_id:
            raise L1TurnProtocolError("continuity projections belong to different tables")
        receipt, raw = project((settled.selected_seed_facts, source_id, cut.turn_count,
                                cut.intra_messages, active.handle if active is not None else None, tail_header))
        code, detail, table, token, ids, wire, facts = receipt
        if code == TableCode.UNSUPPORTED:
            return None
        _check("project selected request seed", code, detail)
        if (not settled.batches or table != settled.batches[0].table_id or token != identity[2]
                or wire is None or raw is None or ids != (standalone_continuity_id(source_id),)):
            raise L1TurnProtocolError("invalid selected continuity projection receipt")
        batch = NativeHistoryBatch(table, token, ids, wire, NativeHistoryFacts(*facts,
            compact_scope_clean=self._compact_id_reader is not None), self._compact_id_reader, raw, self._range_composer)

        def read_seed() -> LLMMessageIR:
            status, detail, payload = read(raw)
            _check("read detached request continuity", status, detail)
            message = message_from_payload(json.loads(payload))
            if message.message_id != batch.message_ids[0]:
                raise L1TurnProtocolError("detached request seed identity changed")
            return message

        return batch, read_seed

    def prepare_continuity_anchor(self, identity: tuple[str, str, int], visible: tuple[str, ...], *,
                                  references: bool) -> NativeContinuityAnchor | None:
        prepare = self._continuity_anchor
        if prepare is None:
            return None
        value, anchor = prepare((*identity, visible, references))
        code, detail, ticket, token, rollback, refs, canonical, count = value
        _check("prepare continuity anchor", code, detail)
        if not isinstance(anchor, str) or not anchor or type(token) is not int or token <= 0:
            if ticket:
                _check("abort invalid continuity anchor", *self._native.abort(ticket))
            raise L1TurnProtocolError("invalid native continuity anchor receipt")
        if not ticket:
            if token != identity[2] or rollback is not None or refs is not None or canonical or count:
                raise L1TurnProtocolError("invalid unchanged continuity anchor receipt")
            return NativeContinuityAnchor(anchor, token, None)
        if token == identity[2]:
            _check("abort invalid continuity anchor", *self._native.abort(ticket))
            raise L1TurnProtocolError("continuity anchor did not advance record token")
        mutation = self._tool_mutation_receipt("publish continuity anchor", value, rollback=False, references=references)
        return NativeContinuityAnchor(anchor, token, mutation)

    def select_native_history(self, input_id: str, *, preserve_scoped: bool = False) -> NativeSettledHistory | None:
        if self._selection is None or (preserve_scoped and not self._scoped_projection):
            return None
        cached = self._selected_scoped_cache if preserve_scoped else self._selected_cache
        known = cached[1] if cached is not None and cached[0] == input_id else 0
        continuity_identity = None
        identity = None
        seed_facts = None
        if self._selection_identity is not None:
            observation = self._selection_identity(input_id, known, preserve_scoped)
            if len(observation) == 3:
                receipt, identity, seed_facts = observation
            else:
                receipt, identity = observation
        else:
            receipt = (self._native.select_scoped_history(input_id, known) if preserve_scoped else self._native.select_history(input_id, known))
        if len(receipt) not in (5, 6):
            raise L1TurnProtocolError("invalid native history selection receipt")
        code, diagnostic, token, unchanged, rows = receipt[:5]
        series_wire = receipt[5] if len(receipt) == 6 else None
        if code == TableCode.UNSUPPORTED:
            if preserve_scoped:
                self._selected_scoped_cache = None
                self._control_projection_cache = None
            else:
                self._selected_cache = None
            return None  # explicit compatibility projection selected before request construction
        _check("select history", code, diagnostic)
        if identity is not None:
            continuity_identity = self._checked_summary_identity(identity)
        elif self._selection_identity is not None:
            raise L1TurnProtocolError("native history selection omitted summary identity")
        if self.supports_selected_seed and not unchanged and seed_facts is None:
            raise L1TurnProtocolError("native selection omitted detached seed facts")
        if unchanged:
            if cached is None or not known or token != known or rows or series_wire is not None:
                raise L1TurnProtocolError("invalid warm native selection receipt")
            value = cached[2]
            if self.supports_selected_seed and (value.selected_seed_facts is None or seed_facts is not None):
                raise L1TurnProtocolError("invalid warm detached seed receipt")
            if value.continuity_identity == continuity_identity:
                return value
            # Active record updates may change the seed without changing
            # the frozen settled series. Preserve its pins, replace only
            # the detached coherent observation.
            value = replace(value, continuity_identity=continuity_identity)
            if preserve_scoped:
                self._selected_scoped_cache = (input_id, token, value)
            else:
                self._selected_cache = (input_id, token, value)
            return value
        if not token:
            raise L1TurnProtocolError("native selection has no receipt identity")
        records = []
        read_turn = partial(_read_selected_turn, self._selection[0])
        read_message = partial(_read_selected_message, self._selection[1])
        for turn_id, projection, context, pin, tools, facts_index in rows:
            status, detail, table, record_token, ids, handle, facts = projection
            _check("selected projection", status, detail)
            status, detail, positions, results, coverage = context
            _check("selected visibility", status, detail)
            if handle is None or pin is None:
                raise L1TurnProtocolError("native selection has no immutable pin")
            batch = NativeHistoryBatch(table, record_token, ids, handle, NativeHistoryFacts(*facts, compact_scope_clean=self._compact_id_reader is not None), self._compact_id_reader, compose_ranges=self._range_composer)
            record_facts = ContextRecordFacts(positions, results, tuple(
                (owner, key, freeze_json_mapping(json.loads(proof))) for owner, key, proof in coverage))
            records.append(NativeSelectedTurn(turn_id, batch, record_facts, pin, read_turn,
                read_message, tools, facts_index))
        series = None
        if len(receipt) == 6:
            if series_wire is None:
                raise L1TurnProtocolError("native history selection omitted its series")
            handle, flags, count = series_wire
            series = NativeHistorySeries(tuple(record.batch for record in records), handle,
                NativeHistoryFacts(*flags, compact_scope_clean=self._compact_id_reader is not None), count)
        value = NativeSettledHistory(tuple(records), series, preserve_scoped, continuity_identity, seed_facts)
        if preserve_scoped:
            self._selected_scoped_cache = (input_id, token, value)
        else:
            self._selected_cache = (input_id, token, value)
        return value

    def select_native_control_history(self) -> tuple[NativeSettledHistory, bool, bool] | None:
        if not self._control_selection:
            return None
        selected = self.select_native_history("")
        if selected is None:
            return None
        cached = self._selected_cache
        if cached is None or cached[0] or cached[2] is not selected:
            raise L1TurnProtocolError("native control selection identity lost")
        code, diagnostic, handoff, unbound_opaque = self._native.control_selection(cached[1])
        if code == TableCode.UNSUPPORTED:
            return None  # exact control projection differs from ordinary settled view
        _check("control history selection", code, diagnostic)
        if type(handoff) is not bool or type(unbound_opaque) is not bool:
            raise L1TurnProtocolError("invalid control selection facts")
        return selected, handoff, unbound_opaque

    @property
    def supports_native_control_projection(self) -> bool:
        return (self._control_selection and self._scoped_projection
                and self._control_projection is not None and self._control_seed_reader is not None)

    def select_native_control_projection(self, cut: CutPosition) -> NativeControlHistory | None:
        if not self.supports_native_control_projection:
            return None
        selected = self.select_native_history("", preserve_scoped=True)
        if selected is None:
            self._control_projection_cache = None
            return None
        cached = self._selected_scoped_cache
        if cached is None or cached[0] or cached[2] is not selected:
            raise L1TurnProtocolError("native preserved control selection identity lost")
        project = self._control_projection
        reader = self._control_seed_reader
        assert project is not None and reader is not None
        response = project(cached[1], cut.turn_count, cut.intra_messages)
        if len(response) not in (5, 6):
            raise L1TurnProtocolError("invalid native control projection receipt")
        code, diagnostic, handoff, unbound_opaque, seed = response[:5]
        adjustment = response[5] if len(response) == 6 else None
        if code == TableCode.UNSUPPORTED:
            self._control_projection_cache = None
            return None
        _check("preserved control projection", code, diagnostic)
        if type(handoff) is not bool or type(unbound_opaque) is not bool or (seed is not None and adjustment is not None):
            raise L1TurnProtocolError("invalid preserved control evidence")
        previous = self._control_projection_cache
        if previous is not None and previous[:2] == (cached[1], cut):
            return previous[2]

        def remember(history: NativeControlHistory) -> NativeControlHistory:
            self._control_projection_cache = (cached[1], cut, history)
            return history

        def read_detached(raw) -> LLMMessageIR:
            status, detail, payload = reader(raw)
            _check("read detached control continuity", status, detail)
            return message_from_payload(json.loads(payload))

        if adjustment is not None:
            batch_index, offset, inserted, receipt, raw, series, summary, count = adjustment
            code, detail, table, token, ids, wire, facts = receipt
            _check("adjusted control batch", code, detail)
            if (type(batch_index) is not int or not 0 <= batch_index < len(selected.batches)
                    or type(offset) is not int or type(inserted) is not bool or selected.series is None
                    or wire is None or raw is None or series is None):
                raise L1TurnProtocolError("invalid native control adjustment")
            old = selected.batches[batch_index]
            within = offset - sum(len(item.message_ids) for item in selected.batches[:batch_index])
            ids = tuple(ids)
            if (table != old.table_id or token != old.record_token
                    or not 0 <= within < len(ids) or count != selected.series.message_count + int(inserted)
                    or (ids[:within] + ids[within + 1:] != old.message_ids if inserted else ids != old.message_ids)):
                raise L1TurnProtocolError("native control adjustment extent changed")
            identity = ids[within]
            batch = NativeHistoryBatch(table, token, ids, wire, NativeHistoryFacts(*facts,
                compact_scope_clean=self._compact_id_reader is not None),
                self._compact_id_reader, compose_ranges=self._range_composer)
            batches = (*selected.batches[:batch_index], batch, *selected.batches[batch_index + 1:])
            sealed = NativeHistorySeries(batches, series, NativeHistoryFacts(*summary,
                compact_scope_clean=self._compact_id_reader is not None), count)

            def read_adjusted() -> tuple[LLMMessageIR, ...]:
                message = read_detached(raw)
                original = selected.projected_left()
                if message.message_id != identity or not 0 <= offset <= len(original):
                    raise L1TurnProtocolError("detached control adjustment identity changed")
                if inserted:
                    return (*original[:offset], message, *original[offset:])
                if offset >= len(original) or original[offset].message_id != identity:
                    raise L1TurnProtocolError("detached control anchor changed")
                return (*original[:offset], message, *original[offset + 1:])

            return remember(NativeControlHistory(batches, sealed, read_adjusted, handoff, unbound_opaque))

        if seed is None:
            return remember(NativeControlHistory(selected.batches, selected.series, selected.projected_left,
                                                 handoff, unbound_opaque))
        receipt, raw = seed
        code, detail, table, token, ids, wire, facts = receipt
        _check("control continuity projection", code, detail)
        if (not selected.batches or table != selected.batches[0].table_id or not token
                or wire is None or raw is None or len(ids) != 1):
            raise L1TurnProtocolError("invalid native control seed receipt")
        batch = NativeHistoryBatch(table, token, ids, wire, NativeHistoryFacts(*facts,
            compact_scope_clean=self._compact_id_reader is not None),
            self._compact_id_reader, raw, self._range_composer)

        def read_left() -> tuple[LLMMessageIR, ...]:
            message = read_detached(raw)
            if message.message_id != batch.message_ids[0]:
                raise L1TurnProtocolError("detached control seed identity changed")
            return selected.projected_left(message)

        return remember(NativeControlHistory((batch, *selected.batches), selected.series, read_left,
                                             handoff, unbound_opaque))

    def restored_cut_extent(self, position: int, include_boundary: bool) -> tuple[int, int]:
        code, diagnostic, total, count = self._native.restored_cut_extent(position, include_boundary)
        _check("restored cut extent", code, diagnostic)
        return total, count

    @staticmethod
    def _cold_root_value(raw: Any) -> Any:
        # Legacy identity coercion is value conversion only. The native
        # candidate owner decides whether the root and saved extent are valid.
        payload = thaw_json(raw)
        if isinstance(payload, dict):
            if "incarnation" in payload:
                payload["incarnation"] = str(payload["incarnation"] or "").strip()
            cut = payload.get("cut")
            if isinstance(cut, dict) and "cut_id" in cut:
                cut["cut_id"] = str(cut["cut_id"] or "").strip()
            abandoned = payload.get("abandoned_run")
            if isinstance(abandoned, dict) and "run_id" in abandoned:
                abandoned["run_id"] = str(abandoned["run_id"] or "").strip()
        return payload

    def prepare_restored_root(self, original: list[Mapping[str, Any]], raw: Any) -> StampTuple:
        # The explicitly separate cold compatibility reader still supplies
        # just the requested saved prefix.
        payload = self._cold_root_value(raw)
        frozen = 0
        if isinstance(payload, dict):
            cut = payload.get("cut")
            if isinstance(cut, dict):
                whole, intra = cut.get("turn_count"), cut.get("intra_messages")
                if type(whole) is int and type(intra) is int and whole >= 0 and intra >= 0:
                    frozen = whole + bool(intra)
        payloads = tuple(json.dumps(thaw_json(record), ensure_ascii=False, allow_nan=False, separators=(",", ":"))
                         for record in original[:frozen])
        code, diagnostic, restored = self._native.prepare_restored_root(
            payloads, json.dumps(payload, ensure_ascii=False, allow_nan=False, separators=(",", ":")))
        if code in (TableCode.SCHEMA, TableCode.INVALID, TableCode.SYNTAX):
            raise ValueError(diagnostic)
        _check("prepare restored root", code, diagnostic)
        if restored is None:
            raise L1TurnProtocolError("native restore omitted its prepared owner stamp")
        return restored

    @staticmethod
    def _checkpoint_refs(raw_refs: str) -> tuple[ResultSnapshotRef, ...]:
        references: dict[str, ResultSnapshotRef] = {}
        for item in json.loads(raw_refs):
            ref = ResultSnapshotRef.from_dict(item)
            references[ref.snapshot_id] = ref
        return tuple(references.values())

    @staticmethod
    def _checkpoint_receipt(receipt: tuple[int, str, int, tuple[tuple[str, int], ...], object, str],
                            reader: Callable[[object], bytes] | None) -> NativeHistoryCapture:
        code, diagnostic, table, keys, payload, raw_refs = receipt
        _check("checkpoint", code, diagnostic)
        # Only detached reference metadata crosses to the existing result
        # snapshot owner. The changed turn bytes are opaque to Python.
        if payload is None or reader is None or isinstance(payload, bytes):
            raise L1TurnProtocolError("native checkpoint omitted its payload pin")
        return NativeHistoryCapture((table, keys), NativeCheckpointPayload(payload, reader), NativeTurnTable._checkpoint_refs(raw_refs))

    def checkpoint_native(self, prior: HistoryCursor) -> NativeHistoryCapture:
        return self._checkpoint_receipt(self._native.checkpoint(prior), self._checkpoint_payload_reader)

    @staticmethod
    def _read_reset_recovery(reader: Callable[[object], tuple[int, str, int, tuple[tuple[str, int], ...], object, str]],
                             payload_reader: Callable[[object], bytes] | None, pin: object) -> NativeHistoryCapture:
        return NativeTurnTable._checkpoint_receipt(reader(pin), payload_reader)

    def checkpoint_reset_archive(self, request: tuple[str, str, str]) -> NativeResetArchiveCapture:
        (status, detail, raw_refs, pin), (code, diagnostic, raw_legacy, prepared) = self._native.checkpoint_reset_archive(request)
        _check("reset recovery capture", status, detail)
        if pin is None or self._reset_recovery_reader is None:
            raise L1TurnProtocolError("native reset recovery capture omitted its pin")
        capture = NativeResetRecovery(self._checkpoint_refs(raw_refs),
                                      partial(self._read_reset_recovery, self._reset_recovery_reader, self._checkpoint_payload_reader, pin))
        legacy = None
        if code == TableCode.OK:
            if raw_legacy:
                try:
                    decoded = json.loads(raw_legacy)
                except (ValueError, TypeError):
                    decoded = None
                if prepared is not None or not isinstance(decoded, list) or not all(_archive_row(row) for row in decoded):
                    code, diagnostic = TableCode.INVALID, "invalid native reset archive legacy receipt"
                else:
                    legacy = decoded
            elif prepared is None:
                code, diagnostic = TableCode.INVALID, "native reset archive omitted preparation"
        if code != TableCode.OK:
            prepared, legacy = None, None
        return NativeResetArchiveCapture(capture, NativeResetArchive(code, diagnostic, prepared, legacy), request[1])

    def checkpoint_archive(self, prior: HistoryCursor, identities_only: bool) -> NativeArchiveCapture | None:
        if not self._archive_checkpoint:
            return None
        receipt, (code, diagnostic, raw_rows, raw_ids, raw_index, projected, reused, cache_hit) = self._native.checkpoint_archive(prior, identities_only)
        capture = self._checkpoint_receipt(receipt, self._checkpoint_payload_reader)
        rows = None
        compact_ids = None
        identity_rows = None
        if code == TableCode.OK:
            try:
                decoded = json.loads(raw_index if identities_only else raw_rows)
            except (ValueError, TypeError):
                decoded = None
            valid = (isinstance(raw_ids, tuple) and all(isinstance(item, str) for item in raw_ids)
                     and len(set(raw_ids)) == len(raw_ids) and isinstance(decoded, list)
                     and type(projected) is int and type(reused) is int and projected >= 0 and reused >= 0
                     and type(cache_hit) is bool and (not cache_hit or projected == 0))
            if valid and identities_only:
                valid = (raw_rows == "" and all(isinstance(row, list) and len(row) == 2
                           and isinstance(row[0], str) for row in decoded)
                         and len({row[0] for row in decoded}) == len(decoded)
                         and projected + reused == len(capture.cursor[1]))
            elif valid:
                valid = raw_index == "" and projected == reused == 0 and not cache_hit and all(_archive_row(row) for row in decoded)
            if not valid:
                code, diagnostic = TableCode.INVALID, "invalid native archive checkpoint receipt"
            else:
                compact_ids = frozenset(raw_ids)
                if identities_only:
                    identity_rows = tuple((row[0], row[1]) for row in decoded)
                else:
                    rows = decoded
        return NativeArchiveCapture(capture, NativeArchiveRows(code, diagnostic, rows, compact_ids,
                                                               identity_rows, identities_only,
                                                               projected if code == TableCode.OK else 0,
                                                               reused if code == TableCode.OK else 0,
                                                               cache_hit if code == TableCode.OK else False))

    def prefix_contains_turn(self, turn_id: str, cut: CutPosition) -> bool:
        if self._prefix_contains is None:
            total, whole = self.id_range(0, cut.turn_count)
            if cut.intra_messages and cut.turn_count >= total:
                raise L1TurnProtocolError("intra-turn cut outside history")
            if turn_id in whole:
                return True
            if not cut.intra_messages or self.identity_at(cut.turn_count) != turn_id:
                return False
            return self.read_boundary(turn_id, cut.intra_messages, prefix=True) is not None
        code, diagnostic, covered = self._prefix_contains(turn_id, cut.turn_count, cut.intra_messages)
        _check("prefix contains turn", code, diagnostic)
        return covered

    def identity_at(self, position: int) -> str | None:
        if not 0 <= position < 2**64:
            return None
        if not self._record_action:
            ids = self.ids()
            return ids[position] if position < len(ids) else None
        code, diagnostic, identity = self._native.identity_at(position)
        if code == TableCode.MISSING:
            return None
        _check("identity_at", code, diagnostic)
        if not identity:
            raise L1TurnProtocolError("missing native turn identity")
        return identity

    def is_active(self, turn_id: str) -> bool:
        if not self._record_action:
            value = self.get(turn_id)
            return value is not None and value.state == L1TurnState.ACTIVE
        code, diagnostic, active = self._native.is_active(turn_id)
        _check("is_active", code, diagnostic)
        return active

    def _capture_snapshot_references(self) -> InitialSnapshotReferences:
        code, detail, epoch, rows = self._native.initial_snapshot_references()
        _check("initial snapshot references", code, detail)
        successors = []
        for row in rows:
            if isinstance(row, str):
                turn = self.get(row)
                if turn is None:
                    raise L1TurnProtocolError("legacy snapshot reference turn disappeared")
                refs = turn_snapshot_refs(turn)
                facts = NativeHistoryReferenceFacts(refs, False, len(refs), _read_portable_snapshot_refs)
                successors.append((row, facts))
            else:
                turn_id, pin, canonical, count = row
                if pin is None or canonical is not True or type(count) is not int or count <= 0:
                    raise L1TurnProtocolError("invalid initial snapshot reference receipt")
                facts = NativeHistoryReferenceFacts(pin, True, count, self._read_tool_reference_facts)
                successors.append((turn_id, facts))

        def check_current() -> None:
            _check("bind snapshot references", *self._native.check_snapshot_epoch(epoch))

        return InitialSnapshotReferences(NativeHistoryReplacementFacts(tuple(successors), ()), check_current)

    def conversation_membership(self, keys: ConversationKeys) -> bytes:
        if not self._conversation_membership:
            return portable_conversation_membership(keys, self.get)
        code, diagnostic, present = self._native.conversation_membership(keys)
        _check("conversation membership", code, diagnostic)
        if len(present) != sum(1 + len(ids) for _, ids in keys) or present.count(0) + present.count(1) != len(present):
            raise L1TurnProtocolError("invalid conversation membership receipt")
        return present

    def contains_message(self, turn_id: str, identity: str) -> bool:
        if not self._record_action:
            return self.message(turn_id, identity) is not None
        code, diagnostic, contained = self._native.contains_message(turn_id, identity)
        _check("contains_message", code, diagnostic)
        return contained

    def id_range(self, start: int, stop: int | None) -> tuple[int, tuple[str, ...]]:
        if not self._boundary_read:
            ids = self.ids()
            return len(ids), ids[start:stop]
        code, diagnostic, total, ids = self._native.index_range(slice(start, stop))
        _check("turn index range", code, diagnostic)
        return total, ids

    def ids(self) -> tuple[str, ...]:
        code, diagnostic, keys = self._native.index()
        _check("index", code, diagnostic)
        return tuple(key for key, _ in keys)

    def read_boundary(self, turn_id: str, count: int, *, prefix: bool) -> L1TurnIR | None:
        if not self._boundary_read:
            return boundary_slice(self.get(turn_id), count, prefix=prefix)
        code, diagnostic, token = self._native.lookup(turn_id)
        _check("boundary lookup", code, diagnostic)
        view = self._views.get(token)
        if view is not None:
            return boundary_slice(view, count, prefix=prefix)
        code, diagnostic, payload = self._native.read_boundary(turn_id, token, count, prefix)
        _check("read boundary", code, diagnostic)
        return _decode(payload) if payload is not None else None

    def summary_identity(self) -> tuple[str, str, int]:
        return self._checked_summary_identity(self._native.summary_identity())

    @staticmethod
    def _checked_summary_identity(receipt: tuple[int, str, str, str, int]) -> tuple[str, str, int]:
        code, diagnostic, turn, source, token = receipt
        _check("summary identity", code, diagnostic)
        if (bool(turn) != bool(token) or source and not turn):
            raise L1TurnProtocolError("invalid native summary identity receipt")
        return turn, source, token

    @staticmethod
    def _summary_view(row: SummaryPresentationRow) -> Continuity:
        from pal.llm.ir import ReplayEnvelope, WireShape

        code, diagnostic, source, rendered, standalone, metadata, anchor, replay = row
        _check("summary presentation", code, diagnostic)
        if not source.strip():
            raise ValueError("message_id must be non-empty")
        if not metadata or not anchor or (not replay and not standalone):
            raise L1TurnProtocolError("incomplete native summary presentation")
        payload = json.loads(metadata)
        if not isinstance(payload, dict):
            raise L1TurnProtocolError("invalid native summary metadata")
        window = None
        if replay:
            raw = json.loads(replay)
            if not isinstance(raw, dict):
                raise L1TurnProtocolError("invalid native summary replay presentation")
            replay_value = ReplayEnvelope(
                wire_shape=WireShape(str(raw.get("wire_shape") or "")),
                endpoint_id=str(raw.get("endpoint_id") or ""),
                model_id=str(raw.get("model_id") or ""),
                payload=dict(raw.get("payload") or {}),
                source_payload=raw.get("source_payload"),
            )
            if "_pal_compaction" in replay_value.payload:
                if rendered or standalone:
                    raise L1TurnProtocolError("invalid native summary replay presentation")
                window = replay_value
        if window is None and not standalone:
            raise L1TurnProtocolError("missing native text continuity presentation")
        return Continuity.from_rendered(source, rendered, standalone, payload, json.loads(anchor), window)

    def summary_presentation(self, identity: tuple[str, str, int]) -> Continuity:
        view = self._summary_view(self._native.read_summary(*identity))
        if view.source_id != identity[1]:
            raise L1TurnProtocolError("native summary presentation reused a foreign identity")
        return view

    def get(self, turn_id: str) -> L1TurnIR | None:
        code, diagnostic, token = self._native.lookup(turn_id)
        if code == TableCode.MISSING:
            return None
        _check("lookup", code, diagnostic)
        view = self._views.get(token)
        if view is None:
            code, diagnostic, draft = self._native.read_round(turn_id, token)
            _check("read_round", code, diagnostic)
            if draft is None:
                code, diagnostic, payload = self._native.read(turn_id, token)
                _check("read", code, diagnostic)
                view = _decode(payload)
            else:
                base_token, revision, prefix_count, _, payload = draft
                old_view = self._round_views.get(base_token)
                if old_view is not None:
                    prefix = old_view.messages[:-1]
                    metadata, state = old_view.metadata, old_view.state
                else:
                    base = self._views.get(base_token)
                    if base is None:
                        code, diagnostic, base_payload = self._native.read_base(turn_id, base_token)
                        _check("read_base", code, diagnostic)
                        base = _decode(base_payload)
                        self._views[base_token] = base
                    prefix = base.messages[:prefix_count]
                    metadata, state = base.metadata, base.state
                message = self._draft_message(token, payload)
                view = L1TurnIR(turn_id, (*prefix, message), state, revision, metadata)
                self._round_views[base_token] = view
            self._views[token] = view
        return view

    def _draft_message(self, token: int, payload: str) -> LLMMessageIR:
        message = self._message_views.get(token)
        if message is None:
            message = message_from_payload(json.loads(payload))
            self._message_views[token] = message
        return message

    def _tool_mutation_receipt(self, operation: str, value: tuple[int, str, int, int, object | None, object | None, bool, int],
                               *, rollback: bool, references: bool) -> NativeToolMutation:
        code, diagnostic, ticket, token, pin, reference_pin, canonical, count = value
        _check(operation, code, diagnostic)
        if ticket <= 0:
            raise L1TurnProtocolError("invalid native tool mutation ticket")

        def abort() -> None:
            _check("abort", *self._native.abort(ticket))

        try:
            if token <= 0 or (pin is not None) != rollback:
                raise L1TurnProtocolError("invalid native tool mutation receipt")
            if (reference_pin is not None) != references or type(canonical) is not bool or type(count) is not int or count < 0:
                raise L1TurnProtocolError("invalid native tool reference facts")
            if reference_pin is None and (canonical or count):
                raise L1TurnProtocolError("unexpected native tool reference facts")
            refs = NativeHistoryReferenceFacts(reference_pin, canonical, count, self._read_tool_reference_facts) if reference_pin is not None else None
        except BaseException:
            abort()
            raise

        def publish() -> None:
            _check(operation, *self._native.publish(ticket))
            self._active_record_cache = None

        return NativeToolMutation(TurnReservation(publish, abort), refs, pin)

    def _read_tool_reference_facts(self, pin: object) -> tuple[ResultSnapshotRef, ...]:
        reader = self._tool_reference_reader
        if reader is None:
            raise L1TurnProtocolError("native tool reference reader unavailable")
        code, diagnostic, payload = reader(pin)
        _check("read_tool_references", code, diagnostic)
        return tuple({ref.snapshot_id: ref for ref in (
            ResultSnapshotRef.from_dict(item) for item in json.loads(payload))}.values())

    def prepare_opening(self, turn_id: str, request: OpeningInput, *, references: bool, effort: OpeningEffortPolicy | None = None) -> NativeContextReceipt | None:
        if not self._opening or (effort is not None and self.effort_reader is None):
            return None
        # Replays ignore newly supplied metadata and body. A registered input
        # must still prove its event identity at the table, including on replay.
        code, diagnostic, active = self._native.is_active(turn_id)
        _check("opening lookup", code, diagnostic)
        if effort is not None and request.effort_update is not None:
            raise ValueError("opening effort must have a single authority")
        update: str | OpeningEffortPolicy = ""
        if not active:
            if effort is not None:
                update = effort
            elif request.effort_update is not None:
                update = _metadata_payload(request.effort_update)
        if self._registered_opening and request.registered_body is not None:
            if request.user_text or request.user_message is not None:
                raise ValueError("registered opening must own the only input body")
            metadata = "{}" if active else _metadata_payload(request.metadata)
            receipt = self._native.prepare_opening(turn_id, (metadata, request.registered_body.handle,
                request.conversation_timestamp is not None, update), references)
            return self._context_receipt("prepare_opening", receipt, references)
        if active:
            return NativeContextReceipt(None)
        message = request.authored_message()
        body: str | tuple[str, str, str, str] | None = None
        if message is not None:
            if request.user_text:
                raise ValueError("provide user_message or user_text, not both")
            part = _plain_user_text(message)
            body = ((message.message_id, part.text, _metadata_payload(message.metadata), message.semantic_kind)
                    if part is not None else _encode_message(message))
        elif request.user_text:
            body = (str(uuid4()), request.user_text, "{}", "user_request")
        receipt = self._native.prepare_opening(turn_id, (_metadata_payload(request.metadata), body, request.conversation_timestamp, update), references)
        return self._context_receipt("prepare_opening", receipt, references)

    def prepare_context(self, turn_id: str, request: ContextAppend | InterjectionAppend, *, references: bool) -> NativeContextReceipt | None:
        if isinstance(request, InterjectionAppend):
            if not self._interjection:
                return None
            try:
                members = tuple(_interjection_member(message, stamp) for message, stamp in request.members)
            except (L1TurnProtocolError, TypeError, ValueError, OverflowError) as error:
                raise InterjectionRejectedError("schema", "invalid interjection member") from error
            wire: InterjectionWire = (members, request.track_sources, request.timestamp)
            if request.prefix is not None:
                wire = (members, request.track_sources, request.timestamp, request.prefix.handle, request.prefix.count)
            receipt = self._native.prepare_interjection(turn_id, wire, references)
            try:
                return self._context_receipt("prepare_interjection", receipt, references)
            except NativeTurnTableError as error:
                kind = "schema"
                if error.code in (TableCode.MISSING, TableCode.STALE, TableCode.WRONG_TICKET):
                    kind = "stale"
                elif error.code in (TableCode.EXHAUSTED, TableCode.LIMIT, TableCode.WRONG_OWNER):
                    kind = "unavailable"
                raise InterjectionRejectedError(kind, str(error)) from error
        keep_state = request.kind is ContextAppendKind.PROMPT_KEEP_STATE
        if not self._context_mutation or (keep_state and not self._scoped_prompt):
            return None
        if keep_state and request.metadata is not None:
            raise L1TurnProtocolError("unexpected authored prompt state")
        if request.expected_revision is not None and not 0 <= request.expected_revision < 2**64:
            raise L1TurnProtocolError("context source snapshot changed")
        payloads = []
        for message in request.messages:
            payload = json.dumps(message_to_payload(message), separators=(",", ":"), allow_nan=False)
            if message_from_payload(json.loads(payload)) != message:
                raise L1TurnProtocolError("context message is not a lossless canonical IR value")
            payloads.append(payload)
        metadata = "" if keep_state else json.dumps(thaw_json(request.metadata), separators=(",", ":"), allow_nan=False)
        if request.metadata is not None and freeze_json_mapping(json.loads(metadata)) != freeze_json_mapping(request.metadata):
            raise L1TurnProtocolError("context metadata is not a lossless canonical IR value")
        receipt = self._native.prepare_context(
            turn_id, (int(request.kind), tuple(payloads), request.expected_revision, request.coverage_namespace,
                      metadata, request.timestamp), references)
        return self._context_receipt("prepare_context", receipt, references)

    def prepare_tool_contexts(self, turn_id: str, pin: NativeIRPin, groups: tuple[tuple[ToolContextMessageIR, ...], ...],
                              *, references: bool) -> NativeContextReceipt | None:
        if not self._tool_context:
            return None
        if type(pin) is not NativeIRPin or pin.kind is not NativeIRPinKind.RESPONSE:
            raise L1TurnProtocolError("tool context requires exact native response pin")
        payloads = []
        for group in groups:
            bodies = []
            for context in group:
                if not isinstance(context, ToolContextMessageIR):
                    raise L1TurnProtocolError("invalid authored tool context contract")
                metadata = json.dumps(thaw_json(context.metadata), separators=(",", ":"), allow_nan=False)
                if freeze_json_mapping(json.loads(metadata)) != context.metadata:
                    raise L1TurnProtocolError("tool context metadata is not a lossless canonical IR value")
                bodies.append((context.content, context.semantic_kind, metadata, context.artifact_ids))
            payloads.append(tuple(bodies))
        receipt = self._native.prepare_tool_contexts(turn_id, (pin.handle, tuple(payloads)), references)
        return self._context_receipt("prepare_tool_contexts", receipt, references)

    def _context_receipt(self, operation: str, receipt: tuple[int, str, int, int, bool, object | None, bool, int],
                         references: bool) -> NativeContextReceipt:
        code, diagnostic, ticket, token, changed, pin, canonical, count = receipt
        _check(operation, code, diagnostic)
        if not changed:
            if ticket or token <= 0 or pin is not None or canonical or count:
                raise L1TurnProtocolError("invalid unchanged context receipt")
            return NativeContextReceipt(None)
        return NativeContextReceipt(self._tool_mutation_receipt(
            operation, (code, diagnostic, ticket, token, None, pin, canonical, count),
            rollback=False, references=references))

    def prepare_prompt_plan(self, turn_id: str, request: PromptPlanRequest, *, references: bool) -> NativePromptPlanReceipt | None:
        if not self._prompt_plan:
            return None
        # A warm epoch already owns these instructions. Never serialize the
        # previously materialized compatibility preamble back to its owner.
        pinned = self.frozen_preamble(request.epoch) if request.epoch else None
        stable: str | tuple[str, int, int]
        if pinned is not None:
            stable = ""
        elif (isinstance(request.stable, LegacyStableInstructions) and self.read_legacy_prefix is not None
              and request.stable.owner() is self.read_legacy_prefix):
            stable = request.stable.key
        else:
            stable = encode_stable(request.stable)
        settled_pins: tuple[object, ...] = ()
        portable_evidence: tuple[str, ...] = ()
        if request.checklist is not None:
            if isinstance(request.settled, NativeSettledHistory):
                settled_pins = request.settled.context_evidence_pins()
            else:
                portable_evidence = tuple(_encode_message(message) for turn in request.settled
                    for message in projected_messages(turn, settled=True))
        code, diagnostic, value, frozen_payload = self._native.prepare_prompt_plan(
            turn_id, (request.boundary, request.epoch, stable, tuple(encode_candidate(item, native_text_digest=self._native_text_context_digest) for item in request.candidates),
                      encode_checklist(request.checklist), settled_pins, portable_evidence), references)
        if code == TableCode.PLAN:
            raise ValueError(diagnostic)
        _check("prepare_prompt_plan", code, diagnostic)
        receipt = self._context_receipt("prepare_prompt_plan", value, references)
        try:
            if request.epoch:
                if frozen_payload:
                    raise L1TurnProtocolError("unexpected frozen epoch compatibility payload")
                frozen = None
            else:
                if not frozen_payload:
                    raise L1TurnProtocolError("missing frozen prompt payload")
                frozen = tuple(message_from_payload(item) for item in json.loads(frozen_payload))
            return NativePromptPlanReceipt(receipt.mutation, frozen)
        except BaseException:
            if receipt.mutation is not None:
                with receipt.mutation.reservation:
                    pass
            raise

    def _record_receipt(self, operation: str, value: RecordReceiptWire, *, rollback: bool,
                        references: bool) -> NativeRecordReceipt:
        code, diagnostic, ticket, token, changed, pin, reference_pin, canonical, count = value
        _check(operation, code, diagnostic)
        if not changed:
            if ticket or token < 0 or pin is not None or reference_pin is not None or canonical or count or rollback:
                raise L1TurnProtocolError("invalid unchanged native record receipt")
            return NativeRecordReceipt(None)
        return NativeRecordReceipt(self._tool_mutation_receipt(
            operation, (code, diagnostic, ticket, token, pin, reference_pin, canonical, count),
            rollback=rollback, references=references))

    def prepare_record_action(self, turn_id: str, action: RecordAction, *, references: bool) -> NativeRecordReceipt | None:
        if not self._record_action:
            return None
        rollback = False
        wire: RecordActionWire
        if isinstance(action, RecordDiscard):
            wire = (1, action.message_id, action.if_present)
        elif isinstance(action, ConversationReply):
            wire = (2, action.text, action.timestamp, action.partial)
        else:
            # A payload-only compatibility build has no shape images.
            # Select that old incomplete-closing route before admission;
            # a native repair refusal never retries through Python.
            if action.kind is not L1CloseKind.SETTLE and not self._replay_repair_root:
                return None
            if not 0 <= action.keep_prefix < 2**64:
                raise L1TurnProtocolError("invalid native close prefix")
            rollback = action.capture_rollback
            try:
                payloads = tuple(_encode_message(message) for message in action.contexts)
            except ValueError as exc:
                raise L1TurnProtocolError("closure context is not canonical IR") from exc
            wire = (3, int(action.kind), action.keep_prefix, action.reason, self._replay_repair_root,
                    payloads, action.filter_committed, rollback)
        receipt = self._record_receipt("prepare_record_action", self._native.prepare_record_action(turn_id, wire, references),
            rollback=rollback, references=references)
        if isinstance(action, CloseRecord) and receipt.mutation is None:
            raise L1TurnProtocolError("native close did not publish a terminal candidate")
        return receipt

    def prepare_record_rollback(self, publication: NativeRecordPublication, *, references: bool) -> NativeToolMutation:
        if not self._record_action or publication.rollback is None:
            raise L1TurnProtocolError("native record rollback proof missing")
        receipt = self._record_receipt("prepare_record_rollback",
            self._native.prepare_record_rollback(publication.turn_id, publication.rollback, references),
            rollback=False, references=references)
        if receipt.mutation is None:
            raise L1TurnProtocolError("native record rollback did not prepare a candidate")
        return receipt.mutation

    def prepare_tool_result(self, turn_id: str, result: ToolResultIR, timestamp: str,
                            *, rollback: bool, references: bool, hint: ToolSuccessHint | None = None) -> NativeToolMutation | None:
        if self._tool_reference_reader is None:
            return None
        if hint is not None and not self._tool_hint:
            current = self.get(turn_id)
            if current is None:
                raise L1TurnProtocolError("unknown L1 turn for tool hint")
            result = apply_tool_success_hint(current, result, hint, self.has_successful_tool)
            hint = None
        if self._typed_tool_result:
            value = self._native.prepare_typed_tool_result(turn_id, str(uuid4()), _typed_tool_result_wire(result, hint),
                timestamp, rollback, references)
            return self._tool_mutation_receipt("prepare_tool_result", value, rollback=rollback, references=references)
        # Explicit older-image admission. Never retry a typed owner refusal.
        payload = json.dumps(part_to_payload(result), separators=(",", ":"), allow_nan=False)
        if part_from_payload(json.loads(payload)) != result:
            raise L1TurnProtocolError("tool result is not a lossless canonical IR value")
        if hint is None:
            value = self._native.prepare_tool_result(turn_id, str(uuid4()), payload, timestamp, rollback, references)
        else:
            value = self._native.prepare_hinted_tool_result(turn_id, str(uuid4()), payload, timestamp,
                (hint.alias, hint.body), rollback, references)
        return self._tool_mutation_receipt("prepare_tool_result", value, rollback=rollback, references=references)

    def prepare_tool_rollback(self, publication: NativeToolPublication, *, references: bool) -> NativeToolMutation:
        if self._tool_reference_reader is None or publication.rollback is None:
            raise L1TurnProtocolError("native tool rollback proof missing")
        value = self._native.prepare_tool_rollback(publication.turn_id, publication.call_id, publication.rollback, references)
        return self._tool_mutation_receipt("prepare_tool_rollback", value, rollback=False, references=references)

    def stream_native_delta(self, turn_id: str, delta: NativeAssistantDelta, timestamp: str, *, owned_stamp: bool = False) -> bool:
        if owned_stamp and not self.conversation_stamps_owned:
            raise L1TurnProtocolError("native conversation stamp owner not selected")
        if not self._delta_pin:
            return False
        stream = self._native.stream_delta_owned if owned_stamp else self._native.stream_delta
        code, diagnostic, token = stream(turn_id, delta.source.message_id, delta.sequence, delta.pin.handle, timestamp)
        _check("stream_delta", code, diagnostic)
        self._active_record_cache = None
        if token <= 0:
            raise L1TurnProtocolError("invalid native delta stream token")
        return True

    def stream_native_response(self, turn_id: str, message: LLMMessageIR, provisional: bool, timestamp: str, *, owned_stamp: bool = False) -> bool:
        if owned_stamp and not self.conversation_stamps_owned:
            raise L1TurnProtocolError("native conversation stamp owner not selected")
        pin = message.native_response_pin
        if not self._response_pin or pin is None:
            return False
        stream = self._native.stream_response_owned if owned_stamp else self._native.stream_response
        code, diagnostic, token = stream(turn_id, pin.handle, provisional, timestamp)
        _check("stream_response", code, diagnostic)
        self._active_record_cache = None
        if token <= 0:
            raise L1TurnProtocolError("invalid native response stream token")
        return True

    def stream_assistant(self, turn_id: str, message: LLMMessageIR, *, owned_stamp: bool = False) -> None:
        if owned_stamp and not self.conversation_stamps_owned:
            raise L1TurnProtocolError("native conversation stamp owner not selected")
        payload = json.dumps(message_to_payload(message), separators=(",", ":"), allow_nan=False)
        if message_from_payload(json.loads(payload)) != message:
            raise L1TurnProtocolError("stream message is not a lossless canonical IR value")
        stream = self._native.stream_assistant_owned if owned_stamp else self._native.stream_assistant
        code, diagnostic, token = stream(turn_id, payload)
        _check("stream_assistant", code, diagnostic)
        self._active_record_cache = None
        if token <= 0:
            raise L1TurnProtocolError("invalid native stream token")
        if not owned_stamp:
            self._message_views[token] = message

    def has_open_round(self, turn_id: str) -> bool:
        code, diagnostic, token = self._native.open_round(turn_id)
        if code == TableCode.MISSING:
            return False
        _check("open_round", code, diagnostic)
        return token > 0

    def message(self, turn_id: str, message_id: str) -> LLMMessageIR | None:
        code, diagnostic, token = self._native.open_round(turn_id)
        if code == TableCode.MISSING:
            return None
        _check("open_round", code, diagnostic)
        if token:
            code, diagnostic, draft = self._native.read_round(turn_id, token)
            _check("read_round", code, diagnostic)
            if draft is None:
                raise L1TurnProtocolError("native round receipt missing draft")
            if draft[3] == message_id:
                return self._draft_message(token, draft[4])
        turn = self.get(turn_id)
        return next((m for m in turn.messages if m.message_id == message_id), None) if turn else None

    def prepare_cold_records(self, original: list[Mapping[str, Any]], raw_root: Any = None) -> NativeColdRestore:
        from pal.memory.persistence.journal_wire import _pack_native
        # Durable values use the same bounded MessagePack representation as
        # the journal. This facade no longer emits one JSON string per record.
        def detached_container(value: Any) -> Any:
            # Explicit compatibility values from in-memory snapshots may be
            # frozen. Ordinary decoded checkpoint dictionaries never call
            # this converter; do not walk or duplicate their contents.
            if isinstance(value, (Mapping, set, frozenset)):
                return thaw_json(value)
            raise TypeError("invalid detached history value")

        reply, stamp = self._native.prepare_cold_snapshot_packed(
            _pack_native((original, self._cold_root_value(raw_root)), default=detached_container),
            self._replay_repair_root)
        return self._cold_receipt(reply, stamp, len(original), raw_root is not None)

    def prepare_cold_recovery(self, history: NativeRecoveryHistory) -> NativeColdRestore:
        reply, stamp = self._native.prepare_cold_recovery_packed(
            history.records, self._replay_repair_root, history.history_root)
        return self._cold_receipt(reply, stamp, history.count, bool(history.history_root))

    def _cold_receipt(self, reply: ColdRecordReply,
                      stamp: StampTuple | None, count: int, has_root: bool) -> NativeColdRestore:
        code, diagnostic, ticket, tokens, conversation, summary_turn, summary_row = reply
        if code in (TableCode.SCHEMA, TableCode.INVALID, TableCode.SYNTAX, TableCode.DUPLICATE):
            raise ValueError(diagnostic)
        _check("prepare cold history", code, diagnostic)
        try:
            if ticket <= 0 or len(tokens) != count or any(token <= 0 for token in tokens):
                raise L1TurnProtocolError("invalid native cold history receipt")
            if (stamp is not None) != has_root:
                raise L1TurnProtocolError("native cold history stamp receipt is incomplete")
            if len(set(conversation)) != len(conversation):
                raise L1TurnProtocolError("invalid native conversation identity receipt")
            if bool(summary_turn) != (summary_row is not None):
                raise L1TurnProtocolError("incomplete native cold summary receipt")
            summary = self._summary_view(summary_row) if summary_row is not None else None
            return NativeColdRestore(TurnReservation(
                lambda: _check("publish cold history", *self._native.publish(ticket)),
                lambda: _check("abort cold history", *self._native.abort(ticket))),
                frozenset(conversation), summary_turn, summary, stamp)
        except BaseException:
            _check("abort cold history", *self._native.abort(ticket))
            raise

    def prepare(self, kind: TurnChange, turns: tuple[L1TurnIR, ...]) -> TurnReservation:
        code, diagnostic, ticket, tokens = self._native.prepare(
            int(kind), tuple(_encode(turn) for turn in turns)
        )
        _check("prepare", code, diagnostic)
        if ticket <= 0:
            raise L1TurnProtocolError("invalid native L1 mutation ticket")

        def abort() -> None:
            _check("abort", *self._native.abort(ticket))
            for token in tokens:
                self._views.pop(token, None)

        try:
            if len(tokens) != len(turns) or any(token <= 0 for token in tokens):
                raise L1TurnProtocolError("invalid native L1 mutation receipt")
            # Allocate weak-view bookkeeping before the final business guard.
            # These tokens are not discoverable until the native publish.
            for token, turn in zip(tokens, turns):
                self._views[token] = turn
        except BaseException:
            abort()
            raise

        def publish() -> None:
            _check("publish", *self._native.publish(ticket))
            self._active_record_cache = None
            self._control_projection_cache = None
            if kind is TurnChange.REPLACE_ALL:
                self._selected_cache = None
                self._selected_scoped_cache = None

        return TurnReservation(publish, abort)


def native_turn_table_factory(module: object, *, require_passive_contract: bool = False) -> TurnTableFactory:
    binding = cast(NativeTableModule, module)
    constructor = bind_native_factory(
        lambda: ((binding.HISTORY_PAYLOAD_ENABLED, binding.HISTORY_ROUND_ENABLED), binding.HistoryTable),
        (1, 1), "native L1 pilot requires a payload-enabled native extension with round ownership")
    require_native_version(lambda: binding.HISTORY_COLD_RECORD_ENABLED, 7, "native cold history record contract unavailable")
    require_native_version(lambda: binding.HISTORY_ARCHIVE_CHECKPOINT_ENABLED, 7, "unsupported native archive checkpoint receipt version")
    require_native_version(lambda: binding.HISTORY_FROZEN_ARCHIVE_ENABLED, 2, "unsupported native frozen archive receipt version")
    require_native_version(lambda: binding.HISTORY_ARCHIVE_REFERENCE_ENABLED, 1, "native frozen archive preparation unavailable")
    require_native_version(lambda: binding.HISTORY_RESET_ARCHIVE_ENABLED, 3, "native reset archive preparation unavailable")
    require_native_version(lambda: binding.HISTORY_CHECKPOINT_PIN_ENABLED, 1, "native checkpoint payload pin unavailable")
    try:
        projection_facts = binding.HISTORY_PROJECTION_FACTS_ENABLED == 1
    except AttributeError:
        projection_facts = False  # original ABI-v2 declaration
    try:
        generation_facts = binding.HISTORY_GENERATION_FACTS_ENABLED == 1
    except AttributeError:
        generation_facts = False
    metadata_reader = binding.read_selected_metadata if generation_facts else None
    try:
        initial_snapshot_references = binding.HISTORY_INITIAL_SNAPSHOT_REFERENCES_ENABLED == 1
    except AttributeError:
        initial_snapshot_references = False
    try:
        compact_references = binding.HISTORY_COMPACT_REFERENCES_ENABLED == 1
    except AttributeError:
        compact_references = False
    try:
        conversation_membership = binding.HISTORY_CONVERSATION_MEMBERSHIP_ENABLED == 1
    except AttributeError:
        conversation_membership = False
    try:
        legacy_preamble = binding.HISTORY_LEGACY_PREAMBLE_ENABLED == 1
    except AttributeError:
        legacy_preamble = False
    try:
        scoped_prompt = binding.HISTORY_SCOPED_PROMPT_ENABLED == 1
    except AttributeError:
        scoped_prompt = False
    try:
        effort_history = binding.HISTORY_EFFORT_ENABLED == 1
    except AttributeError:
        effort_history = False
    try:
        tool_success = binding.HISTORY_TOOL_SUCCESS_ENABLED == 1
    except AttributeError:
        tool_success = False
    try:
        preamble = binding.HISTORY_PREAMBLE_ENABLED == 1
    except AttributeError:
        preamble = False
    try:
        context_facts = binding.HISTORY_CONTEXT_FACTS_ENABLED == 1
    except AttributeError:
        context_facts = False
    try:
        selection_enabled = binding.HISTORY_SELECTION_ENABLED == 1
    except AttributeError:
        selection_enabled = False
    selection = (binding.read_selected_turn, binding.read_selected_message) if selection_enabled else None
    try:
        selection_identity_enabled = binding.HISTORY_SELECTION_IDENTITY_ENABLED in (1, 2)
    except AttributeError:
        selection_identity_enabled = False
    try:
        selected_seed_enabled = binding.HISTORY_SELECTED_SEED_ENABLED == 1 and binding.HISTORY_SELECTION_IDENTITY_ENABLED == 2
    except AttributeError:
        selected_seed_enabled = False
    try:
        continuity_anchor_enabled = binding.HISTORY_CONTINUITY_ANCHOR_ENABLED == 1
    except AttributeError:
        continuity_anchor_enabled = False
    try:
        control_selection = binding.HISTORY_CONTROL_SELECTION_ENABLED == 1
    except AttributeError:
        control_selection = False
    try:
        submission_enabled = binding.HISTORY_SUBMISSION_ENABLED == 1
    except AttributeError:
        submission_enabled = False
    submission = binding.read_submission if submission_enabled else None
    try:
        active_projection = binding.HISTORY_ACTIVE_PROJECTION_ENABLED == 1
    except AttributeError:
        active_projection = False
    try:
        scoped_projection = binding.HISTORY_SCOPED_PROJECTION_ENABLED == 1
    except AttributeError:
        scoped_projection = False
    try:
        response_pin = binding.HISTORY_RESPONSE_PIN_ENABLED == 1
    except AttributeError:
        response_pin = False
    try:
        delta_pin = binding.HISTORY_DELTA_PIN_ENABLED == 1
    except AttributeError:
        delta_pin = False
    try:
        tool_mutation = binding.HISTORY_TOOL_MUTATION_ENABLED == 1
    except AttributeError:
        tool_mutation = False
    try:
        tool_hint = binding.HISTORY_TOOL_HINT_ENABLED == 1
    except AttributeError:
        tool_hint = False
    try:
        typed_tool_result = binding.HISTORY_TYPED_TOOL_RESULT_ENABLED == 1
    except AttributeError:
        typed_tool_result = False
    try:
        context_mutation = binding.HISTORY_CONTEXT_MUTATION_ENABLED == 1
    except AttributeError:
        context_mutation = False
    try:
        tool_context = binding.HISTORY_TOOL_CONTEXT_ENABLED == 1
    except AttributeError:
        tool_context = False
    try:
        prompt_plan = binding.HISTORY_PROMPT_PLAN_ENABLED == 1
    except AttributeError:
        prompt_plan = False
    try:
        native_text_context_digest = binding.HISTORY_TEXT_CONTEXT_DIGEST_ENABLED == 1
    except AttributeError:
        native_text_context_digest = False
    try:
        record_action = binding.HISTORY_RECORD_ACTION_ENABLED == 1
    except AttributeError:
        record_action = False
    try:
        repair_enabled = binding.HISTORY_REPLAY_REPAIR_ENABLED == 1
    except AttributeError:
        repair_enabled = False
    repair_root = str(Path(binding.__file__).resolve().parent) if repair_enabled else ""
    try:
        boundary_read = binding.HISTORY_BOUNDARY_READ_ENABLED == 1
    except AttributeError:
        boundary_read = False
    try:
        compact_restriction = binding.HISTORY_COMPACT_RESTRICTION_ENABLED == 1
    except AttributeError:
        compact_restriction = False
    try:
        compact_install = binding.HISTORY_COMPACT_INSTALL_ENABLED == 1
    except AttributeError:
        compact_install = False
    try:
        has_frozen_source = binding.HISTORY_FROZEN_SOURCE_ENABLED == 1
    except AttributeError:
        has_frozen_source = False
    try:
        has_mixed_source = binding.HISTORY_MIXED_SOURCE_ENABLED == 1
    except AttributeError:
        has_mixed_source = False
    try:
        has_compact_facts = binding.HISTORY_COMPACT_PROJECTION_FACTS_ENABLED == 1
    except AttributeError:
        has_compact_facts = False
    compact_id_reader = partial(_read_compact_ids, binding.compact_conversation_ids, "read compact conversation IDs") if has_compact_facts else None
    try:
        pinned_ranges = binding.HISTORY_PINNED_RANGE_ENABLED == 1
    except AttributeError:
        pinned_ranges = False
    try:
        warm_suffix = binding.plan_warm_suffix if binding.HISTORY_WARM_SUFFIX_ENABLED == 2 else None
    except AttributeError:
        warm_suffix = None
    try:
        range_composer = (_NativeRangeComposer(binding.compose_history_ranges, binding.read_compact_input, compact_id_reader,
                                               pinned_messages=pinned_ranges, warm_suffix=warm_suffix)
                          if binding.HISTORY_RANGE_COMPOSITION_ENABLED == 1 else None)
    except AttributeError:
        range_composer = None
    complete_source = binding.complete_frozen_source if has_mixed_source else None
    try:
        has_compact_refs = binding.HISTORY_FROZEN_COMPACT_REFS_ENABLED == 1
    except AttributeError:
        has_compact_refs = False
    try:
        compact_input = (binding.project_frozen_compact, binding.read_compact_input) if binding.HISTORY_FROZEN_COMPACT_INPUT_ENABLED == 1 else None
    except AttributeError:
        compact_input = None
    try:
        has_successor = binding.HISTORY_COMPACT_SUCCESSOR_ENABLED == 1
    except AttributeError:
        has_successor = False
    try:
        insert_pinned = binding.insert_pinned_compact_seed
    except AttributeError:
        insert_pinned = None
    try:
        prefix_pins = binding.HISTORY_COMPACT_PREFIX_ENABLED == 1
    except AttributeError:
        prefix_pins = False
    archive_reader = binding.read_frozen_archive
    frozen_readers = FrozenSourceReaders(binding.read_frozen_turn, binding.read_frozen_ids,
                      binding.read_frozen_compact_refs if has_compact_refs else None, compact_input,
                      binding.insert_compact_seed if has_successor else None, insert_pinned, prefix_pins, archive_reader, binding.prepare_frozen_archive) if has_frozen_source else None
    try:
        diagnostic_reader = binding.read_diagnostic_right if binding.HISTORY_DIAGNOSTIC_RIGHT_ENABLED == 1 else None
    except AttributeError:
        diagnostic_reader = None
    try:
        frozen_span = binding.HISTORY_FROZEN_SPAN_ENABLED == 1
    except AttributeError:
        frozen_span = False
    try:
        active_record = binding.HISTORY_ACTIVE_RECORD_ENABLED == 1
    except AttributeError:
        active_record = False
    try:
        interjection = binding.HISTORY_INTERJECTION_ENABLED == 1
    except AttributeError:
        interjection = False
    try:
        registered_opening = binding.HISTORY_REGISTERED_OPENING_ENABLED == 1
    except AttributeError:
        registered_opening = False
    try:
        opening = binding.HISTORY_OPENING_ENABLED == 1
    except AttributeError:
        opening = False
    try:
        preamble_batch = binding.HISTORY_PREAMBLE_BATCH_ENABLED == 1
    except AttributeError:
        preamble_batch = False
    # Freeze free readers and optional declarations now, not when a later
    # detached restore or borrowed history creates another table.
    try:
        conversation_stamps = binding.HISTORY_CONVERSATION_STAMPS_ENABLED == 1
    except AttributeError:
        conversation_stamps = False
    try:
        control_projection_enabled = binding.HISTORY_CONTROL_PROJECTION_ENABLED == 1
    except AttributeError:
        control_projection_enabled = False
    try:
        control_seed_reader = binding.read_control_seed
    except AttributeError:
        control_seed_reader = None
    tool_reference_reader = binding.read_tool_references if tool_mutation else None
    reset_recovery_reader = bind_native_factory(lambda: ((), binding.read_reset_recovery), (),
                                                "native reset recovery reader unavailable")
    checkpoint_payload_reader = bind_native_factory(lambda: ((), binding.read_checkpoint_payload), (),
                                                     "native checkpoint payload reader unavailable")
    if require_passive_contract:
        # These are actual ordinary-history, retained projection and
        # persistence capabilities, not a provider request whitelist.
        facts = (("conversation_stamps", conversation_stamps),
                 ("preamble", preamble and preamble_batch),
                 ("projection_facts", projection_facts and callable(metadata_reader)),
                 ("context_facts", context_facts),
                 ("selection", selection is not None and all(callable(read) for read in selection)),
                 ("selection_identity", selection_identity_enabled),
                 ("selected_seed", selected_seed_enabled and selection_identity_enabled and callable(control_seed_reader)),
                 ("continuity_anchor", continuity_anchor_enabled),
                 ("control_projection", control_projection_enabled and control_selection and scoped_projection
                  and callable(control_seed_reader)),
                 ("active_projection", active_projection and active_record),
                 ("checkpoint_archive", frozen_readers is not None and all(callable(reader) for reader in (
                     frozen_readers.turn, frozen_readers.ids, frozen_readers.archive, frozen_readers.archive_reference))),
                 ("range_composition", range_composer is not None and pinned_ranges and
                  callable(range_composer.compose) and callable(range_composer.read)),
                 ("warm_suffix", range_composer is not None and range_composer.supports_warm_suffix),
                 ("compact_input", compact_input is not None and all(callable(reader) for reader in compact_input)
                  and callable(compact_id_reader)),
                 ("compact_source", callable(complete_source) and has_frozen_source),
                 ("compact_install", compact_install and compact_restriction and prefix_pins and callable(insert_pinned)),
                 ("diagnostic_right", callable(diagnostic_reader)))
        missing = tuple(name for name, available in facts if not available)
        if missing:
            raise RuntimeError("native passive history contract unavailable: " + ", ".join(missing))
    return lambda: NativeTurnTable(constructor, initial_snapshot_references=initial_snapshot_references, compact_references=compact_references, conversation_membership=conversation_membership, conversation_stamps=conversation_stamps, preamble_batch=preamble_batch, opening=opening, registered_opening=registered_opening, interjection=interjection, projection_facts=projection_facts, compact_id_reader=compact_id_reader, range_composer=range_composer, tool_success=tool_success, tool_hint=tool_hint, typed_tool_result=typed_tool_result, effort_history=effort_history, metadata_reader=metadata_reader, scoped_prompt=scoped_prompt, legacy_preamble=legacy_preamble,
                                   preamble=preamble, context_facts=context_facts, selection=selection, control_selection=control_selection, submission=submission, active_projection=active_projection, scoped_projection=scoped_projection, response_pin=response_pin, delta_pin=delta_pin, tool_reference_reader=tool_reference_reader, context_mutation=context_mutation, tool_context=tool_context, prompt_plan=prompt_plan, native_text_context_digest=native_text_context_digest, record_action=record_action, replay_repair_root=repair_root, active_record=active_record, frozen_span=frozen_span, frozen_readers=frozen_readers, complete_source=complete_source, compact_install=compact_install, compact_restriction=compact_restriction, boundary_read=boundary_read, diagnostic_right_reader=diagnostic_reader, archive_checkpoint=True, reset_recovery_reader=reset_recovery_reader, checkpoint_payload_reader=checkpoint_payload_reader, control_seed_reader=control_seed_reader, control_projection_enabled=control_projection_enabled, require_passive_contract=require_passive_contract, selection_identity_enabled=selection_identity_enabled, selected_seed_enabled=selected_seed_enabled, continuity_anchor_enabled=continuity_anchor_enabled)
