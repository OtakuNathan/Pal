"""Typed Portal facade for the FF-owned dynamic native model service.

Shape images are trusted local package artifacts. The Python facade retains
only the binding and exact stream identities, not provider decoder or
generation ownership. Canonical IR JSON is the compatibility boundary until
the direct native history/request compiler is mounted.
"""
from __future__ import annotations

from dataclasses import dataclass, field, replace
from enum import IntEnum
import json
from pathlib import Path
import re
import weakref
from typing import Any, Callable, Iterable, Iterator, Literal, Mapping, NamedTuple, NewType, ParamSpec, Protocol, TypeVar, cast

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory
from pal.foundation.native_ir_pin import NativeIRPin, NativeIRPinKind, NativeRecoveryBindingPin
from pal.llm.native_route_identity import NativeRouteIdentity
from pal.llm.native_replay_catalogue import NativeReplayCatalogueCompiler, ReplayAssemblyFacts
from pal.llm.native_message_envelope import NativeMessageEnvelopeError, native_message_shell
from pal.llm.native_selection_commit import NativeSelectionCommit, compile_switch_advice
from pal.llm.native_settings import NativeSettingsError, SettingsCode, SettingsExtent, SettingsCommand, SettingsReceipt, SettingsSnapshotCommand, SettingsSnapshotReceipt, CacheConfigurationCommand, CacheConfigurationReceipt, EffortQuery, EffortReceipt, EffortBatchReceipt, SelectionCommand, SelectionReceipt, CatalogueEffortCommit, CatalogueEffortReceipt, CatalogueSettingsQuery, CatalogueSettingsReceipt, CatalogueEffortRead, CatalogueEffortReadReceipt
from pal.llm.native_endpoint_catalog import EndpointCatalogReceipt, EndpointRevisionQuery, EndpointRevisionReceipt
from pal.llm.native_usage import UsageCommand, UsageReceipt
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.output_recovery import RecoveryPolicyInput, RecoveryIntent, RecoveryRules, OutputRecoverySettings
from pal.llm.ir import ContentPartIR, LLMMessageIR, LLMRequestIR, LLMResponseIR, LLMResponseDeltaKind, NativePresentationUpdate, NativeFrozenPreamble, NativeProjectedMessages, NativeCompactBatch, NativeCompactOutput, NativeCompactPayload, NativeCompactPrefix, NativeSealedCompactMarker, NativeHistoryBatch, NativeHistoryFacts, NativeHistoryProjection, NativePreviewReceipt, NativeReplayPayload, NativeReplayReceipt, NativeCallLocator, NativeIndexedTerminalReceipt, NativeTerminalParts, NativeTerminalPartsReceipt, NativeRightMessages, ReplayEnvelope, WireShape
from pal.llm.request_contracts import NativeGenerationInput, NativeUsagePrefix, NativeBudgetAdvice
from pal.llm.serde import message_from_payload, semantic_message_to_payload, part_from_payload, request_from_payload, semantic_request_envelope, response_from_native_facts, response_from_payload
from pal.llm.transport_contracts import LLMTransportError
from pal.llm.response_evidence import NativeProviderEvidence
from pal.llm.native_diagnostic_values import NativeDiagnosticFrames
from pal.llm.native_anthropic_evidence import NativeAnthropicEvidence, NativeAnthropicSettlement, NativeKeepaliveToken
from pal.shared.tool_protocol import NativeFrozenTools, ToolCallIR


class RegistryCode(IntEnum):
    OK = 0
    WRONG_OWNER = 1
    CLOSED = 2
    INVALID_IDENTITY = 3
    INVALID_PATH = 4
    OPEN_FAILED = 5
    ENTRY_MISSING = 6
    ABI_MISMATCH = 7
    BIND_REFUSED = 8
    BOUND_WITH_WORK = 9
    MISSING = 10
    CAPACITY = 11
    INVARIANT = 12


class LeftCode(IntEnum):
    OK = 0
    INVALID = 1
    STALE = 2
    CAPACITY = 3
    SYNTAX = 4
    SCHEMA = 5
    LIMIT = 6
    EXHAUSTED = 7


class NativeAuxKind(IntEnum):
    COUNT = 0
    COMPACT = 1
    DESCRIBE_COMPACT = 2


class NativeCountMode(IntEnum):
    GENERATION = 0
    COMPACT_SOURCE = 1
    COMPACT_SOURCE_PRICE = 2  # Host query over the shape's compact-source count.


class CompactCountStage(IntEnum):
    SOURCE = 0
    PENDING = 1
    SUCCESSOR = 2


CompactCountQuery = tuple[int, CompactCountStage]


@dataclass(frozen=True, slots=True)
class NativeCompactPreparation:
    pending: bool
    tail: bool
    started: Callable[[int], None]
    route: tuple[str, str, str] | None = None


class OwnedCompactOp(IntEnum):
    DESCRIBE_SOURCE = 0
    DESCRIBE_PENDING = 1
    SUBMIT = 2


OwnedCompactQuery = tuple[int, OwnedCompactOp]


class BudgetCode(IntEnum):
    OK = 0
    INVALID = 1
    SYNTAX = 2
    SCHEMA = 3
    LIMIT = 4
    CLOSED = 5
    CAPACITY = 6
    EFFORT_BINDING = 7
    WINDOW_SCHEMA = 8
    WINDOW_ORIGIN = 9
    OPAQUE_BINDING = 10
    REPLAY_PAYLOAD = 11
    HISTORY_FEATURE = 12
    REQUEST_FEATURE = 13
    STALE_CATALOG = 14


class NativeCompactAdmissionError(LLMTransportError):
    pass


class NativeBudgetError(LLMTransportError):
    def __init__(self, code: BudgetCode, diagnostic: str):
        self.code, self.diagnostic = code, diagnostic
        super().__init__(f"native budget {code.name.lower()}")


class SwitchAssessmentStage(IntEnum):
    NONE = 0
    HISTORY = 1
    FIXED = 2


class NativeSwitchAdviceError(NativeBudgetError):
    def __init__(self, code: BudgetCode, diagnostic: str, stage: int):
        super().__init__(code, diagnostic)
        self.stage = SwitchAssessmentStage(stage)


class NativeSwitchAssessment(NamedTuple):
    compact_required: bool
    history_budget: int
    reserved_output: int
    history_prepared: int
    fixed_prepared: int


class NativeBudgetLimits(NamedTuple):
    window: int
    max_input: int
    reserved_output: int
    safety_margin: int
    standard: int
    watermark: int
    verify: bool
    counter: bool
    compact: bool


class NativeCatalogueBudgetLimits(NamedTuple):
    safety_margin: int
    verify: bool
    compact: bool


BudgetLimits = NativeBudgetLimits | NativeCatalogueBudgetLimits


ReplayPinValue = NewType("ReplayPinValue", object)
ReplayBindings = tuple[tuple[str, str, str], ...]
ReplayPolicyValue = tuple[str, str, str, str, ReplayBindings, tuple[str, ...], tuple[str, ...], bool]
HistoryAdmissionValue = tuple[bool, bool, bool, bool, bool, bool, bool, bool]


class NativeHistoryAdmission(NamedTuple):
    vision: bool
    scoped: bool
    effort: bool
    unbound_reasoning: bool
    private_recovery: bool
    root_instructions: bool
    manual_budget: bool
    reasoning_context: bool

    def wire(self) -> HistoryAdmissionValue:
        return (self.vision, self.scoped, self.effort, self.unbound_reasoning, self.private_recovery,
                self.root_instructions, self.manual_budget, self.reasoning_context)


ReplayGuardWire = str | tuple[ReplayPinValue, bool, bool] | tuple[ReplayPinValue, bool, bool, bool | HistoryAdmissionValue]


@dataclass(frozen=True, slots=True)
class NativeReplayGuard:
    pin: ReplayPinValue = field(repr=False)
    check_route: bool
    check_payload: bool = True
    history: NativeHistoryAdmission | None = None
    catalogue_history: bool = False


ReplayGuard = Mapping[str, Any] | NativeReplayGuard


@dataclass(frozen=True, slots=True)
class _ReplayPolicyCache:
    spec: LLMEndpointSpec
    bindings: ReplayBindings
    pin: ReplayPinValue = field(repr=False)
    effort_updates: bool | None = None


def without_replay_payload(guard: ReplayGuard) -> ReplayGuard:
    if isinstance(guard, NativeReplayGuard):
        return replace(guard, check_payload=False)
    return {**guard, "check_payload": False}


NativeBoundaryProfile = tuple[int, str]
NativeBoundaryValue = str | NativeBoundaryProfile


@dataclass(frozen=True, slots=True)
class NativeCompactSuccessorContext:
    scope: str
    boundary: NativeBoundaryValue
    guard: ReplayGuard
    limits: BudgetLimits


OwnedSuccessorQuery = tuple[int, NativeCompactSuccessorContext | None]


class BudgetCountAction(IntEnum):
    LOCAL = 0
    PROBE = 1
    REQUIRED = 2


@dataclass(frozen=True, slots=True)
class NativeBudgetPlan:
    physical: int
    target: int
    action: BudgetCountAction
    premium: bool
    terms: object | None = field(repr=False)
    source: weakref.ReferenceType[LLMRequestIR] | None = field(default=None, repr=False, compare=False)
    advice: NativeBudgetAdvice | None = field(default=None, repr=False, compare=False)


class NativeBudgetDecision(NamedTuple):
    estimate: int
    target: int
    premium: bool


@dataclass(frozen=True, slots=True)
class NativeBudgetReceipt:
    estimate: int
    growth: int
    baseline: int
    matched: bool
    uncertain: bool
    native_window: bool
    prepared_stable: int
    plan: NativeBudgetPlan | None = None
    usage_prefix: NativeUsagePrefix | None = field(default=None, repr=False, compare=False)
    generation_input: NativeGenerationInput | None = field(default=None, repr=False, compare=False)


class NativeLeftError(LLMTransportError):
    def __init__(self, code: LeftCode, diagnostic: str):
        self.code, self.diagnostic = code, diagnostic
        super().__init__(f"native left projection {code.name.lower()}")


@dataclass(frozen=True, slots=True)
class NativeLeftToken:
    endpoint: str
    scope: str
    token: int
    count: int

    @property
    def access(self) -> tuple[str, str, int]:
        return self.endpoint, self.scope, self.token


class PollCode(IntEnum):
    OK = 0
    WRONG_OWNER = 1
    UNAVAILABLE = 2
    MISSING = 3
    BUSY = 4
    STALE = 5
    OVERFLOW = 6
    IO = 7
    REFUSED = 8


class NativePollError(LLMTransportError):
    def __init__(self, code: PollCode, system: int = 0):
        self.code, self.system = code, system
        super().__init__(f"native model poll {code.name.lower()}; system={system}")


class NativeDelayOutcome(IntEnum):
    ELAPSED = 0
    CANCELLED = 1
    FAILED = 2


@dataclass(frozen=True, slots=True)
class NativeDelayTicket:
    number: int
    fd: int


class FailureKind(IntEnum):
    INVALID_REQUEST = 0
    UNSUPPORTED = 1
    UNAVAILABLE = 2
    CLOSED = 3
    TRANSPORT = 4
    PROVIDER = 5
    PROTOCOL = 6


class SubmissionExtent(IntEnum):
    NOT_SUBMITTED = 0
    UNKNOWN = 1
    SUBMITTED = 2


class AccessPauseReceipt(IntEnum):
    NOT_REQUIRED = 0
    PERSISTED = 1
    FAILED = 2


@dataclass(frozen=True, slots=True)
class NativeAccessEvidence:
    profile: str
    code: str
    parameter: str
    request_id: str
    status: int | None
    retryable: bool
    pause: AccessPauseReceipt


@dataclass(frozen=True, slots=True)
class NativeFailure:
    kind: FailureKind
    extent: SubmissionExtent
    diagnostic: str = field(repr=False)
    http_status: int | None = None
    provider_detail: Any = field(default=None, repr=False)
    ir_error: int | None = None
    evidence: NativeProviderEvidence | None = None
    diagnostic_frames: NativeDiagnosticFrames | None = field(default=None, repr=False, compare=False)
    access: NativeAccessEvidence | None = None


GenerationCallCommandValue = (
    tuple[int, int, str | None, bool, bool]
    | tuple[int, int, tuple[int, int, int, int, int, bool, bool, bool, int, int, int], bool, tuple[str, str, str] | None]
    | tuple[int, int, int] | tuple[int, int]
)


class GenerationCallCode(IntEnum):
    OK = 0
    NO_ENDPOINT = 1
    STALE = 2
    INVALID = 3
    CAPACITY = 4
    ACCOUNTING = 5
    CLOSED = 6
    BUSY = 7


class GenerationCallAction(IntEnum):
    NONE = 0
    ADMITTED = 1
    REFRESH = 2
    FAILED = 3
    RETIRED = 4


@dataclass(frozen=True, slots=True)
class NativeGenerationCall:
    code: GenerationCallCode
    action: GenerationCallAction
    identity: int
    endpoint: str
    reason: int
    provider_started: bool


class NativeCatalogCode(IntEnum):
    OK = 0
    INVALID = 1
    STALE = 2
    REPLAY_CONFLICT = 3
    BUSY = 4
    EFFECT = 5
    CLOSED = 6
    COMPILE = 7
    COMPILE_DIGEST = 8


CatalogGenerationRules = tuple[int, int, tuple[str, ...] | None, str]
CatalogBudgetRules = tuple[int, int, int, int, bool]
CatalogueCacheDeclaration = tuple[str, str, str] | tuple[str, str, str, str, str]
CatalogueMetadataDeclaration = (
    tuple[tuple[bool, bool, bool, bool, bool], bool, ReplayBindings, str]
    | tuple[tuple[bool, bool, bool, bool, bool], bool, ReplayBindings]
)
CatalogEndpointFacts = (
    tuple[str, str, str, bool, bool, bool, tuple[tuple[str, tuple[str, ...]], ...], tuple[str, ...], ReplayPolicyValue, CatalogGenerationRules, CatalogBudgetRules, HistoryAdmissionValue, bool, RecoveryRules, CatalogueCacheDeclaration, CatalogueMetadataDeclaration]
    | tuple[str, str, str, bool, bool, bool, tuple[tuple[str, tuple[str, ...]], ...], tuple[str, ...], ReplayPolicyValue, CatalogGenerationRules, CatalogBudgetRules, HistoryAdmissionValue, bool, RecoveryRules, CatalogueCacheDeclaration]
    | tuple[str, str, str, bool, bool, bool, tuple[tuple[str, tuple[str, ...]], ...], tuple[str, ...], ReplayPolicyValue, CatalogGenerationRules, CatalogBudgetRules, HistoryAdmissionValue, bool, RecoveryRules]
    | tuple[str, str, str, bool, bool, bool, tuple[tuple[str, tuple[str, ...]], ...], tuple[str, ...]]
    | tuple[str, str, str, bool, bool, bool, tuple[tuple[str, tuple[str, ...]], ...], tuple[str, ...], ReplayPolicyValue]
    | tuple[str, str, str, bool, bool, bool, tuple[tuple[str, tuple[str, ...]], ...], tuple[str, ...], ReplayPolicyValue, CatalogGenerationRules]
    | tuple[str, str, str, bool, bool, bool, tuple[tuple[str, tuple[str, ...]], ...], tuple[str, ...], ReplayPolicyValue, CatalogGenerationRules, CatalogBudgetRules]
    | tuple[str, str, str, bool, bool, bool, tuple[tuple[str, tuple[str, ...]], ...], tuple[str, ...], ReplayPolicyValue, CatalogGenerationRules, CatalogBudgetRules, HistoryAdmissionValue]
    | tuple[str, str, str, bool, bool, bool, tuple[tuple[str, tuple[str, ...]], ...], tuple[str, ...], ReplayPolicyValue, CatalogGenerationRules, CatalogBudgetRules, HistoryAdmissionValue, bool]
)
CatalogueRouteQuery = tuple[int, str | None, bool]
CatalogueRouteReceipt = tuple[int, str | None]
CatalogueViewEntry = tuple[str, str, str]
CatalogueViewWireEntry = tuple[str, str, str, str | None]
CatalogueViewReceipt = tuple[int, int, str | None, str | None, tuple[CatalogueViewWireEntry, ...]]
CatalogueCacheReceipt = tuple[int, int, str]
CatalogueMetadataReceipt = tuple[int, int, str | None, str | None]
PUBLIC_INSTRUCTION_FACTS = (
    "supports_request_instructions", "supports_response_instructions",
    "supports_suffix_instructions", "supports_turn_scoped_instructions",
    "supports_interaction_instructions",
)



def decode_catalogue_cache_snapshot(payload: str, generation: int) -> dict[str, Any]:
    """Convert only the already committed owner receipt to a value DTO."""
    try:
        value = json.loads(payload)
    except (TypeError, ValueError) as error:
        raise NativeBudgetError(BudgetCode.INVALID, "invalid native cache snapshot receipt") from error
    if not isinstance(value, dict):
        raise NativeBudgetError(BudgetCode.INVALID, "invalid native cache snapshot receipt")
    for identity, entry in value.items():
        if (type(identity) is not str or not identity or not isinstance(entry, dict)
                or not isinstance(entry.get("policy"), dict)
                or entry["policy"].get("generation") != str(generation)):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native cache snapshot generation")
    return value



@dataclass(frozen=True, slots=True)
class NativeEndpointPresentation:
    """Public model inventory only; not a usable endpoint/credential binding."""

    endpoint_id: str
    model_id: str
    wire_shape: str
    display_name: str | None
    provider: str
    priority: int
    enabled: bool
    transport: str
    context_window: int | None
    max_output_tokens: int | None
    thinking_levels_blob: tuple[str, ...]
    default_thinking_level: str | None
    supports_streaming: bool
    supports_tools: bool
    supports_vision: bool


def decode_catalogue_presentation(entry: CatalogueViewWireEntry) -> NativeEndpointPresentation:
    endpoint, model, shape, payload = entry
    try:
        facts = json.loads(payload) if payload is not None else None
    except (TypeError, ValueError) as error:
        raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue presentation") from error
    expected = {"endpoint_id", "model_id", "wire_shape", "display_name", "provider", "priority",
                "enabled", "transport", "context_window", "max_output_tokens", "thinking_levels",
                "default_thinking_level", "supports_streaming", "supports_tools", "supports_vision"}
    if (not isinstance(facts, dict) or set(facts) != expected
            or (facts["endpoint_id"], facts["model_id"], facts["wire_shape"]) != (endpoint, model, shape)
            or type(facts["provider"]) is not str or not facts["provider"]
            or facts["transport"] not in ("http", "websocket")
            or any(facts[field] is not None and type(facts[field]) is not str
                   for field in ("display_name", "default_thinking_level"))
            or any(type(facts[field]) is not bool for field in ("enabled", "supports_streaming", "supports_tools", "supports_vision"))
            or not isinstance(facts["thinking_levels"], list)
            or any(type(level) is not str for level in facts["thinking_levels"])):
        raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue presentation")
    def decimal(field: str, *, signed: bool = False) -> int | None:
        raw = facts[field]
        if raw is None and not signed:
            return None
        if type(raw) is not str or not raw:
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue presentation number")
        digits = raw[1:] if signed and raw.startswith("-") else raw
        if not digits or not digits.isascii() or not digits.isdecimal():
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue presentation number")
        try:
            value = int(raw)
        except ValueError as error:
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue presentation number") from error
        if not signed and value <= 0:
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue presentation number")
        return value
    priority = decimal("priority", signed=True)
    if priority is None:
        raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue presentation priority")
    return NativeEndpointPresentation(endpoint, model, shape, facts["display_name"], facts["provider"], priority,
        facts["enabled"], facts["transport"], decimal("context_window"), decimal("max_output_tokens"),
        tuple(facts["thinking_levels"]), facts["default_thinking_level"],
        facts["supports_streaming"], facts["supports_tools"], facts["supports_vision"])


@dataclass(frozen=True, slots=True)
class NativeCatalogueView:
    generation: int
    selected: str | None
    effective: str | None
    entries: tuple[CatalogueViewEntry, ...]
    presentations: tuple[NativeEndpointPresentation, ...]

CatalogueOutputQuery = tuple[int, str | None, int | None, int]
CatalogueOutputReceipt = tuple[int, int | None, int]
CatalogReplayQuery = tuple[str, str, int, bool | None]
CatalogReplayReceipt = tuple[int, ReplayPinValue | None]
CatalogReceiptValue = tuple[int, int, int, int, tuple[str, ...], tuple[str, ...], str, bool, bool, tuple[Any, ...] | None]


@dataclass(frozen=True, slots=True)
class NativeCatalogReceipt:
    code: NativeCatalogCode
    generation: int
    before: int
    count: int
    added: tuple[str, ...]
    removed: tuple[str, ...]
    refused: str
    keepalive_cleared: bool
    transports_retired: bool
    failure: NativeFailure | None

    @classmethod
    def from_value(cls, value: CatalogReceiptValue) -> NativeCatalogReceipt:
        code, generation, before, count, added, removed, refused, cleared, retired, failure = value
        return cls(NativeCatalogCode(code), generation, before, count, added, removed, refused,
                   cleared, retired, _failure(failure) if failure is not None else None)


class NativeSelectionCode(IntEnum):
    OK = 0
    BUSY = 1
    INVALID = 2
    CONFLICT = 3
    STORAGE = 4
    EFFECT = 5
    CLOSED = 6


ColdAccessValue = tuple[str, str, str, str, str, str, str, str, str]
SelectionPrepareValue = tuple[ColdAccessValue, str | None, str, str, int]
SelectionCommitValue = tuple[SelectionPrepareValue, str]
SelectionFinishValue = tuple[int, str, str, int, bool]
SelectionTransactionValue = tuple[int, int, bool, bool, bool, bool, bool, bool, SelectionReceipt, tuple[Any, ...] | None]


@dataclass(frozen=True, slots=True)
class NativeSelectionTransaction:
    code: NativeSelectionCode
    ticket: int
    access_settled: bool
    access_rearmed: bool
    keepalive_cleared: bool
    transport_retired: bool
    settings_committed: bool
    published: bool
    setting: SelectionReceipt
    failure: NativeFailure | None

    @classmethod
    def from_value(cls, value: SelectionTransactionValue) -> NativeSelectionTransaction:
        code, ticket, accessed, rearmed, cleared, retired, committed, published, setting, failure = value
        return cls(NativeSelectionCode(code), ticket, accessed, rearmed, cleared, retired, committed, published,
                   setting, _failure(failure) if failure is not None else None)


class NativeModelError(LLMTransportError):
    def __init__(self, failure: NativeFailure):
        self.failure = failure
        super().__init__(f"native model {failure.kind.name.lower()}; extent={failure.extent.name.lower()}")


class NativeModelMountError(LLMTransportError):
    def __init__(self, code: RegistryCode, system: int = 0, pool_code: int = 0, pool_system: int = 0):
        self.code, self.system = code, system
        self.pool_code, self.pool_system = pool_code, pool_system
        super().__init__(f"native model registry {code.name.lower()}; system={system}; pool={pool_code}/{pool_system}")


CacheScopeWireValue = tuple[str, str] | tuple[str, str, bool] | tuple[str, str, bool, NativeKeepaliveToken] | tuple[str, str, bool, NativeKeepaliveToken | None, bool, str, bool]
GenerationContextWire = tuple[int, str]


class NativeGenerationPurpose(IntEnum):
    CONVERSATION = 0
    SEMANTIC_COMPACTION = 1


@dataclass(frozen=True, slots=True)
class NativeGenerationContext:
    purpose: NativeGenerationPurpose = NativeGenerationPurpose.CONVERSATION
    legacy_scope: str = ""

    @classmethod
    def from_request(cls, request: LLMRequestIR) -> NativeGenerationContext:
        purpose = (NativeGenerationPurpose.SEMANTIC_COMPACTION
                   if request.metadata.get("purpose") == "memory_compaction_engine"
                   else NativeGenerationPurpose.CONVERSATION)
        scope = "" if request.logical_scope_id else request.metadata.get("prompt_cache_scope_id") or ""
        if not isinstance(scope, str):
            raise NativeModelError(NativeFailure(FailureKind.INVALID_REQUEST, SubmissionExtent.NOT_SUBMITTED,
                                                 "native generation scope must be text"))
        return cls(purpose, scope)

    def wire(self) -> GenerationContextWire:
        return (int(self.purpose), self.legacy_scope)


@dataclass(frozen=True, slots=True)
class NativeGenerationCacheScope:
    """Small typed endpoint admission value; never a serialized prompt."""
    turn: str
    frontier_turn: str
    keepalive_requested: bool = False
    compact_token: NativeKeepaliveToken | None = None
    anchor_context: tuple[bool, Mapping[str, Any], bool] | None = None

    def wire(self) -> CacheScopeWireValue:
        if self.anchor_context is not None:
            from pal.shared.json_values import thaw_json
            transient, metadata, provider_scope = self.anchor_context
            return (self.turn, self.frontier_turn, self.keepalive_requested, self.compact_token, transient,
                    json.dumps(thaw_json(metadata), ensure_ascii=False, allow_nan=False, separators=(",", ":")), provider_scope)
        if self.compact_token is not None:
            return (self.turn, self.frontier_turn, self.keepalive_requested, self.compact_token)
        return (self.turn, self.frontier_turn, True) if self.keepalive_requested else (self.turn, self.frontier_turn)


@dataclass(frozen=True, slots=True)
class NativeEndpointConfig:
    endpoint_id: str
    model_id: str
    base_url: str
    shape: str
    connection_scope: str
    headers: tuple[tuple[str, str], ...] = field(default=(), repr=False)
    options: Mapping[str, Any] = field(default_factory=dict, repr=False)
    ca_bundle: str = ""
    direct: bool = False
    model_assembly: str = "default_assembly"
    common_strategy: str = "common_strategies"
    options_wire: str | None = field(default=None, repr=False)


MountPinValue = NewType("MountPinValue", object)


@dataclass(frozen=True, slots=True)
class NativeEndpointPlan:
    endpoint_id: str
    handle: MountPinValue = field(repr=False, compare=False)


@dataclass(frozen=True, slots=True)
class _EndpointPlanCache:
    generation: object = field(repr=False)
    credential: str = field(repr=False)
    bindings: tuple[tuple[str, str, str], ...]
    plan: NativeEndpointPlan
    cache_affinity: tuple[str, ...] = ("none", "")


EndpointConfiguration = NativeEndpointConfig | NativeEndpointPlan


@dataclass(frozen=True, slots=True)
class NativeCounted:
    input_tokens: int


@dataclass(frozen=True, slots=True)
class NativeSourceTier:
    premium: bool


@dataclass(frozen=True, slots=True)
class NativeCompactCount:
    step: tuple[int, int, str]
    input_tokens: int


@dataclass(frozen=True, slots=True)
class NativeBudgetCounted(NativeCounted):
    target: int
    premium: bool
    count_failure: NativeFailure | None = None
    advice: NativeBudgetAdvice | None = field(default=None, repr=False, compare=False)


@dataclass(frozen=True, slots=True)
class NativeCompactDescription:
    step: CompactStep


@dataclass(frozen=True, slots=True, init=False)
class NativeCompactionProposal:
    body: tuple[Mapping[str, Any], ...] | NativeCompactOutput
    usage: Mapping[str, Any]
    diagnostics: Mapping[str, Any] = field(default_factory=dict)
    marker_pin: NativeIRPin | None = field(default=None, repr=False, compare=False)

    def __init__(self, output: tuple[Mapping[str, Any], ...] | NativeCompactOutput, usage: Mapping[str, Any],
                 diagnostics: Mapping[str, Any] | None = None, marker_pin: NativeIRPin | None = None) -> None:
        object.__setattr__(self, "body", output)
        object.__setattr__(self, "usage", usage)
        object.__setattr__(self, "diagnostics", {} if diagnostics is None else diagnostics)
        object.__setattr__(self, "marker_pin", marker_pin)

    @property
    def output(self) -> tuple[Mapping[str, Any], ...]:
        return self.body.materialize() if isinstance(self.body, NativeCompactOutput) else self.body


@dataclass(frozen=True, slots=True, init=False)
class NativeCompactionEvidence:
    _prefix: NativeCompactPrefix | tuple[Mapping[str, Any], ...] = field(repr=False)
    effective_effort: str | None

    def __init__(self, covered_prefix: NativeCompactPrefix | tuple[Mapping[str, Any], ...], effective_effort: str | None):
        object.__setattr__(self, "_prefix", covered_prefix)
        object.__setattr__(self, "effective_effort", effective_effort)

    @property
    def covered_prefix(self) -> tuple[Mapping[str, Any], ...]:
        if isinstance(self._prefix, NativeCompactPrefix):
            return self._prefix.materialize()
        return self._prefix

    def select_prefix(self, successor: NativeCompactionEvidence | None) -> NativeCompactPrefix | list[dict[str, Any]]:
        before = self._prefix
        after = successor._prefix if successor is not None else before
        if isinstance(before, NativeCompactPrefix) and isinstance(after, NativeCompactPrefix):
            return after if before is not after and before.choose_successor(before.handle, after.handle) else before
        if isinstance(before, NativeCompactPrefix) or isinstance(after, NativeCompactPrefix):
            raise LLMTransportError("incompatible compact evidence representations")
        from pal.llm.compaction import compact_covered_preamble
        from pal.shared.json_values import thaw_json
        source = thaw_json(before)
        return source if before is after else compact_covered_preamble(source, thaw_json(after))


class MarkerMode(IntEnum):
    EXPLICIT = 0
    HYBRID = 1


class MarkerLane(IntEnum):
    CONTENT = 0
    OUTPUT = 1


class MarkerRoot(IntEnum):
    INPUT = 0
    MESSAGES = 1


class MarkerLabel(IntEnum):
    STABLE = 0
    ANCHOR_FIXED = 1
    TAIL_CURRENT = 2
    TAIL_PREVIOUS = 3


@dataclass(frozen=True, slots=True)
class NativeCacheMarkerPoint:
    label: MarkerLabel
    lane: MarkerLane
    item: int
    block: int
    message_position: int
    closed_anchor: bool
    message_id: str
    fingerprint: str
    prefix_tokens: int
    parent_item_type: str = ""
    continuity_only: bool = False
    root: MarkerRoot = MarkerRoot.INPUT

    @property
    def path(self) -> tuple[str | int, ...]:
        return self.root.name.lower(), self.item, self.lane.name.lower(), self.block


@dataclass(frozen=True, slots=True)
class NativeCacheMarkerEvidence:
    mode: MarkerMode
    gateway: bool
    lookup_limit: int
    cache_key: str
    estimated_prefix_tokens: int
    estimated_context_tokens: int
    instructions_are_suffix: bool
    points: tuple[NativeCacheMarkerPoint, ...]
    root: MarkerRoot = MarkerRoot.INPUT

    @classmethod
    def read(cls, value: Any) -> NativeCacheMarkerEvidence:
        try:
            if len(value) not in (8, 9):
                raise ValueError("marker evidence extent")
            mode, gateway, limit, key, prefix, context, suffix, raw = value[:8]
            raw_root = value[8] if len(value) == 9 else 0
            if type(raw_root) is not int:
                raise ValueError("marker root")
            evidence_root = MarkerRoot(raw_root)
            mode = MarkerMode(mode)
            if (type(gateway) is not int or gateway not in (0, 1) or type(suffix) is not int or suffix not in (0, 1)
                    or type(limit) is not int or limit not in ((4, 52) if mode is MarkerMode.EXPLICIT else (2,))
                    or not isinstance(key, str) or not re.fullmatch(r"pal-[0-9a-f]{48}", key)
                    or type(prefix) is not int or type(context) is not int or min(prefix, context) < 0
                    or evidence_root is MarkerRoot.INPUT and prefix > context
                    or evidence_root is MarkerRoot.MESSAGES and (suffix or limit > 4)
                    or not isinstance(raw, tuple) or len(raw) > limit):
                raise ValueError("marker evidence header")
            points = []
            for row in raw:
                if len(row) not in (9, 11, 12):
                    raise ValueError("marker evidence point extent")
                label, lane, item, block, position, closed, message, fingerprint, tokens = row[:9]
                parent, continuity = row[9:11] if len(row) >= 11 else ("", 0)
                root = row[11] if len(row) == 12 else 0
                if (type(root) is not int or not isinstance(parent, str) or len(row) >= 11 and not parent
                        or type(continuity) is not int or continuity not in (0, 1) or any(type(n) is not int or n < 0 for n in (item, block, position))
                        or type(closed) is not int or closed not in (0, 1)
                        or not isinstance(message, str) or not message or not isinstance(fingerprint, str)
                        or not re.fullmatch(r"[0-9a-f]{64}", fingerprint) or type(tokens) is not int or not 0 < tokens <= prefix):
                    raise ValueError("marker evidence point")
                points.append(NativeCacheMarkerPoint(MarkerLabel(label), MarkerLane(lane), item, block, position,
                                                     bool(closed), message, fingerprint, tokens, parent, bool(continuity), MarkerRoot(root)))
            paths = tuple(point.path for point in points)
            if (any(point.root is not evidence_root for point in points)
                    or any(point.root is MarkerRoot.MESSAGES and point.lane is not MarkerLane.CONTENT for point in points)
                    or tuple(sorted(set(paths))) != paths):
                raise ValueError("marker evidence order")
            return cls(mode, bool(gateway), limit, key, prefix, context, bool(suffix), tuple(points), evidence_root)
        except (TypeError, ValueError) as exc:
            raise LLMTransportError("invalid native cache marker evidence") from exc


class NativeWireComponent(IntEnum):
    STABLE = 0
    HISTORY = 1
    DYNAMIC = 2
    UNKNOWN = 3
    TOOLS = 4


class NativeWireChange(IntEnum):
    FIRST_REQUEST = 0
    TOOLS_CHANGED = 1
    PARAMETERS_CHANGED = 2
    PREFIX_CHANGED = 3
    DYNAMIC_CHANGED = 4
    HISTORY_APPENDED = 5
    UNCHANGED = 6


@dataclass(frozen=True, slots=True)
class NativeWireDigest:
    hash: str
    bytes: int


@dataclass(frozen=True, slots=True)
class NativeWireComparison:
    reason: NativeWireChange
    prefix_preserved: bool
    dynamic_unchanged: bool | None
    first_different_item: int | None
    first_different_component: NativeWireComponent | None
    compared_units: int
    shared_units_skipped: int
    unit_count: int
    non_dynamic_count: int
    components: tuple[NativeWireDigest, ...]
    parameters_hash: str

    @classmethod
    def read(cls, value: Any) -> NativeWireComparison:
        try:
            reason, preserved, dynamic, item, component, compared, skipped, count, non_dynamic, groups, parameters = value
            reason = NativeWireChange(reason)
            if (type(preserved) is not bool or dynamic is not None and type(dynamic) is not bool
                    or item is not None and (type(item) is not int or item < 0)
                    or any(type(n) is not int or n < 0 for n in (compared, skipped, count, non_dynamic))
                    or non_dynamic > count or not isinstance(groups, tuple) or len(groups) != len(NativeWireComponent)
                    or not isinstance(parameters, str) or not re.fullmatch(r"[0-9a-f]{64}", parameters)):
                raise ValueError("wire description facts")
            components = []
            for digest, size in groups:
                if not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest) or type(size) is not int or size < 2:
                    raise ValueError("wire component digest")
                components.append(NativeWireDigest(digest, size))
            return cls(reason, preserved, dynamic, item, None if component is None else NativeWireComponent(component),
                       compared, skipped, count, non_dynamic, tuple(components), parameters)
        except (TypeError, ValueError) as exc:
            raise LLMTransportError("invalid native wire comparison receipt") from exc

    def diagnostics(self) -> dict[str, Any]:
        result = {"change_reason": self.reason.name.lower(), "prefix_preserved": self.prefix_preserved,
            "first_different_item": self.first_different_item,
            "first_different_component": self.first_different_component.name.lower() if self.first_different_component is not None else None,
            "components": {component.name.lower(): {"hash": digest.hash, "bytes": digest.bytes}
                for component, digest in zip(NativeWireComponent, self.components, strict=True)},
            "parameters_hash": self.parameters_hash, "wire_description_available": True,
            "wire_hash_available": False, "native_wire_compared_units": self.compared_units,
            "native_wire_shared_units_skipped": self.shared_units_skipped, "native_wire_unit_count": self.unit_count}
        if self.dynamic_unchanged is not None:
            result["dynamic_unchanged"] = self.dynamic_unchanged
        return result


@dataclass(frozen=True, slots=True)
class NativeWireDescription:
    pin: NativeIRPin

    def __post_init__(self) -> None:
        if self.pin.kind is not NativeIRPinKind.WIRE_DESCRIPTION:
            raise LLMTransportError("invalid native wire description kind")

    @classmethod
    def from_portable(cls, description: Mapping[str, Any]) -> NativeWireDescription:
        """Cold route transition: import already computed hash metadata, not history."""
        import _pal_native_resident
        try:
            units = tuple((int(NativeWireComponent[region.upper()]), digest, size)
                          for region, digest, size in description["_items"])
            groups = tuple((description["components"][component.name.lower()]["hash"],
                            description["components"][component.name.lower()]["bytes"])
                           for component in NativeWireComponent)
            parameters = description["parameters_hash"]
        except (TypeError, ValueError, AttributeError, KeyError) as exc:
            raise LLMTransportError("invalid portable wire description") from exc
        code, diagnostic, pin = _pal_native_resident.seal_wire_diagnostics(units, groups, parameters)
        if code != 0:
            raise LLMTransportError(f"native wire metadata import refused: {diagnostic}")
        return cls(NativeIRPin(NativeIRPinKind.WIRE_DESCRIPTION, pin))

    def to_portable(self) -> dict[str, Any]:
        """Cold compatibility transition only; the hot comparison never exports units."""
        import _pal_native_resident
        code, diagnostic, facts = _pal_native_resident.read_wire_diagnostics(self.pin.handle)
        if code != 0:
            raise LLMTransportError(f"native wire metadata export refused: {diagnostic}")
        units, groups, parameters = facts
        return {"_items": [(NativeWireComponent(region).name.lower(), digest, size) for region, digest, size in units],
                "components": {component.name.lower(): {"hash": digest, "bytes": size}
                    for component, (digest, size) in zip(NativeWireComponent, groups, strict=True)},
                "parameters_hash": parameters}

    def compare(self, previous: NativeWireDescription | None) -> NativeWireComparison:
        import _pal_native_resident
        code, diagnostic, facts = _pal_native_resident.compare_wire_diagnostics(
            None if previous is None else previous.pin.handle, self.pin.handle)
        if code != 0:
            raise LLMTransportError(f"native wire comparison refused: {diagnostic}")
        return NativeWireComparison.read(facts)


@dataclass(frozen=True, slots=True)
class NativeRecoveryProjectionEvidence:
    left_count: int
    right_count: int
    active_generation: bool
    left: NativeLeftToken | None = None


@dataclass(frozen=True, slots=True)
class NativeStreamReceipt:
    stream_id: int
    wire_bytes: int
    poll_fd: int | None = None
    markers: NativeCacheMarkerEvidence | None = None
    wire_description: NativeWireDescription | None = None
    compact_marker_count: int | None = None
    anthropic: NativeAnthropicEvidence | None = None
    retry_pending: bool = False
    recovery_projection: NativeRecoveryProjectionEvidence | None = None


@dataclass(frozen=True, slots=True)
class NativeAttemptRejected:
    response_id: str
    index: int
    delay_ms: int
    reason_code: int
    failure: NativeFailure


@dataclass(frozen=True, slots=True)
class NativeAttemptOpened:
    response_id: str
    index: int
    wire_bytes: int
    markers: NativeCacheMarkerEvidence | None
    wire_description: NativeWireDescription | None
    anthropic: NativeAnthropicEvidence | None


@dataclass(frozen=True, slots=True)
class NativeActivity:
    http_status: int | None = None
    headers: tuple[tuple[bytes, bytes], ...] = field(default=(), repr=False)
    evidence: NativeProviderEvidence | None = None
    wire_bytes: int | None = None
    previous_parent: bool = False
    first_socket_frame: bool = False


@dataclass(frozen=True, slots=True)
class NativeText:
    text: str
    pin: NativeIRPin | None = field(default=None, compare=False, repr=False)
    preview: NativePreviewReceipt | None = field(default=None, compare=False, repr=False)


@dataclass(frozen=True, slots=True)
class NativeReasoning:
    text: str
    redacted: bool
    pin: NativeIRPin | None = field(default=None, compare=False, repr=False)
    preview: NativePreviewReceipt | None = field(default=None, compare=False, repr=False)


@dataclass(frozen=True, slots=True)
class NativeTool:
    call: ToolCallIR
    pin: NativeIRPin | None = field(default=None, compare=False, repr=False)
    preview: NativePreviewReceipt | None = field(default=None, compare=False, repr=False)


@dataclass(frozen=True, slots=True)
class NativeItem:
    item_id: str
    kind: int
    tool_call_id: str | None
    pin: NativeIRPin | None = field(default=None, compare=False, repr=False)
    preview: NativePreviewReceipt | None = field(default=None, compare=False, repr=False)
    linked_call: ToolCallIR | None = None


@dataclass(frozen=True, slots=True)
class NativeComplete:
    response: LLMResponseIR
    evidence: NativeProviderEvidence | None = None
    diagnostic_frames: NativeDiagnosticFrames | None = field(default=None, repr=False, compare=False)


@dataclass(frozen=True, slots=True)
class NativeKeepaliveCompleted:
    evidence: NativeProviderEvidence


@dataclass(frozen=True, slots=True)
class NativeCancelled:
    pass


def read_native_preview(pin: NativeIRPin) -> tuple[ContentPartIR, ...]:
    import _pal_native_resident
    if pin.kind is not NativeIRPinKind.ASSISTANT_PREVIEW:
        raise LLMTransportError("invalid native preview kind")
    code, diagnostic, payload = _pal_native_resident.read_preview_parts(pin.handle)
    if code != 0:
        raise LLMTransportError(f"native preview read refused: {diagnostic}")
    return tuple(part_from_payload(part) for part in json.loads(payload))



def read_native_preview_commits(pin: NativeIRPin) -> tuple[Mapping[str, Any], ...]:
    import _pal_native_resident
    if pin.kind is not NativeIRPinKind.ASSISTANT_PREVIEW:
        raise LLMTransportError("invalid native preview kind")
    code, diagnostic, payload = _pal_native_resident.read_preview_commits(pin.handle)
    if code != 0:
        raise LLMTransportError(f"native preview commitment read refused: {diagnostic}")
    items = json.loads(payload)
    if (type(items) is not list or any(type(item) is not dict or set(item) != {"item_id", "item_kind"}
            or type(item["item_id"]) is not str or not item["item_id"]
            or item["item_kind"] not in ("message", "reasoning", "tool_call", "unknown") for item in items)
            or len({item["item_id"] for item in items}) != len(items)):
        raise LLMTransportError("invalid native preview commitment list")
    return tuple(items)


NativeObservation = NativeAttemptRejected | NativeAttemptOpened | NativeActivity | NativeText | NativeReasoning | NativeTool | NativeItem | NativeComplete | NativeCancelled | NativeFailure | NativeCounted | NativeSourceTier | NativeCompactCount | NativeCompactionProposal | NativeKeepaliveCompleted

MessageSlot = tuple[int, str, object]
InlineEnvelope = str | tuple[str, tuple[MessageSlot, ...]] | tuple[str, tuple[MessageSlot, ...], object]
BudgetSurfaceWire = tuple[str, tuple[MessageSlot, ...], object | None, float | None, str, str | None, str, str]
BudgetEnvelope = InlineEnvelope | BudgetSurfaceWire
RequestValue = tuple[str, InlineEnvelope, int] | tuple[str, InlineEnvelope, int, object] | tuple[str, InlineEnvelope, int, object | None, object]
Tagged = tuple[int, Any]
BudgetValue = (tuple[str, str, NativeBoundaryValue, str, tuple[object, ...], BudgetEnvelope, ReplayGuardWire]
               | tuple[str, str, NativeBoundaryValue, str, tuple[object, ...], BudgetEnvelope, ReplayGuardWire, object]
               | tuple[str, str, NativeBoundaryValue, str, tuple[object, ...], BudgetEnvelope, ReplayGuardWire, object | None, object])
BudgetReceiptValue = tuple[int, str, int, int, int, bool, bool, bool, int]
SwitchAdviceFacts = tuple[str, str, bool, bool, bool, bool, int, int, int]
SwitchAssessmentValue = tuple[BudgetValue, BudgetValue, SwitchAdviceFacts]
SwitchAssessmentReceipt = tuple[int, str, int, tuple[bool, bool, int, int], int, int]

BudgetAdviceValue = tuple[bool, int, int]
BudgetPlanValue = (tuple[BudgetReceiptValue, int, int, int, bool, object | None]
                   | tuple[BudgetReceiptValue, int, int, int, bool, object | None, BudgetAdviceValue | None])
MountValue = tuple[str, str, str, str, str, str, str, str, tuple[tuple[str, str], ...], bool, str, str]
MountWireValue = MountValue | MountPinValue


OpeningValue = tuple[object, MountWireValue, int, bool, tuple[str, str, int] | None, int, str, tuple[object, ...], object | None]


class NativeInputLayout(NamedTuple):
    skip: int = 0
    preamble: str = ""
    leading: tuple[object, ...] = ()
    active: object | None = None


AuxiliaryValue = tuple[RequestValue, int, int, int, MountWireValue | None, bool, tuple[str, str, int] | None]


class RecoveryAction(IntEnum):
    INVALID = 0
    ORIGINAL = 1
    SANITIZE_ONLY = 2
    PROBE_ESCALATION = 3
    SANITIZE_FRAGMENT = 4
    PROBE_CONTINUATION = 5
    SUBMIT_ESCALATION = 6
    SUBMIT_CONTINUATION = 7
    MERGE_SUCCESS = 8
    MERGE_COMMITTED = 9
    MERGE_EXHAUSTED = 10
    COMPLETE = 11
    ABORTED = 12


class RecoveryBudgetSource(IntEnum):
    LOCAL = 0
    PROVIDER = 1
    CONSERVATIVE = 2


@dataclass(frozen=True, slots=True)
class NativeRecoveryBudgetReceipt:
    ticket: int
    admitted: bool
    estimate: int
    target: int
    estimate_high: int
    premium: bool
    source: RecoveryBudgetSource
    count_failure: NativeFailure | None = None
    instruction_id: str = ""


@dataclass(frozen=True, slots=True)
class NativeRecoveryProposal:
    attempt: int
    upper: int
    instruction_id: str
    permit: object
    previous: LLMResponseIR | None


@dataclass(frozen=True, slots=True)
class NativeTerminalUsage:
    code: BudgetCode
    published: bool


@dataclass(frozen=True, slots=True)
class NativeGenerationSettled:
    accepted: bool
    usage: NativeTerminalUsage


@dataclass(frozen=True, slots=True)
class NativeRecoveryFinished:
    response: LLMResponseIR | None
    event: int
    escalated: bool
    attempt: int
    upper: int
    usage: NativeTerminalUsage


RecoveryStep = tuple[int, int, int, int]
RecoveryFragmentValue = tuple[object, tuple[str, ...]]
RecoveryOptionsWire = tuple[bool, object | None]


class NativeRecoveryTransaction(Protocol):
    def step(self) -> RecoveryStep: ...
    def budget(self, ticket: int, allowed: bool) -> RecoveryStep: ...
    def accepted(self, ticket: int, value: RecoveryFragmentValue) -> RecoveryStep: ...
    def sanitized(self, ticket: int, value: RecoveryFragmentValue) -> RecoveryStep: ...
    def merged(self, ticket: int, value: RecoveryFragmentValue) -> RecoveryStep: ...
    def abort(self, ticket: int) -> RecoveryStep: ...
    def transform(self, ticket: int) -> object | None: ...
    def permit(self, ticket: int) -> object | None: ...
    def probe(self, ticket: int) -> object | None: ...
    def finish_probe(self, ticket: int) -> object | None: ...


KeepaliveTermsValue = tuple[float, float, float, float, int, int]
KeepaliveUsageValue = tuple[int, int, int, int, int, bool, bool, bool, bool, bool, float]
KeepaliveAccountCommand = tuple[int, int, str, str, float, float, KeepaliveTermsValue, KeepaliveUsageValue, bool, str, str] | tuple[int, int, str, str, float, float, KeepaliveTermsValue, KeepaliveUsageValue, bool, str, str, int]
KeepaliveAccountValue = tuple[int, bool, int, int, int, int, int, int, float, float, float, KeepaliveTermsValue, int, str, bool, bool, bool]
ColdBindingValue = tuple[str, tuple[str, ...], bool, bool, int]
BindingPolicyCommand = (tuple[str, str, str, str, str, str, int, int, str, str, int]
                        | tuple[str, str, str, str, str, str, int, int, str, str, int, bool, str]
                        | tuple[str, str, str, str, str, str, int, int, str, str, int, bool, str, ColdBindingValue])
BindingMarkerValue = tuple[bool, int]
BindingEconomicValue = tuple[bool, int, int, float, float, float, str]
BindingRouteValue = tuple[str, str, int, int, int]
BindingPolicyValue = tuple[int, int, bool, str, str, str, str, str, str, str, BindingMarkerValue | None, BindingEconomicValue | None, str, BindingRouteValue]
ColdBindingPolicyValue = tuple[str, str, str, HistoryAdmissionValue, tuple[bool, bool, bool, bool, bool], int, tuple[bool, int, int], str, bool]
TypedBindingPolicyValue = tuple[BindingPolicyValue, tuple[str, ...] | None, tuple[tuple[str, tuple[str, ...]], ...], str, ColdBindingPolicyValue | None]
BoundBindingPolicyKey = tuple[int, str, int, int, str | None, bool, tuple[bool, int] | None]


@dataclass(frozen=True, slots=True)
class _BoundBindingPolicyCommand:
    # Strong ownership prevents the identity key from being reused for a
    # different spec. The spec is the existing sealed immutable value.
    spec: LLMEndpointSpec
    command: BindingPolicyCommand



@dataclass(frozen=True, slots=True)
class NativeRoutePolicy:
    counter: WireShape | None
    compact: str
    physical_window: int
    max_input: int | None
    standard_input: int | None


@dataclass(frozen=True, slots=True)
class NativeColdBindingPolicy:
    history: NativeHistoryAdmission
    instructions: tuple[bool, bool, bool, bool, bool]
    reasoning_context: int
    recovery: tuple[bool, int, int]
    mount_options: str
    compact_scope: bool


@dataclass(frozen=True, slots=True)
class NativeBindingPolicy:
    mode: str
    dialect: str
    profile_id: str
    strategy: str
    affinity: str
    affinity_profile: str
    marker: BindingMarkerValue | None
    economic: BindingEconomicValue | None
    wire_options: Mapping[str, Any]
    route: NativeRoutePolicy
    effort_append_from: Mapping[str, tuple[str, ...]] = field(default_factory=dict)
    effort_allowed_levels: tuple[str, ...] | None = None
    replay_assembly: ReplayAssemblyFacts | None = None
    cold: NativeColdBindingPolicy | None = None

    @property
    def supports_effort_updates(self) -> bool:
        return bool(self.effort_append_from)

    def instruction_facts(self, shape: WireShape | str) -> dict[str, bool]:
        """Project the selected assembly's effective codec flags, not model presets."""
        if self.cold is not None:
            return dict(zip(PUBLIC_INSTRUCTION_FACTS, self.cold.instructions))
        def flag(name: str) -> bool:
            value = self.wire_options.get(name, False)
            if type(value) is not bool:
                raise LLMTransportError(f"invalid native instruction policy receipt: {name}")
            return value

        instructions = flag("instructions")
        responses = shape == WireShape.OPENAI_RESPONSE
        return {
            "supports_request_instructions": instructions,
            "supports_response_instructions": responses and instructions,
            "supports_suffix_instructions": responses and instructions and flag("instructions_are_suffix"),
            "supports_turn_scoped_instructions": shape == WireShape.ANTHROPIC_MESSAGES and flag("turn_scoped_instructions"),
            "supports_interaction_instructions": shape == WireShape.GEMINI_INTERACTIONS and instructions,
        }

_SelectedCatalogueCommand = tuple[
    dict[str, Any], str, str, str, bool,
    tuple[str, str, ReplayBindings, tuple[str, ...]],
    tuple[tuple[tuple[str, tuple[str, ...]], ...], tuple[str, ...] | None, BindingRouteValue, str,
          HistoryAdmissionValue, tuple[bool, bool, bool, bool, bool], int, tuple[bool, int, int]],
]
_SelectedCatalogueCompiler = Callable[[_SelectedCatalogueCommand], tuple[int, CatalogEndpointFacts | None]]
_MountOptionsCommand = tuple[str, tuple[str, str, str], str, ReplayBindings, tuple[tuple[str, str], ...], str, bool, bool]
_MountOptionsCompiler = Callable[[_MountOptionsCommand], tuple[int, str]]
SelectedCatalogueRow = tuple[Literal["native-cold.v1"], _SelectedCatalogueCommand]
CatalogueCandidateRow = SelectedCatalogueRow | CatalogEndpointFacts
CatalogueCandidateUpdate = tuple[int, tuple[CatalogueCandidateRow, ...]]


CacheLifetimeCommand = tuple[str, str, str, str, str, str, str, tuple[str, ...], int | None, bool]
CacheLifetimeValue = tuple[int, int, int, int, KeepaliveTermsValue | None]
CacheReminderCommand = tuple[int, str, str, str, str, str, str, str, int, int, float, float, str, bool, int, int]
CacheReminderValue = tuple[int, bool, bool, bool, str, str, str, str, int, str, int, float, str]
CatalogueReminderReceipt = tuple[int, int, int, CacheReminderValue]


@dataclass(frozen=True, slots=True)
class NativeCacheLifetime:
    ttl_seconds: int
    ttl_source: str
    paid: KeepaliveTermsValue | None


@dataclass(frozen=True, slots=True)
class NativeCarrierSettlement:
    keepalive_token: NativeKeepaliveToken


class NativeModelBinding(Protocol):
    def resolve_configured_effort(self, value: EffortQuery) -> EffortReceipt: ...
    def resolve_configured_effort_batch(self, value: tuple[EffortQuery, ...]) -> EffortBatchReceipt: ...
    def apply_settings(self, value: SettingsCommand) -> SettingsReceipt: ...
    def snapshot_settings(self, value: SettingsSnapshotCommand) -> SettingsSnapshotReceipt: ...
    def cache_configuration(self, value: CacheConfigurationCommand) -> CacheConfigurationReceipt: ...
    def selection_settings(self, value: SelectionCommand) -> SelectionReceipt: ...
    def configure_catalog(self, value: CatalogueCandidateUpdate) -> CatalogReceiptValue: ...
    def catalog_replay_policy(self, value: CatalogReplayQuery) -> CatalogReplayReceipt: ...
    def select_catalogue_route(self, value: CatalogueRouteQuery) -> CatalogueRouteReceipt: ...
    def read_catalogue_view(self, generation: int) -> CatalogueViewReceipt: ...
    def read_catalogue_cache_snapshot(self, generation: int) -> CatalogueCacheReceipt: ...
    def read_catalogue_reminder(self, value: tuple[int, float]) -> CatalogueReminderReceipt: ...
    def read_catalogue_metadata(self, value: CatalogueRouteQuery) -> CatalogueMetadataReceipt: ...
    def capture_catalogue_settings(self, value: CatalogueSettingsQuery) -> CatalogueSettingsReceipt: ...
    def read_catalogue_output(self, value: CatalogueOutputQuery) -> CatalogueOutputReceipt: ...
    def read_catalogue_effort(self, value: CatalogueEffortRead) -> CatalogueEffortReadReceipt: ...
    def write_catalogue_effort(self, value: CatalogueEffortCommit) -> CatalogueEffortReceipt: ...
    def compile_catalog_policy(self, value: CatalogPolicyQuery) -> CatalogPolicyReceipt: ...
    def assess_catalogue_switch(self, value: CatalogueSwitchQuery) -> CatalogueSwitchReceipt: ...
    def prepare_catalogue_request(self, value: CataloguePreparationValue) -> CataloguePreparedValue: ...
    def prepare_selection(self, value: SelectionPrepareValue) -> SelectionTransactionValue: ...
    def commit_selection(self, value: SelectionCommitValue) -> SelectionTransactionValue: ...
    def finish_selection(self, value: SelectionFinishValue) -> SelectionTransactionValue: ...
    def read_endpoint_catalog(self, enabled_only: bool) -> EndpointCatalogReceipt: ...
    def read_endpoint_catalog_revision(self, query: EndpointRevisionQuery) -> EndpointRevisionReceipt: ...
    def apply_usage(self, value: UsageCommand) -> UsageReceipt: ...
    def status(self) -> tuple[int, int]: ...
    def keepalive_account(self, command: KeepaliveAccountCommand) -> KeepaliveAccountValue: ...
    def binding_policy(self, command: BindingPolicyCommand) -> BindingPolicyValue: ...
    def typed_binding_policy(self, command: BindingPolicyCommand) -> TypedBindingPolicyValue: ...
    def cache_lifetime(self, command: CacheLifetimeCommand) -> CacheLifetimeValue: ...
    def cache_reminder(self, command: CacheReminderCommand) -> CacheReminderValue: ...
    def cache_anchor(self, query: tuple[str, str, bool]) -> Tagged: ...
    def mount(self, value: MountWireValue) -> tuple[int, int, int, int]: ...
    def retire(self, endpoint: str) -> tuple[int, int]: ...
    def retain(self, endpoints: tuple[str, ...]) -> tuple[int, int]: ...
    def recover_transform(self, value: object) -> Tagged: ...
    def generation_call(self, value: GenerationCallCommandValue) -> tuple[int, int, int, str, int, bool]: ...
    def finish_catalogue_generation(self, value: tuple[object, RecoveryIntent, RecoveryFragmentValue, bool, int]) -> Tagged: ...
    def start_recovery_program(self, value: tuple[object, RecoveryIntent, RecoveryFragmentValue, bool]) -> Tagged: ...
    def advance_recovery_program(self, value: tuple[int, int, bool, bool, RecoveryFragmentValue | None]) -> Tagged: ...
    def abort_recovery_program(self, value: int) -> Tagged: ...
    def prepare_recovery_budget(self, value: tuple[object, int, bool]) -> Tagged: ...
    def finish_recovery_budget(self, value: tuple[object, bool]) -> Tagged: ...
    def generate_recovery(self, value: tuple[RecoveryOptionsWire, str, bool, int, bool, CacheScopeWireValue | None, GenerationContextWire]) -> Tagged: ...
    def generate(self, value: tuple[RequestValue, str, bool, str, MountWireValue | None, bool, tuple[str, str, int] | None] | tuple[RequestValue, str, bool, str, MountWireValue | None, bool, tuple[str, str, int] | None, CacheScopeWireValue] | tuple[RequestValue, str, bool, str, MountWireValue | None, bool, tuple[str, str, int] | None, CacheScopeWireValue | None, GenerationContextWire] | tuple[RequestValue, str, bool, str, MountWireValue | None, bool, tuple[str, str, int] | None, CacheScopeWireValue | None, GenerationContextWire, tuple[int, int]] | tuple[RequestValue, str, bool, str, MountWireValue | None, bool, tuple[str, str, int] | None, CacheScopeWireValue | None, GenerationContextWire, tuple[int, int], RecoveryOptionsWire]) -> Tagged: ...
    def prepare_aux(self, value: AuxiliaryValue) -> Tagged: ...
    def prepare_generation(self, value: tuple[tuple[BudgetValue, BudgetLimits], bool]) -> tuple[tuple[BudgetPlanValue, object | None], object | None]: ...
    def prepare_compact_generation(self, value: tuple[tuple[BudgetValue, BudgetLimits], bool, bool] |
                                   tuple[tuple[BudgetValue, BudgetLimits], bool, bool, tuple[str, str, str]]) -> Tagged: ...
    def describe_retained_input(self, value: OpeningValue) -> Tagged: ...
    def begin_compact(self, value: tuple[object, bool, bool]) -> Tagged: ...
    def advance_compact_program(self, value: tuple[int, OpeningValue | None, int, bool, bool, bool]) -> Tagged: ...
    def describe_owned_compact_pair(self, value: tuple[OpeningValue, OpeningValue | None, int]) -> Tagged: ...
    def open_owned_compact(self, value: tuple[OpeningValue, int, int]) -> Tagged: ...
    def open_compact_count(self, value: tuple[OpeningValue, int, int]) -> Tagged: ...
    def open_catalogue_successor(self, value: tuple[int, MountWireValue, int, bool]) -> Tagged: ...
    def open_owned_successor(self, value: tuple[int, MountWireValue, tuple[str, NativeBoundaryValue, ReplayGuardWire, BudgetLimits], int, bool]) -> Tagged: ...
    def control_compact(self, value: tuple[int, int, bool]) -> CompactStep: ...
    def finalize_catalogue_compact(self, value: int) -> Tagged: ...
    def complete_compact_replay(self, value: tuple[int, bool | None]) -> Tagged: ...
    def finish_compact(self, value: tuple[int, bool]) -> bool: ...
    def open_source_price(self, value: OpeningValue) -> Tagged: ...
    def prepare_retained_aux(self, value: tuple[OpeningValue, int, int, int]) -> Tagged: ...
    def generate_retained(self, value: tuple[OpeningValue, str, bool] | tuple[OpeningValue, str, bool, CacheScopeWireValue] | tuple[OpeningValue, str, bool, CacheScopeWireValue | None, GenerationContextWire] | tuple[OpeningValue, str, bool, CacheScopeWireValue | None, GenerationContextWire, tuple[int, int]] | tuple[OpeningValue, str, bool, CacheScopeWireValue | None, GenerationContextWire, tuple[int, int], RecoveryOptionsWire]) -> Tagged: ...
    def open_retained_count(self, value: OpeningValue) -> Tagged: ...
    def prepare_budget_count(self, value: tuple[AuxiliaryValue, object]) -> Tagged: ...
    def prepare_left(self, value: tuple[tuple[str, str, int], bool, str | tuple[str, tuple[MessageSlot, ...]]]) -> tuple[int, str, int, int]: ...
    def forget_left(self, value: tuple[str, str, int]) -> tuple[int, str, int, int]: ...
    def measure_budget(self, value: BudgetValue) -> BudgetReceiptValue: ...
    def measure_switch_advice(self, value: SwitchAssessmentValue) -> SwitchAssessmentReceipt: ...
    def plan_budget(self, value: tuple[BudgetValue, BudgetLimits]) -> BudgetPlanValue: ...
    def plan_count_request(self, value: tuple[BudgetValue, BudgetLimits]) -> BudgetPlanValue: ...
    def plan_generation_budget(self, value: tuple[BudgetValue, BudgetLimits]) -> tuple[BudgetPlanValue, object | None]: ...
    def remember_usage(self, value: tuple[object, object, int, NativeBoundaryValue]) -> BudgetReceiptValue: ...
    def remember_budget(self, value: tuple[BudgetValue, object, int]) -> BudgetReceiptValue: ...
    def synchronize_left(self, value: tuple[tuple[str, str, int], str, tuple[object, ...]]) -> tuple[int, str, int, int]: ...
    def next(self, number: int) -> Tagged: ...
    def begin_delay(self, milliseconds: int) -> tuple[int, int, int, int]: ...
    def take_delay(self, number: int) -> tuple[int, int, int, int]: ...
    def cancel_delay(self, number: int) -> tuple[int, int]: ...
    def begin_poll(self, number: int) -> tuple[tuple[int, int], int]: ...
    def begin_presentation_poll(self, number: int) -> tuple[tuple[int, int], int]: ...
    def take_poll(self, key: tuple[int, int]) -> tuple[tuple[int, int], Tagged | None]: ...
    def take_presentation_poll(self, key: tuple[int, int]) -> tuple[tuple[int, int], Tagged | None]: ...
    def close_poll(self, number: int) -> tuple[int, int]: ...
    def cancel(self, number: int) -> Tagged: ...
    def close_stream(self, number: int) -> Tagged: ...
    def accept_stream(self, number: int) -> Tagged: ...
    def prepare_keepalive(self, value: tuple[int, str, int, bool]) -> Tagged: ...
    def drop_keepalive(self, token: int) -> Tagged: ...
    def configure_secrets(self, value: tuple[str, str, str]) -> Tagged: ...
    def user_selected(self, value: tuple[str, str, str, str, str, str, str, str, str]) -> Tagged: ...
    def activate_endpoint(self, endpoint: str) -> Tagged: ...
    def retire_cache_turn(self, turn: str) -> Tagged: ...
    def count(self, value: RequestValue) -> Tagged: ...
    def compact(self, value: tuple[RequestValue, int]) -> Tagged: ...
    def shutdown(self) -> tuple[int, int, bool]: ...


class RequestPolicyCode(IntEnum):
    OK = 0
    CONFIGURED_LEVEL_REQUIRED = 1
    INVALID_SNAPSHOT = 2
    INVALID_LEVEL = 3
    UNSUPPORTED_CONTEXT = 4
    UNSUPPORTED_BUDGET = 5
    INVALID_BUDGET = 6
    INVALID_LIMITS = 7


RequestPolicyValue = tuple[int, int, bool, bool, int, int, int, int, int, bool, int, int]
RequestPolicyDecision = tuple[int, int, int, int, int]
RetainedPolicyDecision = tuple[int, int, int, int, int, object | None]
CatalogPolicyRequest = tuple[int, int, int, int, bool, int, int]
CatalogPolicyQuery = tuple[str, str, int, CatalogPolicyRequest, int | None, bool, str, bool | None]
CatalogPolicyReceipt = tuple[int, SettingsReceipt, RetainedPolicyDecision, ReplayPinValue | None]
PreparedBudgetValue = tuple[tuple[BudgetPlanValue, object | None], object | None]
CataloguePreparationValue = tuple[CatalogPolicyQuery, tuple[BudgetValue, NativeCatalogueBudgetLimits], bool, bool, bool, bool, tuple[bool, bool, tuple[str, str, str] | None] | None, int]
CataloguePreparedValue = tuple[CatalogPolicyReceipt, PreparedBudgetValue | None, int, tuple[Any, ...] | None]
CatalogueSwitchQuery = tuple[CatalogPolicyQuery, tuple[BudgetValue, NativeCatalogueBudgetLimits], BudgetValue | None, bool, bool]
CatalogueSwitchReceipt = tuple[CatalogPolicyReceipt, SwitchAssessmentReceipt | None]
EffortSettingInput = tuple[tuple[str, ...], tuple[str, ...] | None, str, str]
EffortSettingDecision = tuple[int, str | None, bool]



class CompactAction(IntEnum):
    REFUSED = 0
    PREPARE_PENDING = 1
    COUNT_PENDING = 2
    DESCRIBE = 3
    SUBMIT = 4
    VERIFY_SUCCESSOR = 5
    COMPLETE = 6
    CHECK_BINDING = 7


class CompactControl(IntEnum):
    DESCRIBED = 0
    SUBMITTED = 1
    CHECK_BINDING = 2
    COMPLETE_BINDING = 3


CompactStep = tuple[int, int, str]


class NativeCompactAdmission(Protocol):
    def source(self, count: int, target: int) -> CompactStep: ...
    def pending(self, estimate: int, target: int) -> CompactStep: ...
    def pending_count(self, count: int) -> CompactStep: ...
    def described(self) -> CompactStep: ...
    def submitted(self) -> CompactStep: ...
    def successor(self, count: int, target: int, same_adapter: bool) -> CompactStep: ...
    def failed(self, possibly_submitted: bool) -> bool: ...


class NativeModelModule(Protocol):
    MODEL_SELECTION_SETTINGS_ENABLED: int
    MODEL_SELECTION_TRANSACTION_ENABLED: int
    MODEL_ENDPOINT_CONFIGURATION_ENABLED: int
    MODEL_SETTINGS_STORE_ENABLED: int
    MODEL_SETTINGS_SNAPSHOT_ENABLED: int
    MODEL_CACHE_CONFIGURATION_ENABLED: int
    MODEL_EFFORT_SETTINGS_OWNER_ENABLED: int
    MODEL_EFFORT_SETTINGS_BATCH_ENABLED: int
    MODEL_ENDPOINT_CATALOG_ENABLED: int
    MODEL_CATALOGUE_VIEW_ENABLED: int
    MODEL_CATALOGUE_CACHE_SNAPSHOT_ENABLED: int
    MODEL_CATALOGUE_REMINDER_ENABLED: int
    MODEL_CATALOGUE_METADATA_ENABLED: int
    MODEL_ENDPOINT_CATALOG_REVISION_ENABLED: int
    MODEL_USAGE_LEDGER_ENABLED: int
    MODEL_SWITCH_ASSESSMENT_ENABLED: int
    MODEL_BINDING_POLICY_ENABLED: int
    MODEL_CACHE_LIFETIME_ENABLED: int
    def compile_model_retry_policy(self, value: tuple[int, int, int, int, int, bool, bool, bool, int, int, int]) -> tuple[int, bool, bool, int]: ...
    MODEL_RETRY_POLICY_ENABLED: int
    def compile_model_recovery_policy(self, value: RecoveryPolicyInput) -> tuple[bool, int, int]: ...
    def model_recovery_committed_tools(self, value: object) -> bool: ...
    MODEL_RETRY_DELAY_ENABLED: int
    MODEL_LOGICAL_RETRY_ENABLED: int
    MODEL_RECOVERY_TRANSFORM_ENABLED: int
    MODEL_RECOVERY_TRANSACTION_ENABLED: int
    MODEL_RECOVERY_BINDING_ENABLED: int
    MODEL_RECOVERY_REQUEST_ENABLED: int
    MODEL_RECOVERY_BUDGET_ENABLED: int
    MODEL_RECOVERY_PROGRAM_ENABLED: int
    def RecoveryTransaction(self, endpoint: str, policy: RecoveryPolicyInput | RecoveryIntent, first: RecoveryFragmentValue, discard: bool, binding: object | None) -> NativeRecoveryTransaction: ...
    def resolve_effort_setting(self, value: EffortSettingInput) -> EffortSettingDecision: ...
    def compile_request_policy(self, value: RequestPolicyValue) -> RequestPolicyDecision: ...
    def compile_retained_request_policy(self, value: RequestPolicyValue) -> RetainedPolicyDecision: ...
    def CompactAdmission(self, window: int, maximum: int, standard: int, pending: bool, tail: bool) -> NativeCompactAdmission: ...
    def select_compact_prefix(self, source: object, successor: object) -> bool: ...
    def read_compact_prefix(self, pin: object) -> str: ...
    def seal_compact_marker(self, source: object, successor: object, facts: tuple[str, str, str, str, str | None, str | None]) -> Tagged: ...
    def bound_compact_marker(self, pin: object, count: int) -> Tagged: ...
    def read_compact_marker_fields(self, pin: object) -> str: ...
    def read_compact_marker_prefix(self, pin: object) -> str: ...
    def prepare_model_mount(self, value: MountValue) -> MountPinValue: ...
    def prepare_replay_policy(self, value: ReplayPolicyValue) -> ReplayPinValue: ...
    MODEL_REPLAY_GUARD_PIN_ENABLED: int
    MODEL_BUDGET_SURFACE_ENABLED: int
    MODEL_BOUNDARY_PROFILE_ENABLED: int
    MODEL_BATCH_SERIES_ENABLED: int
    MODEL_PRESENTATION_POLL_ENABLED: int
    MODEL_FILTERED_PRESENTATION_POLL_ENABLED: int
    MODEL_MOUNT_PIN_ENABLED: int
    MODEL_COMPACT_SUCCESSOR_ENABLED: int
    MODEL_COMPACT_REPLAY_OWNER_ENABLED: int
    MODEL_COMPACT_MARKER_ENABLED: int
    MODEL_COMPACT_PREPARE_ENABLED: int
    MODEL_COMPACT_SUBMIT_ENABLED: int
    MODEL_COMPACT_OWNER_ENABLED: int
    MODEL_SOURCE_PRICE_ENABLED: int
    MODEL_AUX_INPUT_ENABLED: int
    MODEL_COMPACT_SLOTS_ENABLED: int
    MODEL_PINNED_MESSAGE_SLOTS_ENABLED: int
    MODEL_GENERATE_INPUT_ENABLED: int
    MODEL_USAGE_PREFIX_ENABLED: int
    MODEL_COUNT_INPUT_ENABLED: int
    MODEL_BUDGET_COUNT_ENABLED: int
    MODEL_INITIAL_COUNT_SETTLEMENT_ENABLED: int
    MODEL_ANCHOR_SOURCE_ENABLED: int
    HISTORY_RANGE_COMPOSITION_ENABLED: int
    HISTORY_COMPACT_PROJECTION_FACTS_ENABLED: int
    def compose_history_ranges(self, ranges: tuple[tuple[object, object, int, int, None], ...]) -> tuple[int, str, tuple[str, ...], object, object, tuple[bool, bool, bool, bool, tuple[tuple[str, str, str], ...], bool]]: ...
    def read_compact_input(self, pin: object) -> tuple[int, str, str]: ...
    def compact_conversation_ids(self, pin: object) -> tuple[int, str, int, tuple[str, ...]]: ...
    MODEL_BUDGET_POLICY_ENABLED: int
    MODEL_SERVICE_ENABLED: int
    MODEL_ROUTE_ORIGIN_ENABLED: int
    MODEL_REPLAY_COMPATIBILITY_VIEW_ENABLED: int
    MODEL_CATALOGUE_FACTS_ENABLED: int
    MODEL_MOUNT_OPTIONS_ENABLED: int
    def compile_model_mount_options(self, value: _MountOptionsCommand) -> tuple[int, str]: ...
    def compile_model_catalogue_facts(self, value: _SelectedCatalogueCommand) -> tuple[int, CatalogEndpointFacts | None]: ...
    MODEL_TYPED_BINDING_POLICY_ENABLED: int
    MODEL_ROOT_INSTRUCTIONS_ENABLED: int
    MODEL_SHAPE_POLICY_ENABLED: int
    MODEL_ANTHROPIC_SCOPE_ENABLED: int
    MODEL_ANTHROPIC_WIRE_DIAGNOSTICS_ENABLED: int
    MODEL_ANTHROPIC_ACCEPTANCE_ENABLED: int
    MODEL_ANTHROPIC_PROVIDER_EVIDENCE_ENABLED: int
    MODEL_GEMINI_PROVIDER_EVIDENCE_ENABLED: int
    MODEL_GENERATION_CONTEXT_ENABLED: int
    MODEL_TRANSPORT_RETIREMENT_ENABLED: int
    MODEL_SECRET_STORE_ENABLED: int
    MODEL_SUBSCRIPTION_ACCESS_ENABLED: int
    MODEL_USER_SELECTION_ENABLED: int
    MODEL_VISION_PROJECTION_ENABLED: int
    MODEL_ANTHROPIC_SCOPE_RETIREMENT_ENABLED: int
    MODEL_ANTHROPIC_LEDGER_OBSERVATION_ENABLED: int
    MODEL_ANTHROPIC_KEEPALIVE_HOST_ENABLED: int
    MODEL_ANTHROPIC_COMPACT_CLAIM_ENABLED: int
    MODEL_AUTOMATIC_CACHE_ENABLED: int
    MODEL_RESPONSE_MARKER_EVIDENCE_ENABLED: int
    MODEL_RESPONSE_PROVIDER_EVIDENCE_ENABLED: int
    MODEL_RESPONSE_COMPLETE_EVIDENCE_ENABLED: int
    MODEL_WIRE_DIAGNOSTICS_ENABLED: int
    MODEL_COMPACT_CACHE_MARKERS_ENABLED: int
    MODEL_MARKER_AUX_MOUNT_ENABLED: int
    __file__: str
    def settle_budget_count(self, value: tuple[object, int | None]) -> tuple[int, int, int, int, bool]: ...
    def ModelHost(self, capacity: int) -> NativeModelBinding: ...


def _failure(value: tuple[Any, ...]) -> NativeFailure:
    if len(value) not in (6, 7, 8):
        raise LLMTransportError("invalid native failure receipt")
    kind, extent, diagnostic, status, detail, ir_error = value[:6]
    evidence = NativeProviderEvidence.read(json.loads(value[6])) if len(value) >= 7 and value[6] is not None else None
    access = None
    if len(value) == 8:
        profile, code, parameter, request_id, access_status, retryable, pause = value[7]
        access = NativeAccessEvidence(profile, code, parameter, request_id, access_status, retryable, AccessPauseReceipt(pause))
    return NativeFailure(FailureKind(kind), SubmissionExtent(extent), diagnostic, status, json.loads(detail), ir_error, evidence, access=access)


def _tagged(value: Tagged) -> Any:
    kind, payload = value
    if kind == 0:
        return payload
    if kind == 1:
        raise NativeModelError(_failure(payload))
    raise LLMTransportError("invalid native model receipt tag")


CompactDescriptionInput = tuple[LLMRequestIR, NativeGenerationInput, EndpointConfiguration, NativeLeftToken | None, NativeInputLayout]


@dataclass(frozen=True, slots=True)
class NativeCompactNeedPending:
    pass


@dataclass(frozen=True, slots=True)
class NativeCompactSubmitReady:
    pass


@dataclass(frozen=True, slots=True)
class NativeCompactFinished:
    result: tuple[ReplayEnvelope, int, dict[str, Any]]


NativeCompactProgramResult = NativeStreamReceipt | NativeCompactNeedPending | NativeCompactSubmitReady | NativeCompactFinished


_AnchorRanges = tuple[tuple[object, object, int, int, None], ...]
_AnchorRangeReceipt = tuple[int, str, tuple[str, ...], object, object,
                            tuple[bool, bool, bool, bool, tuple[tuple[str, str, str], ...], bool]]


@dataclass(frozen=True, slots=True)
class NativeAnchorSourceContract:
    compose: Callable[[_AnchorRanges], _AnchorRangeReceipt]
    read: Callable[[object], tuple[int, str, str]]
    conversation_ids: Callable[[object], tuple[int, str, int, tuple[str, ...]]]


_ModelOperationParams = ParamSpec("_ModelOperationParams")
_ModelOperationResult = TypeVar("_ModelOperationResult")


@dataclass(frozen=True, slots=True)
class NativeModelDataContract:
    """Cold model data declarations; no endpoint, access or transport is opened."""

    module: NativeModelModule
    constructor: Callable[[int], NativeModelBinding]
    required: bool
    settings_store: bool
    settings_snapshot: bool
    cache_configuration: bool
    effort_resolution: bool
    effort_batch: bool
    selection_settings: bool
    selection_transaction: bool
    endpoint_configuration: bool
    endpoint_catalog: bool
    endpoint_catalog_revision: bool
    usage_ledger: bool
    catalogue_view: bool
    catalogue_cache_snapshot: bool
    catalogue_reminder: bool
    catalogue_metadata: bool
    route_identity: NativeRouteIdentity | None
    typed_binding_policy: bool
    replay_catalogue: NativeReplayCatalogueCompiler | None
    catalogue_facts: _SelectedCatalogueCompiler | None
    mount_options: _MountOptionsCompiler | None
    binding_policy: bool
    switch_assessment: bool
    anchor_source: NativeAnchorSourceContract | None
    cache_lifetime: bool
    budget_policy: bool
    budget_count: bool
    initial_count_settlement: bool
    count_input: bool
    mount_pin: Callable[[MountValue], MountPinValue] | None
    effort_setting: Callable[[EffortSettingInput], EffortSettingDecision] | None
    count_settlement: Callable[[tuple[object, int | None]], tuple[int, int, int, int, bool]] | None

    @classmethod
    def bind(cls, module: object, *, required: bool = False) -> NativeModelDataContract:
        native = cast(NativeModelModule, module)
        factory = bind_native_factory(lambda: ((native.MODEL_SERVICE_ENABLED,), native.ModelHost),
                                      (1,), "native model service requires a model-enabled extension")

        def declared(read: Callable[[], int], version: int, name: str) -> bool:
            try:
                available = read() == version
            except AttributeError:
                available = False
            if required and not available:
                raise RuntimeError(f"native model data contract unavailable: {name}")
            return available

        def operation(read: Callable[[], Callable[_ModelOperationParams, _ModelOperationResult]],
                      name: str) -> Callable[_ModelOperationParams, _ModelOperationResult] | None:
            method: Callable[_ModelOperationParams, _ModelOperationResult] | None
            try:
                method = read()
            except AttributeError:
                method = None
            if callable(method):
                return method
            if required:
                raise RuntimeError(f"native model data contract unavailable: {name}")
            return None

        def anchor_contract() -> NativeAnchorSourceContract | None:
            if not (declared(lambda: native.MODEL_ANCHOR_SOURCE_ENABLED, 1, "anchor_source")
                    and declared(lambda: native.HISTORY_RANGE_COMPOSITION_ENABLED, 1, "anchor_history_ranges")
                    and declared(lambda: native.HISTORY_COMPACT_PROJECTION_FACTS_ENABLED, 1, "anchor_projection_facts")):
                return None
            compose = operation(lambda: native.compose_history_ranges, "anchor_compose")
            read = operation(lambda: native.read_compact_input, "anchor_read")
            identities = operation(lambda: native.compact_conversation_ids, "anchor_conversation_ids")
            if compose is None or read is None or identities is None:
                return None
            return NativeAnchorSourceContract(compose, read, identities)

        return cls(native, factory, required,
                   settings_store=declared(lambda: native.MODEL_SETTINGS_STORE_ENABLED, 1, "settings_store"),
                   settings_snapshot=declared(lambda: native.MODEL_SETTINGS_SNAPSHOT_ENABLED, 1, "settings_snapshot"),
                   cache_configuration=declared(lambda: native.MODEL_CACHE_CONFIGURATION_ENABLED, 1, "cache_configuration"),
                   effort_resolution=declared(lambda: native.MODEL_EFFORT_SETTINGS_OWNER_ENABLED, 1, "effort_resolution"),
                   effort_batch=declared(lambda: native.MODEL_EFFORT_SETTINGS_BATCH_ENABLED, 1, "effort_batch"),
                   selection_settings=declared(lambda: native.MODEL_SELECTION_SETTINGS_ENABLED, 1, "selection_settings"),
                   selection_transaction=declared(lambda: native.MODEL_SELECTION_TRANSACTION_ENABLED, 1, "selection_transaction"),
                   endpoint_configuration=declared(lambda: native.MODEL_ENDPOINT_CONFIGURATION_ENABLED, 1, "endpoint_configuration"),
                   endpoint_catalog=declared(lambda: native.MODEL_ENDPOINT_CATALOG_ENABLED, 1, "endpoint_catalog"),
                   endpoint_catalog_revision=declared(lambda: native.MODEL_ENDPOINT_CATALOG_REVISION_ENABLED, 1, "endpoint_catalog_revision"),
                   usage_ledger=declared(lambda: native.MODEL_USAGE_LEDGER_ENABLED, 1, "usage_ledger"),
                   catalogue_view=declared(lambda: native.MODEL_CATALOGUE_VIEW_ENABLED, 2, "catalogue_view"),
                   catalogue_cache_snapshot=declared(lambda: native.MODEL_CATALOGUE_CACHE_SNAPSHOT_ENABLED, 1, "catalogue_cache_snapshot"),
                   catalogue_reminder=declared(lambda: native.MODEL_CATALOGUE_REMINDER_ENABLED, 1, "catalogue_reminder"),
                   catalogue_metadata=declared(lambda: native.MODEL_CATALOGUE_METADATA_ENABLED, 3, "catalogue_metadata"),
                   route_identity=NativeRouteIdentity(module) if declared(lambda: native.MODEL_ROUTE_ORIGIN_ENABLED, 1, "route_origin") else None,
                   typed_binding_policy=declared(lambda: native.MODEL_TYPED_BINDING_POLICY_ENABLED, 4, "typed_binding_policy"),
                   replay_catalogue=NativeReplayCatalogueCompiler(module) if declared(lambda: native.MODEL_REPLAY_COMPATIBILITY_VIEW_ENABLED, 1, "replay_catalogue") else None,
                   catalogue_facts=bind_native_factory(lambda: ((native.MODEL_CATALOGUE_FACTS_ENABLED,), native.compile_model_catalogue_facts),
                                                       (2,), "native model catalogue facts unavailable")
                   if declared(lambda: native.MODEL_CATALOGUE_FACTS_ENABLED, 2, "catalogue_facts") else None,
                   mount_options=bind_native_factory(lambda: ((native.MODEL_MOUNT_OPTIONS_ENABLED,), native.compile_model_mount_options),
                                                      (1,), "native model mount options unavailable")
                   if declared(lambda: native.MODEL_MOUNT_OPTIONS_ENABLED, 1, "mount_options") else None,
                   binding_policy=declared(lambda: native.MODEL_BINDING_POLICY_ENABLED, 1, "binding_policy"),
                   switch_assessment=declared(lambda: native.MODEL_SWITCH_ASSESSMENT_ENABLED, 1, "switch_assessment"),
                   anchor_source=anchor_contract(),
                   cache_lifetime=declared(lambda: native.MODEL_CACHE_LIFETIME_ENABLED, 1, "cache_lifetime"),
                   budget_policy=(budget := declared(lambda: native.MODEL_BUDGET_POLICY_ENABLED, 1, "budget_policy")),
                   budget_count=declared(lambda: native.MODEL_BUDGET_COUNT_ENABLED, 1, "budget_count"),
                   initial_count_settlement=declared(lambda: native.MODEL_INITIAL_COUNT_SETTLEMENT_ENABLED, 1, "initial_count_settlement"),
                   count_input=declared(lambda: native.MODEL_COUNT_INPUT_ENABLED, 1, "count_input"),
                   mount_pin=operation(lambda: native.prepare_model_mount, "mount_pin")
                   if declared(lambda: native.MODEL_MOUNT_PIN_ENABLED, 1, "mount_pin") else None,
                   effort_setting=operation(lambda: native.resolve_effort_setting, "effort_setting"),
                   count_settlement=operation(lambda: native.settle_budget_count, "count_settlement") if budget else None)

    @staticmethod
    def _callable(read: Callable[[], object]) -> bool:
        try:
            return callable(read())
        except AttributeError:
            return False

    def validate(self, binding: NativeModelBinding) -> None:
        if not self.required:
            return
        for name, read in (
            ("apply_settings", lambda: binding.apply_settings),
            ("snapshot_settings", lambda: binding.snapshot_settings),
            ("cache_configuration", lambda: binding.cache_configuration),
            ("resolve_configured_effort", lambda: binding.resolve_configured_effort),
            ("resolve_configured_effort_batch", lambda: binding.resolve_configured_effort_batch),
            ("selection_settings", lambda: binding.selection_settings),
            ("prepare_selection", lambda: binding.prepare_selection),
            ("commit_selection", lambda: binding.commit_selection),
            ("configure_catalog", lambda: binding.configure_catalog),
            ("catalog_replay_policy", lambda: binding.catalog_replay_policy),
            ("read_endpoint_catalog", lambda: binding.read_endpoint_catalog),
            ("read_endpoint_catalog_revision", lambda: binding.read_endpoint_catalog_revision),
            ("apply_usage", lambda: binding.apply_usage),
            ("read_catalogue_view", lambda: binding.read_catalogue_view),
            ("read_catalogue_cache_snapshot", lambda: binding.read_catalogue_cache_snapshot),
            ("read_catalogue_reminder", lambda: binding.read_catalogue_reminder),
            ("read_catalogue_metadata", lambda: binding.read_catalogue_metadata),
            ("write_catalogue_effort", lambda: binding.write_catalogue_effort),
            ("read_catalogue_effort", lambda: binding.read_catalogue_effort),
            ("read_catalogue_output", lambda: binding.read_catalogue_output),
            ("capture_catalogue_settings", lambda: binding.capture_catalogue_settings),
            ("assess_catalogue_switch", lambda: binding.assess_catalogue_switch),
            ("finish_selection", lambda: binding.finish_selection),
            ("select_catalogue_route", lambda: binding.select_catalogue_route),
            ("compile_catalog_policy", lambda: binding.compile_catalog_policy),
            ("typed_binding_policy", lambda: binding.typed_binding_policy),
            ("cache_lifetime", lambda: binding.cache_lifetime),
            ("cache_reminder", lambda: binding.cache_reminder),
            ("cache_anchor", lambda: binding.cache_anchor),
            ("measure_switch_advice", lambda: binding.measure_switch_advice),
            ("plan_budget", lambda: binding.plan_budget),
            ("plan_count_request", lambda: binding.plan_count_request),
        ):
            if not self._callable(read):
                raise RuntimeError(f"native model data method unavailable: {name}")

    def supports(self, read: Callable[[], object]) -> bool:
        return self.required or self._callable(read)


class NativeModelHost:
    def __init__(self, module: object, *, capacity: int = 16, image_root: Path | None = None,
                 data_contract: NativeModelDataContract | None = None):
        binding_module = cast(NativeModelModule, module)
        self._binding_module = binding_module
        contract = data_contract if data_contract is not None else NativeModelDataContract.bind(module)
        if contract.module is not binding_module:
            raise RuntimeError("native model data contract belongs to another extension")
        if contract.route_identity is None:
            raise RuntimeError("native model route origin unavailable")
        self.route_identity = contract.route_identity
        if contract.replay_catalogue is None or not contract.typed_binding_policy:
            raise RuntimeError("native model replay catalogue unavailable")
        self.replay_catalogue = contract.replay_catalogue
        if contract.catalogue_facts is None:
            raise RuntimeError("native model catalogue facts unavailable")
        self._catalogue_facts = contract.catalogue_facts
        if contract.mount_options is None:
            raise RuntimeError("native model mount options unavailable")
        self._mount_options = contract.mount_options
        try:
            self.supports_root_instructions = binding_module.MODEL_ROOT_INSTRUCTIONS_ENABLED == 1
        except AttributeError:
            self.supports_root_instructions = False
        try:
            self.supports_shape_policy = binding_module.MODEL_SHAPE_POLICY_ENABLED == 1
        except AttributeError:
            self.supports_shape_policy = False
        try:
            self.supports_anthropic_scope = binding_module.MODEL_ANTHROPIC_SCOPE_ENABLED == 1
        except AttributeError:
            self.supports_anthropic_scope = False
        try:
            self.supports_automatic_cache = binding_module.MODEL_AUTOMATIC_CACHE_ENABLED == 1
        except AttributeError:
            self.supports_automatic_cache = False
        try:
            self.supports_marker_evidence = binding_module.MODEL_RESPONSE_MARKER_EVIDENCE_ENABLED == 1
        except AttributeError:
            self.supports_marker_evidence = False
        try:
            self.supports_completion_wire_diagnostics = binding_module.MODEL_COMPLETION_WIRE_DIAGNOSTICS_ENABLED == 1
        except AttributeError:
            self.supports_completion_wire_diagnostics = False
        try:
            self.supports_completion_provider_evidence = binding_module.MODEL_COMPLETION_PROVIDER_EVIDENCE_ENABLED == 1
        except AttributeError:
            self.supports_completion_provider_evidence = False
        try:
            self.supports_anthropic_wire_diagnostics = binding_module.MODEL_ANTHROPIC_WIRE_DIAGNOSTICS_ENABLED == 1
            self.supports_anthropic_acceptance = binding_module.MODEL_ANTHROPIC_ACCEPTANCE_ENABLED == 1
        except AttributeError:
            self.supports_anthropic_wire_diagnostics = False
            self.supports_anthropic_acceptance = False
        try:
            self.supports_anthropic_scope_retirement = binding_module.MODEL_ANTHROPIC_SCOPE_RETIREMENT_ENABLED == 1
        except AttributeError:
            self.supports_anthropic_scope_retirement = False
        try:
            self.supports_anthropic_ledger_observation = binding_module.MODEL_ANTHROPIC_LEDGER_OBSERVATION_ENABLED == 1
        except AttributeError:
            self.supports_anthropic_ledger_observation = False
        try:
            self.supports_anthropic_keepalive_host = binding_module.MODEL_ANTHROPIC_KEEPALIVE_HOST_ENABLED == 1
        except AttributeError:
            self.supports_anthropic_keepalive_host = False
        try:
            self.supports_anthropic_compact_claim = binding_module.MODEL_ANTHROPIC_COMPACT_CLAIM_ENABLED == 1
        except AttributeError:
            self.supports_anthropic_compact_claim = False
        try:
            self.supports_anthropic_provider_evidence = binding_module.MODEL_ANTHROPIC_PROVIDER_EVIDENCE_ENABLED == 1
        except AttributeError:
            self.supports_anthropic_provider_evidence = False
        try:
            self.supports_gemini_provider_evidence = binding_module.MODEL_GEMINI_PROVIDER_EVIDENCE_ENABLED == 1
        except AttributeError:
            self.supports_gemini_provider_evidence = False
        try:
            self.supports_vision_projection = binding_module.MODEL_VISION_PROJECTION_ENABLED == 1
        except AttributeError:
            self.supports_vision_projection = False
        try:
            self.supports_subscription_access = binding_module.MODEL_SUBSCRIPTION_ACCESS_ENABLED == 1
        except AttributeError:
            self.supports_subscription_access = False
        try:
            self.supports_user_selection = binding_module.MODEL_USER_SELECTION_ENABLED == 1
        except AttributeError:
            self.supports_user_selection = False
        try:
            self.supports_secret_store = binding_module.MODEL_SECRET_STORE_ENABLED == 1
        except AttributeError:
            self.supports_secret_store = False
        try:
            self.supports_api_key_access = binding_module.MODEL_API_KEY_ACCESS_ENABLED == 1
        except AttributeError:
            self.supports_api_key_access = False
        self.credential_generation = 0
        self.secret_store_configured = False
        try:
            self.supports_transport_retirement = binding_module.MODEL_TRANSPORT_RETIREMENT_ENABLED == 1
        except AttributeError:
            self.supports_transport_retirement = False
        try:
            self.supports_generation_context = binding_module.MODEL_GENERATION_CONTEXT_ENABLED == 1
        except AttributeError:
            self.supports_generation_context = False
        try:
            self.supports_provider_evidence = binding_module.MODEL_RESPONSE_PROVIDER_EVIDENCE_ENABLED == 1
        except AttributeError:
            self.supports_provider_evidence = False
        try:
            self.supports_complete_provider_evidence = binding_module.MODEL_RESPONSE_COMPLETE_EVIDENCE_ENABLED == 1
        except AttributeError:
            self.supports_complete_provider_evidence = False
        try:
            self.supports_wire_diagnostics = binding_module.MODEL_WIRE_DIAGNOSTICS_ENABLED == 1
        except AttributeError:
            self.supports_wire_diagnostics = False
        try:
            self.supports_compact_cache_markers = binding_module.MODEL_COMPACT_CACHE_MARKERS_ENABLED == 1
        except AttributeError:
            self.supports_compact_cache_markers = False
        try:
            self.shares_marker_aux_mount = binding_module.MODEL_MARKER_AUX_MOUNT_ENABLED == 1
        except AttributeError:
            self.shares_marker_aux_mount = False
        self._image_root = (image_root or Path(binding_module.__file__).parent).resolve()
        native_binding = contract.constructor(capacity)
        try:
            contract.validate(native_binding)
        except BaseException as primary:
            # No endpoint or settings transaction has started. Join the
            # constructed lane on ABI refusal before returning the error.
            try:
                code, system, joined = native_binding.shutdown()
                if code != RegistryCode.OK or not joined:
                    raise NativeModelMountError(RegistryCode(code) if code != RegistryCode.OK else RegistryCode.BOUND_WITH_WORK, system)
            except BaseException as cleanup:
                primary.add_note(f"native model data admission cleanup failed: {cleanup}")
            raise
        self._binding: NativeModelBinding | None = native_binding
        self._endpoint_plans: dict[str, _EndpointPlanCache] = {}
        self._cache_lifetimes: dict[CacheLifetimeCommand, NativeCacheLifetime] = {}
        self._binding_policies: dict[BindingPolicyCommand, NativeBindingPolicy] = {}
        self._bound_binding_commands: dict[BoundBindingPolicyKey, _BoundBindingPolicyCommand] = {}
        self._replay_policies: dict[str, _ReplayPolicyCache] = {}
        try:
            self._prepare_replay_policy = binding_module.prepare_replay_policy if binding_module.MODEL_REPLAY_GUARD_PIN_ENABLED == 1 else None
        except AttributeError:
            self._prepare_replay_policy = None
        self.retains_replay_guard = self._prepare_replay_policy is not None
        try:
            self.retains_budget_surface = binding_module.MODEL_BUDGET_SURFACE_ENABLED == 1
        except AttributeError:
            self.retains_budget_surface = False
        try:
            self.retains_boundary_profile = binding_module.MODEL_BOUNDARY_PROFILE_ENABLED == 1
        except AttributeError:
            self.retains_boundary_profile = False
        try:
            self.retains_batch_series = binding_module.MODEL_BATCH_SERIES_ENABLED == 1
        except AttributeError:
            self.retains_batch_series = False
        try:
            self.presents_native_updates = binding_module.MODEL_PRESENTATION_POLL_ENABLED == 1
        except AttributeError:
            self.presents_native_updates = False  # Previous resident image.
        try:
            self.filters_presentation_activity = binding_module.MODEL_FILTERED_PRESENTATION_POLL_ENABLED == 1
        except AttributeError:
            self.filters_presentation_activity = False
        self._endpoint_plan_limit = max(1, capacity)
        self._prepare_model_mount = contract.mount_pin
        self.retains_mount_plan = self._prepare_model_mount is not None
        self.plans_budget = contract.budget_policy
        self.joins_budget_count = contract.budget_count
        self.owns_initial_count_settlement = contract.initial_count_settlement
        self.retains_count_input = contract.count_input
        try:
            self.retains_usage_prefix = binding_module.MODEL_USAGE_PREFIX_ENABLED == 1
        except AttributeError:
            self.retains_usage_prefix = False
        try:
            self.retains_generate_input = binding_module.MODEL_GENERATE_INPUT_ENABLED == 1
        except AttributeError:
            self.retains_generate_input = False
        try:
            self.prepares_compact = binding_module.MODEL_COMPACT_PREPARE_ENABLED == 1
        except AttributeError:
            self.prepares_compact = False
        try:
            self.owns_compact_submit = binding_module.MODEL_COMPACT_SUBMIT_ENABLED == 1
        except AttributeError:
            self.owns_compact_submit = False
        try:
            self.owns_compact = binding_module.MODEL_COMPACT_OWNER_ENABLED == 1
        except AttributeError:
            self.owns_compact = False
        try:
            self.prices_compact_source = binding_module.MODEL_SOURCE_PRICE_ENABLED == 1
        except AttributeError:
            self.prices_compact_source = False
        try:
            self.retains_aux_input = binding_module.MODEL_AUX_INPUT_ENABLED == 1
        except AttributeError:
            self.retains_aux_input = False
        try:
            self.compile_retry_policy = binding_module.compile_model_retry_policy if binding_module.MODEL_RETRY_POLICY_ENABLED == 1 else None
        except AttributeError:
            self.compile_retry_policy = None
        self.owns_settings_store = contract.settings_store
        self.owns_settings_snapshot = contract.settings_snapshot
        self.owns_cache_configuration = contract.cache_configuration
        self.owns_effort_resolution = contract.effort_resolution
        self.owns_effort_batch = contract.effort_batch
        self.owns_selection_settings = contract.selection_settings
        self.owns_selection_transaction = contract.selection_transaction
        self.owns_terminal_selection = (self.owns_selection_transaction
            and contract.supports(lambda: native_binding.commit_selection))
        self.owns_catalogue_effort = self.owns_selection_settings and contract.supports(lambda: native_binding.write_catalogue_effort)
        self.owns_catalogue_effort_read = self.owns_selection_settings and contract.supports(lambda: native_binding.read_catalogue_effort)
        self.owns_catalogue_output = self.owns_selection_settings and contract.supports(lambda: native_binding.read_catalogue_output)
        self.owns_catalogue_settings = self.owns_selection_settings and contract.supports(lambda: native_binding.capture_catalogue_settings)
        self.owns_catalogue_view = (contract.catalogue_view and contract.supports(lambda: native_binding.read_catalogue_view))
        self.owns_catalogue_cache_snapshot = (contract.catalogue_cache_snapshot
            and contract.supports(lambda: native_binding.read_catalogue_cache_snapshot))
        self.owns_catalogue_reminder = (contract.catalogue_reminder
            and contract.supports(lambda: native_binding.read_catalogue_reminder))
        self.owns_catalogue_metadata = (contract.catalogue_metadata
            and contract.supports(lambda: native_binding.read_catalogue_metadata))
        self.owns_catalogue_switch = self.owns_selection_settings and contract.supports(lambda: native_binding.assess_catalogue_switch)
        self.owns_endpoint_configuration = contract.endpoint_configuration
        self.owns_endpoint_catalog = contract.endpoint_catalog
        self.owns_endpoint_catalog_revision = contract.endpoint_catalog_revision
        self.owns_usage_ledger = contract.usage_ledger
        self.owns_switch_assessment = contract.switch_assessment
        self.owns_binding_policy = contract.binding_policy and contract.typed_binding_policy
        self._anchor_source = contract.anchor_source
        self.owns_anchor_source = self._anchor_source is not None
        self.owns_cache_lifetime = contract.cache_lifetime
        try:
            self.supports_retained_marker_keepalive = binding_module.MODEL_RETAINED_MARKER_KEEPALIVE_ENABLED == 1
        except AttributeError:
            self.supports_retained_marker_keepalive = False
        try:
            self.owns_keepalive_account = binding_module.MODEL_KEEPALIVE_ACCOUNT_ENABLED == 1
        except AttributeError:
            self.owns_keepalive_account = False
        try:
            self.supports_retry_delay = binding_module.MODEL_RETRY_DELAY_ENABLED == 1
        except AttributeError:
            self.supports_retry_delay = False
        try:
            self.owns_logical_retry = binding_module.MODEL_LOGICAL_RETRY_ENABLED == 1
        except AttributeError:
            self.owns_logical_retry = False
        try:
            self.owns_recovery_transform = binding_module.MODEL_RECOVERY_TRANSFORM_ENABLED == 1
            self.owns_recovery_policy = self.owns_recovery_transform and callable(binding_module.compile_model_recovery_policy) and callable(binding_module.model_recovery_committed_tools)
        except AttributeError:
            self.owns_recovery_transform = False
            self.owns_recovery_policy = False
        try:
            self.owns_recovery_transaction = self.owns_recovery_policy and binding_module.MODEL_RECOVERY_TRANSACTION_ENABLED == 1
        except AttributeError:
            self.owns_recovery_transaction = False
        try:
            self.owns_recovery_binding = self.owns_recovery_transaction and binding_module.MODEL_RECOVERY_BINDING_ENABLED == 1
        except AttributeError:
            self.owns_recovery_binding = False
        try:
            self.owns_recovery_requests = self.owns_recovery_binding and binding_module.MODEL_RECOVERY_REQUEST_ENABLED == 1
        except AttributeError:
            self.owns_recovery_requests = False
        try:
            self.owns_recovery_budget = self.owns_recovery_requests and binding_module.MODEL_RECOVERY_BUDGET_ENABLED == 1
        except AttributeError:
            self.owns_recovery_budget = False
        try:
            self.owns_recovery_program = self.owns_recovery_budget and binding_module.MODEL_RECOVERY_PROGRAM_ENABLED == 1
        except AttributeError:
            self.owns_recovery_program = False
        self.owns_generation_terminal = (self.owns_recovery_program
            and getattr(binding_module, "MODEL_GENERATION_USAGE_OWNER_ENABLED", 0) == 1
            and getattr(binding_module, "MODEL_GENERATION_LOGICAL_LEDGER_ENABLED", 0) == 1
            and getattr(binding_module, "MODEL_GENERATION_CALL_ENABLED", 0) == 1
            and callable(getattr(self._binding, "finish_catalogue_generation", None)))
        self.resolve_effort_setting = contract.effort_setting
        self.compile_policy: Callable[[RequestPolicyValue], RequestPolicyDecision | RetainedPolicyDecision] | None
        try:
            self.compile_policy = binding_module.compile_retained_request_policy
            self.retains_policy = True
        except AttributeError:
            self.retains_policy = False
            try:
                self.compile_policy = binding_module.compile_request_policy
            except AttributeError:
                self.compile_policy = None
        try:
            self.compact_admission = binding_module.CompactAdmission
        except AttributeError:
            self.compact_admission = None
        try:
            self._compact_slots = binding_module.MODEL_COMPACT_SLOTS_ENABLED == 1
        except AttributeError:
            self._compact_slots = False
        try:
            self.supports_pinned_message_slots = binding_module.MODEL_PINNED_MESSAGE_SLOTS_ENABLED == 1
        except AttributeError:
            self.supports_pinned_message_slots = False
        try:
            self._read_compact_prefix = binding_module.read_compact_prefix
            self._select_compact_prefix = binding_module.select_compact_prefix
        except AttributeError:
            self._select_compact_prefix = None
        try:
            self.reuses_compact_successor = binding_module.MODEL_COMPACT_SUCCESSOR_ENABLED == 1
        except AttributeError:
            self.reuses_compact_successor = False
        try:
            self.owns_compact_replay = binding_module.MODEL_COMPACT_REPLAY_OWNER_ENABLED == 1
        except AttributeError:
            self.owns_compact_replay = False
        self.owns_compact_program = self.owns_compact_replay and callable(getattr(self._binding, "advance_compact_program", None))
        try:
            self.seals_compact_marker = binding_module.MODEL_COMPACT_MARKER_ENABLED == 1
        except AttributeError:
            self.seals_compact_marker = False
        if self.seals_compact_marker:
            self._seal_compact_marker = binding_module.seal_compact_marker
            self._bound_compact_marker = binding_module.bound_compact_marker
            self._read_compact_marker_fields = binding_module.read_compact_marker_fields
            self._read_compact_marker_prefix = binding_module.read_compact_marker_prefix
        self._settle_count = contract.count_settlement
        code, system = self._binding.status()
        if code != 0:
            raise NativeModelMountError(RegistryCode.BIND_REFUSED, system=system, pool_code=code)

    def configure_secrets(self, runtime_root: Path) -> None:
        """Cold, model-neutral deployment identity; no credential crosses this edge."""
        if not self.supports_secret_store:
            raise LLMTransportError("native secret store unavailable")
        import getpass
        import socket
        _tagged(self._require().configure_secrets((str(runtime_root), getpass.getuser(), socket.gethostname())))
        self.secret_store_configured = True

    def _require(self) -> NativeModelBinding:
        binding = self._binding
        if binding is None:
            raise NativeModelMountError(RegistryCode.CLOSED)
        return binding

    def _image(self, shape: str) -> Path:
        # Open native shape identity, not a provider switch. Constrain the
        # trusted package lookup to a single local filename.
        if not re.fullmatch(r"[a-z0-9_]{1,64}", shape):
            raise NativeModelMountError(RegistryCode.INVALID_IDENTITY)
        image = (self._image_root / f"pal_model_{shape}.so").resolve()
        if image.parent != self._image_root or not image.is_file():
            raise NativeModelMountError(RegistryCode.INVALID_PATH)
        return image

    def _encode_mount_config(self, config: NativeEndpointConfig) -> MountValue:
        if config.options_wire is not None and config.options:
            raise LLMTransportError("native endpoint configuration has competing mount option sources")
        options = config.options_wire if config.options_wire is not None else json.dumps(dict(config.options), allow_nan=False, separators=(",", ":"))
        return (
            str(self._image(config.shape)), config.endpoint_id, config.model_id, config.base_url,
            config.shape, config.connection_scope, options,
            config.ca_bundle, config.headers, config.direct, str(self._image(config.model_assembly)), str(self._image(config.common_strategy)),
        )

    def prepare_endpoint_plan(self, config: NativeEndpointConfig) -> NativeEndpointPlan:
        if self._prepare_model_mount is None:
            raise LLMTransportError("native endpoint configuration pins unavailable")
        self._require()
        handle = self._prepare_model_mount(self._encode_mount_config(config))
        if handle is None:
            raise LLMTransportError("native endpoint configuration pin missing")
        return NativeEndpointPlan(config.endpoint_id, handle)

    def _mount_value(self, config: EndpointConfiguration) -> MountWireValue:
        if isinstance(config, NativeEndpointPlan):
            return config.handle
        return self._encode_mount_config(config)

    @staticmethod
    def _exact_plan_bindings(bindings: object) -> bool:
        return type(bindings) is tuple and all(
            type(row) is tuple and len(row) == 3 and all(type(field) is str for field in row)
            for row in bindings
        )

    def cached_endpoint_plan(self, endpoint: str, generation: object, credential: str,
                             bindings: object, cache_affinity: tuple[str, ...] = ("none", "")) -> NativeEndpointPlan | None:
        # Called within the existing short endpoint admission fence. Only
        # immutable, previously validated compiler facts can select a hit.
        cached = self._endpoint_plans.get(endpoint)
        if (cached is not None and cached.generation is generation and cached.credential == credential
                and self._exact_plan_bindings(bindings) and cached.bindings == bindings
                and cached.cache_affinity == cache_affinity):
            return cached.plan
        return None

    def remember_endpoint_plan(self, config: NativeEndpointConfig, generation: object, credential: str,
                               bindings: tuple[tuple[str, str, str], ...],
                               cache_affinity: tuple[str, ...] = ("none", "")) -> NativeEndpointPlan:
        plan = self.prepare_endpoint_plan(config)
        if not self._exact_plan_bindings(bindings):
            self._endpoint_plans.pop(config.endpoint_id, None)
            return plan
        if config.endpoint_id not in self._endpoint_plans and len(self._endpoint_plans) >= self._endpoint_plan_limit:
            self._endpoint_plans.pop(next(iter(self._endpoint_plans)))
        self._endpoint_plans[config.endpoint_id] = _EndpointPlanCache(generation, credential, bindings, plan, cache_affinity)
        return plan

    def compile_catalog_policy(self, endpoint: str, digest: str, generation: int, request: CatalogPolicyRequest, *,
                               authorized_output_ceiling: int | None, persist: bool) -> RetainedPolicyDecision:
        decision, _ = self.compile_catalog_admission(endpoint, digest, generation, request,
            authorized_output_ceiling=authorized_output_ceiling, persist=persist, check_route=False)
        return decision

    def compile_catalog_admission(self, endpoint: str, digest: str, generation: int, request: CatalogPolicyRequest, *,
                                   authorized_output_ceiling: int | None, persist: bool, check_route: bool,
                                   check_history: bool = False, effort_updates: bool | None = None
                                   ) -> tuple[RetainedPolicyDecision, NativeReplayGuard | None]:
        result = self._require().compile_catalog_policy(
            (endpoint, digest, generation, request, authorized_output_ceiling, persist, utc_now() if persist else "", effort_updates))
        return self._catalogue_admission_receipt(result, persist=persist, check_route=check_route, check_history=check_history)

    @staticmethod
    def _catalogue_admission_receipt(result: CatalogPolicyReceipt, *, persist: bool, check_route: bool, check_history: bool
                                     ) -> tuple[RetainedPolicyDecision, NativeReplayGuard | None]:
        code, storage, decision, pin = result
        if code in (NativeCatalogCode.STALE, NativeCatalogCode.BUSY):
            raise NativeBudgetError(BudgetCode.STALE_CATALOG, "native endpoint catalogue generation changed")
        if code != NativeCatalogCode.OK:
            raise NativeBudgetError(BudgetCode.INVALID, f"native catalogue generation policy {NativeCatalogCode(code).name.lower()}")
        status, sqlite_code, cleanup, extent, _ = storage
        if status != SettingsCode.OK:
            raise NativeSettingsError(SettingsCode(status), sqlite_code, cleanup, SettingsExtent(extent))
        if extent != SettingsExtent.NOT_APPLIED and (not persist or extent != SettingsExtent.COMMITTED):
            raise NativeSettingsError(SettingsCode.INVALID, sqlite_code, cleanup, SettingsExtent(extent))
        if (decision[0] == RequestPolicyCode.OK) != (pin is not None):
            raise NativeBudgetError(BudgetCode.INVALID, "native catalogue policy and replay receipt disagree")
        return decision, NativeReplayGuard(pin, check_route, catalogue_history=check_history) if pin is not None else None

    def prepare_catalog_replay_guard(self, endpoint: str, digest: str, generation: int, *,
                                     check_route: bool, effort_updates: bool | None = None,
                                     check_history: bool = False) -> NativeReplayGuard:
        code, pin = self._require().catalog_replay_policy((endpoint, digest, generation, effort_updates))
        if code == NativeCatalogCode.OK and pin is not None:
            return NativeReplayGuard(pin, check_route, catalogue_history=check_history)
        if code in (NativeCatalogCode.STALE, NativeCatalogCode.BUSY):
            raise NativeBudgetError(BudgetCode.STALE_CATALOG, "native endpoint catalogue generation changed")
        raise NativeBudgetError(BudgetCode.INVALID, f"native catalogue replay policy {NativeCatalogCode(code).name.lower()}")

    def prepare_replay_guard(self, spec: LLMEndpointSpec, bindings: ReplayBindings, *, check_route: bool,
                             effort_updates: bool | None = None) -> NativeReplayGuard:
        if self._prepare_replay_policy is None:
            raise LLMTransportError("native replay policy pins unavailable")
        self._require()
        # Only a sealed immutable endpoint snapshot and exact registry bindings
        # can select a cache hit. Recreated snapshots compare validated values;
        # the route origin fields (including access profile) are text/null.
        # No mutable endpoint identity is trusted.
        spec = LLMEndpointSpec.from_value(spec)
        if not self._exact_plan_bindings(bindings) or type(check_route) is not bool:
            raise NativeBudgetError(BudgetCode.INVALID, "invalid replay policy facts")
        cached = self._replay_policies.get(spec.endpoint_id)
        if cached is not None and (cached.spec is spec or cached.spec == spec) and cached.bindings == bindings and cached.effort_updates==effort_updates:
            return NativeReplayGuard(cached.pin, check_route)
        from pal.llm.cache_capabilities import supports_effort_updates
        origin = self.route_identity(spec)
        aliases = tuple(alias for alias, fingerprint in spec.capabilities_blob.get("replay_endpoint_aliases", {}).items()
                        if fingerprint == origin)
        value: ReplayPolicyValue = (
            spec.wire_shape, spec.endpoint_id, spec.model_id, origin, bindings,
            aliases, spec.thinking_levels_blob, effort_updates if effort_updates is not None else supports_effort_updates(
                spec.wire_shape,spec.model_id,spec.base_url,spec.capabilities_blob),
        )
        pin = self._prepare_replay_policy(value)
        if pin is None:
            raise NativeBudgetError(BudgetCode.INVALID, "native replay policy pin missing")
        if spec.endpoint_id not in self._replay_policies and len(self._replay_policies) >= self._endpoint_plan_limit:
            self._replay_policies.pop(next(iter(self._replay_policies)))
        self._replay_policies[spec.endpoint_id] = _ReplayPolicyCache(spec,bindings,pin,effort_updates)
        return NativeReplayGuard(pin, check_route)

    @staticmethod
    def _guard_value(policy: ReplayGuard | None) -> ReplayGuardWire:
        if policy is None:
            return ""
        if isinstance(policy, NativeReplayGuard):
            if policy.catalogue_history:
                if policy.history is not None:
                    raise NativeBudgetError(BudgetCode.INVALID, "catalogue history cannot substitute detached facts")
                return policy.pin, policy.check_route, policy.check_payload, True
            if policy.history is not None:
                return policy.pin, policy.check_route, policy.check_payload, policy.history.wire()
            return policy.pin, policy.check_route, policy.check_payload
        return json.dumps(dict(policy), ensure_ascii=False, allow_nan=False, separators=(",", ":"))

    def clear_endpoint_plans(self) -> None:
        self.credential_generation += 1
        self._endpoint_plans.clear()
        self._replay_policies.clear()
        self._cache_lifetimes.clear()
        self._binding_policies.clear()
        self._bound_binding_commands.clear()

    @staticmethod
    def _mount_receipt(receipt: tuple[int, int, int, int]) -> None:
        code, system, pool_code, pool_system = receipt
        if code != RegistryCode.OK or pool_code:
            raise NativeModelMountError(RegistryCode(code), system, pool_code, pool_system)

    def mount(self, config: EndpointConfiguration) -> None:
        self._mount_receipt(self._require().mount(self._mount_value(config)))

    def retire(self, endpoint: str) -> None:
        code, system = self._require().retire(endpoint)
        if code != RegistryCode.OK:
            raise NativeModelMountError(RegistryCode(code), system)
        self._endpoint_plans.pop(endpoint, None)
        self._replay_policies.pop(endpoint, None)
        self._bound_binding_commands = {key: value for key, value in self._bound_binding_commands.items()
                                        if value.spec.endpoint_id != endpoint}

    def retain_endpoints(self, endpoints: tuple[str, ...]) -> None:
        code, system = self._require().retain(endpoints)
        if code != RegistryCode.OK:
            raise NativeModelMountError(RegistryCode(code), system)
        retained = frozenset(endpoints)
        self._endpoint_plans = {key: value for key, value in self._endpoint_plans.items() if key in retained}
        self._replay_policies = {key: value for key, value in self._replay_policies.items() if key in retained}
        self._bound_binding_commands = {key: value for key, value in self._bound_binding_commands.items()
                                        if value.spec.endpoint_id in retained}

    def _request(self, endpoint: str, request: LLMRequestIR, timeout_ms: int) -> RequestValue:
        if not 0 < timeout_ms <= 0xFFFFFFFF:
            raise NativeModelError(NativeFailure(FailureKind.INVALID_REQUEST, SubmissionExtent.NOT_SUBMITTED, "invalid timeout"))
        payload, right, tools = self._encode_right(request)
        if tools is not None:
            return endpoint, payload, timeout_ms, right, tools
        if right is not None:
            return endpoint, payload, timeout_ms, right
        return endpoint, payload, timeout_ms

    def _inline_messages(self, messages: Iterable[LLMMessageIR], slots: list[MessageSlot]) -> Iterator[LLMMessageIR]:
        for index, message in enumerate(messages):
            if self.supports_pinned_message_slots:
                try:
                    shell = native_message_shell(message)
                except NativeMessageEnvelopeError as exc:
                    raise NativeModelError(NativeFailure(FailureKind.INVALID_REQUEST, SubmissionExtent.NOT_SUBMITTED, str(exc))) from exc
                if shell is not None:
                    parts, replay_pin, compact = shell.pins
                    # Keep the exact existing compact-only slot contract.
                    pins = compact if parts is None and replay_pin is None else shell.pins
                    slots.append((index, message.message_id, pins))
                    yield shell.message
                    continue
            replay = message.replay
            if replay is not None and isinstance(replay.payload, NativeCompactPayload):
                marker, pins = replay.payload.seed_fields(prefix_pins=True)
                slots.append((index, message.message_id, pins))
                message = replace(message, replay=replace(replay, payload={"_pal_compaction": marker}))
            yield message

    def _encode_budget_surface(self, request: LLMRequestIR,
                               messages: tuple[LLMMessageIR, ...] | NativeRightMessages | NativeProjectedMessages,
                               *, defer_policy: bool = False
                               ) -> tuple[BudgetEnvelope, object | None, object | None]:
        policy = request.policy
        frozen = request.native_tools
        # The retained budget surface requires a policy pin and frozen tools.
        # Owner data never participates in the shape or envelope selection.
        if (not self.retains_budget_surface or not self.retains_policy or (policy.native_policy_pin is None and not defer_policy)
                or (frozen is None and request.tools)):
            detached = request if messages is request.messages else replace(request, messages=messages, native_history_projection=None)
            return self._encode_right(detached, defer_policy=True) if defer_policy else self._encode_right(detached)
        right = None
        if isinstance(messages, NativeRightMessages):
            right = messages.batch.handle
            messages = messages.tail
        slots: list[MessageSlot] = []
        suffix = ""
        if messages:
            authored = self._inline_messages(messages, slots) if self._compact_slots else messages
            suffix = json.dumps([semantic_message_to_payload(message) for message in authored],
                                ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        value: BudgetSurfaceWire = (
            suffix, tuple(slots), None if defer_policy else policy.native_policy_pin, policy.temperature, policy.tool_choice,
            request.model_hint, request.logical_scope_id, request.request_instructions,
        )
        return value, right, frozen.handle if frozen is not None else None

    def _encode_right(self, request: LLMRequestIR, *, defer_policy: bool = False) -> tuple[InlineEnvelope, object | None, object | None]:
        messages = request.messages
        frozen = request.native_tools
        right = None
        if isinstance(messages, NativeRightMessages):
            right = messages.batch.handle
            messages = messages.tail
        slots: list[MessageSlot] = []

        policy_pin = request.policy.native_policy_pin if self.retains_policy and not defer_policy else None
        envelope = semantic_request_envelope(request, self._inline_messages(messages, slots) if self._compact_slots else messages,
                                    () if frozen is not None else request.tools, retained_policy=defer_policy or policy_pin is not None)
        payload = json.dumps(envelope, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        encoded: InlineEnvelope = (payload, tuple(slots)) if slots else payload
        if policy_pin is not None:
            encoded = (payload, tuple(slots), policy_pin)
        return encoded, right, frozen.handle if frozen is not None else None

    def prepare_left(
        self, endpoint: str, scope: str, segment: tuple[LLMMessageIR, ...], *,
        base: NativeLeftToken | None = None, append: bool = False,
    ) -> NativeLeftToken:
        if base is not None and (base.endpoint, base.scope) != (endpoint, scope):
            raise NativeLeftError(LeftCode.INVALID, "left token belongs to another scope")
        access = endpoint, scope, base.token if base is not None else 0
        slots: list[MessageSlot] = []
        authored = self._inline_messages(segment, slots) if self.supports_pinned_message_slots else segment
        try:
            payload = json.dumps([semantic_message_to_payload(message) for message in authored],
                                 ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        except NativeModelError as exc:
            raise NativeLeftError(LeftCode.SCHEMA, exc.failure.diagnostic) from exc
        encoded = (payload, tuple(slots)) if slots else payload
        code, diagnostic, token, count = self._require().prepare_left((access, append, encoded))
        if code != LeftCode.OK:
            raise NativeLeftError(LeftCode(code), diagnostic)
        if token <= 0 or count <= 0:
            raise LLMTransportError("invalid native left publication receipt")
        return NativeLeftToken(endpoint, scope, token, count)

    def stable_pins(self, batches: tuple[NativeHistoryBatch, ...], *, recipe: NativeHistoryProjection | None,
                    prefix: tuple[object, ...] = (), raw: bool) -> tuple[object, ...]:
        if recipe is not None and recipe.batches is not batches:
            raise NativeLeftError(LeftCode.INVALID, "stable projection recipe changed")
        series = recipe.settled_series if recipe is not None and self.retains_batch_series else None
        leading = batches[:recipe.series_offset] if series is not None and recipe is not None else batches
        pins = (*prefix, *(batch.raw_handle if raw and batch.raw_handle is not None else batch.handle
                           for batch in leading))
        return (pins, series.handle) if series is not None else pins

    def synchronize_left(
        self, endpoint: str, scope: str, preamble: tuple[LLMMessageIR, ...] | NativeFrozenPreamble,
        batches: tuple[NativeHistoryBatch, ...], *, base: NativeLeftToken | None = None,
        recipe: NativeHistoryProjection | None = None,
    ) -> NativeLeftToken:
        if base is not None and (base.endpoint, base.scope) != (endpoint, scope):
            raise NativeLeftError(LeftCode.INVALID, "left token belongs to another scope")
        access = endpoint, scope, base.token if base is not None else 0
        prefix: tuple[object, ...] = ()
        if isinstance(preamble, NativeFrozenPreamble):
            if preamble.wire_handle is None:
                raise NativeLeftError(LeftCode.INVALID, "missing wire preamble")
            payload = "[]"
            prefix = (preamble.wire_handle,)
        else:
            payload = json.dumps([semantic_message_to_payload(message) for message in preamble],
                                 ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        pins = self.stable_pins(batches, recipe=recipe, prefix=prefix, raw=False)
        code, diagnostic, token, count = self._require().synchronize_left((access, payload, pins))
        if code != LeftCode.OK:
            raise NativeLeftError(LeftCode(code), diagnostic)
        if token <= 0 or count <= 0:
            raise LLMTransportError("invalid native left recipe receipt")
        return NativeLeftToken(endpoint, scope, token, count)

    def _budget_value(self, endpoint: str, scope: str, boundary: NativeBoundaryValue, request: LLMRequestIR,
                      replay_policy: ReplayGuard | None = None, *, typed_surface: bool = False, defer_policy: bool = False) -> BudgetValue:
        recipe = request.native_history_projection
        if recipe is None:
            preamble = ()
            pins: tuple[object, ...] = ()
            right = request.messages
        else:
            if recipe.source_messages is not request.messages:
                raise NativeBudgetError(BudgetCode.INVALID, "native budget source identity changed")
            preamble = () if recipe.frozen_preamble is not None else request.messages[:recipe.preamble_count]
            right = recipe.right_messages()
        if recipe is not None and recipe.frozen_preamble is not None:
            payload = "[]"
            pins = self.stable_pins(recipe.batches, recipe=recipe, prefix=(recipe.frozen_preamble.handle,), raw=True)
        else:
            if recipe is not None:
                pins = self.stable_pins(recipe.batches, recipe=recipe, raw=True)
            payload = (json.dumps([semantic_message_to_payload(message) for message in preamble],
                                  ensure_ascii=False, allow_nan=False, separators=(",", ":")) if preamble else "[]")
        if typed_surface:
            right_payload, right_pin, tools = (self._encode_budget_surface(request, right, defer_policy=True)
                                               if defer_policy else self._encode_budget_surface(request, right))
        else:
            detached = request if right is request.messages else replace(request, messages=right, native_history_projection=None)
            right_payload, right_pin, tools = (self._encode_right(detached, defer_policy=True)
                                               if defer_policy else self._encode_right(detached))
        if isinstance(right, NativeRightMessages) and isinstance(right.batch, NativeCompactBatch):
            right_pin = right.batch.raw_handle
        guard = self._guard_value(replay_policy)
        if tools is not None:
            return endpoint, scope, boundary, payload, pins, right_payload, guard, right_pin, tools
        if right_pin is not None:
            return endpoint, scope, boundary, payload, pins, right_payload, guard, right_pin
        return endpoint, scope, boundary, payload, pins, right_payload, guard

    @staticmethod
    def _budget_receipt(value: BudgetReceiptValue, plan: NativeBudgetPlan | None = None,
                        usage_prefix: NativeUsagePrefix | None = None,
                        generation_input: NativeGenerationInput | None = None) -> NativeBudgetReceipt:
        code, diagnostic, estimate, growth, baseline, matched, uncertain, native_window, prepared = value
        if code != BudgetCode.OK:
            raise NativeBudgetError(BudgetCode(code), diagnostic)
        if min(estimate, growth, baseline, prepared) < 0 or estimate != growth + baseline or (not matched and baseline):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native budget receipt")
        return NativeBudgetReceipt(estimate, growth, baseline, matched, uncertain, native_window, prepared, plan, usage_prefix, generation_input)

    def prepare_catalogue_request(self, endpoint: str, digest: str, generation: int, scope: str,
                                  boundary: NativeBoundaryValue, request: LLMRequestIR,
                                  policy: CatalogPolicyRequest, limits: NativeCatalogueBudgetLimits, *,
                                  authorized_output_ceiling: int | None, persist: bool, check_route: bool,
                                  check_history: bool, effort_updates: bool | None,
                                  retain_usage: bool, retain_generate: bool,
                                  compact_preparation: NativeCompactPreparation | None, generation_call: int = 0,
                                  ) -> tuple[RetainedPolicyDecision, NativeReplayGuard | None, PreparedBudgetValue | None]:
        if type(limits.safety_margin) is not int or not 0 <= limits.safety_margin < 2**64:
            raise NativeBudgetError(BudgetCode.LIMIT, "native budget limit outside token range")
        if not self.retains_generate_input or not self.retains_count_input or not self.retains_policy:
            raise NativeBudgetError(BudgetCode.INVALID, "native catalogue request preparation unavailable")
        need_usage = bool(retain_usage and self.retains_usage_prefix and boundary)
        intent = None
        if compact_preparation is not None:
            if not self.prepares_compact or limits.verify or not retain_generate or retain_usage:
                raise NativeBudgetError(BudgetCode.INVALID, "invalid native compact source preparation")
            if compact_preparation.route is not None and not self.owns_compact_replay:
                raise NativeBudgetError(BudgetCode.INVALID, "native compact replay owner unavailable")
            intent = (compact_preparation.pending, compact_preparation.tail, compact_preparation.route)
        value = self._budget_value(endpoint, scope, boundary, request, typed_surface=self.retains_budget_surface, defer_policy=True)
        query: CatalogPolicyQuery = (endpoint, digest, generation, policy, authorized_output_ceiling, persist,
                                     utc_now() if persist else "", effort_updates)
        admission, prepared, attempt, failure = self._require().prepare_catalogue_request(
            (query, (value, limits), need_usage, retain_generate, check_route, check_history, intent, generation_call))
        if type(attempt) is not int or attempt < 0 or (attempt and compact_preparation is None):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue compact attempt")
        if attempt:
            assert compact_preparation is not None
            compact_preparation.started(attempt)
        if failure is not None:
            raise NativeModelError(_failure(failure))
        decision, guard = self._catalogue_admission_receipt(admission, persist=persist, check_route=check_route, check_history=check_history)
        if (guard is None) != (prepared is None):
            raise NativeBudgetError(BudgetCode.INVALID, "native catalogue request preparation receipt incomplete")
        if prepared is not None and compact_preparation is not None and not attempt and prepared[0][0][0][0] == BudgetCode.OK:
            raise NativeBudgetError(BudgetCode.INVALID, "native compact preparation omitted its attempt")
        return decision, guard, prepared

    @staticmethod
    def _budget_advice(value: Any) -> NativeBudgetAdvice | None:
        if value is None:
            return None
        if (type(value) is not tuple or len(value) != 3 or type(value[0]) is not bool
                or any(type(n) is not int or n < 0 for n in value[1:])):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native budget admission advice")
        return NativeBudgetAdvice(*value)

    def catalogue_budget_receipt(self, endpoint: str, scope: str, boundary: NativeBoundaryValue,
                                 request: LLMRequestIR, value: PreparedBudgetValue, *,
                                 retain_usage: bool, retain_generate: bool) -> NativeBudgetReceipt:
        (planned, usage), seed = value
        measured, physical, target, count, premium, terms = planned[:6]
        advice = self._budget_advice(planned[6]) if len(planned) == 7 else None
        # Reject the typed measurement before interpreting any successful input.
        if measured[0] != BudgetCode.OK:
            return self._budget_receipt(measured)
        # Catalogue generation keeps the measured prefix on its native owner.
        need_usage = bool(retain_usage and self.retains_usage_prefix and boundary and not self.owns_generation_terminal)
        if (usage is not None) != need_usage or (seed is not None) != retain_generate:
            raise NativeBudgetError(BudgetCode.INVALID, "native catalogue preparation omitted or added retained input")
        action = BudgetCountAction(count)
        if ((action is BudgetCountAction.LOCAL) != (terms is None)
                or (action is BudgetCountAction.LOCAL) != (advice is not None)):
            raise NativeBudgetError(BudgetCode.INVALID, "inconsistent native catalogue count plan")
        prefix = NativeUsagePrefix(weakref.ref(request), (endpoint, scope), usage) if usage is not None else None
        generation = NativeGenerationInput(weakref.ref(request), endpoint, seed) if seed is not None else None
        source = weakref.ref(request) if terms is not None else None
        return self._budget_receipt(measured, NativeBudgetPlan(physical, target, action, premium, terms, source, advice), prefix, generation)

    def measure_budget(self, endpoint: str, scope: str, boundary: NativeBoundaryValue, request: LLMRequestIR,
                       *, replay_policy: ReplayGuard | None = None, limits: BudgetLimits | None = None,
                       retain_usage: bool = False, retain_generate: bool = False,
                       compact_preparation: NativeCompactPreparation | None = None) -> NativeBudgetReceipt:
        binding = self._require()
        if limits is not None:
            if not self.plans_budget:
                raise NativeBudgetError(BudgetCode.INVALID, "model image does not provide budget planning")
            if any(type(n) is not int or not 0 <= n < 2**64 for n in (limits[:1] if isinstance(limits, NativeCatalogueBudgetLimits) else limits[:6])):
                raise NativeBudgetError(BudgetCode.LIMIT, "native budget limit outside token range")
        if compact_preparation is not None and (
            not self.prepares_compact or not self.retains_generate_input or limits is None
            or limits.verify or not retain_generate or retain_usage
        ):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native compact source preparation")
        value = self._budget_value(endpoint, scope, boundary, request, replay_policy, typed_surface=self.retains_budget_surface)
        if limits is None:
            return self._budget_receipt(binding.measure_budget(value))
        prefix = None
        generation = None
        handle = None
        need_usage = bool(retain_usage and self.retains_usage_prefix and boundary)
        if retain_generate and self.retains_generate_input:
            if compact_preparation is not None:
                compact_value = ((value, limits), compact_preparation.pending, compact_preparation.tail)
                if compact_preparation.route is not None:
                    if not self.owns_compact_replay:
                        raise NativeBudgetError(BudgetCode.INVALID, "native compact replay owner unavailable")
                    attempt, prepared = _tagged(binding.prepare_compact_generation((*compact_value, compact_preparation.route)))
                else:
                    attempt, prepared = _tagged(binding.prepare_compact_generation(compact_value))
                if type(attempt) is not int or attempt < 0:
                    raise NativeBudgetError(BudgetCode.INVALID, "invalid native compact attempt")
                if attempt:
                    # Transfer cleanup responsibility before decoding the budget receipt.
                    compact_preparation.started(attempt)
                (planned, handle), seed = prepared
                if not attempt and planned[0][0] == BudgetCode.OK:
                    raise NativeBudgetError(BudgetCode.INVALID, "native compact preparation omitted its attempt")
            else:
                (planned, handle), seed = binding.prepare_generation(((value, limits), need_usage))
            if planned[0][0] == BudgetCode.OK:
                if seed is None:
                    raise NativeBudgetError(BudgetCode.INVALID, "native budget omitted its generation input")
                generation = NativeGenerationInput(weakref.ref(request), endpoint, seed)
        elif need_usage:
            planned, handle = binding.plan_generation_budget((value, limits))
        else:
            plan = binding.plan_count_request if self.retains_count_input else binding.plan_budget
            planned = plan((value, limits))
        if need_usage and planned[0][0] == BudgetCode.OK:
            if handle is None:
                raise NativeBudgetError(BudgetCode.INVALID, "native budget omitted its usage prefix")
            prefix = NativeUsagePrefix(weakref.ref(request), (endpoint, scope), handle)
        measured, physical, target, count, premium, terms = planned[:6]
        advice = self._budget_advice(planned[6]) if len(planned) == 7 else None
        action = BudgetCountAction(count)
        if (action is BudgetCountAction.LOCAL) != (terms is None):
            raise NativeBudgetError(BudgetCode.INVALID, "inconsistent native budget count plan")
        source = weakref.ref(request) if self.retains_count_input and terms is not None else None
        return self._budget_receipt(measured, NativeBudgetPlan(physical, target, action, premium, terms, source, advice), prefix, generation)

    def settle_budget(self, plan: NativeBudgetPlan, count: int | None) -> NativeBudgetDecision:
        if plan.terms is None or self._settle_count is None:
            raise NativeBudgetError(BudgetCode.INVALID, "budget plan has no pending provider count")
        if count is not None and (type(count) is not int or not 0 <= count < 2**64):
            raise NativeBudgetError(BudgetCode.LIMIT, "provider count outside native token range")
        code, high, low, target, premium = self._settle_count((plan.terms, count))
        if code != BudgetCode.OK:
            raise NativeBudgetError(BudgetCode(code), "required count unavailable" if code == BudgetCode.INVALID else "native count settlement unavailable")
        return NativeBudgetDecision((high << 64) | low, target, premium)

    def remember_budget(self, endpoint: str, scope: str, boundary: NativeBoundaryValue, request: LLMRequestIR,
                        response: LLMMessageIR, tokens: int, *, usage_prefix: NativeUsagePrefix | None = None) -> None:
        if not 0 <= tokens <= 0xFFFFFFFFFFFFFFFF:
            raise NativeBudgetError(BudgetCode.LIMIT, "native usage boundary token range")
        pin = response.native_response_pin
        value = pin.handle if pin is not None else None
        if value is None:
            value = json.dumps(semantic_message_to_payload(response), ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        binding = self._require()
        if usage_prefix is not None:
            if usage_prefix.source() is not request or usage_prefix.binding != (endpoint, scope):
                raise NativeBudgetError(BudgetCode.INVALID, "measured usage binding changed")
            # The live cache profile can change while the measured request is in flight.
            self._budget_receipt(binding.remember_usage((usage_prefix.handle, value, tokens, boundary)))
            return
        self._budget_receipt(binding.remember_budget((self._budget_value(endpoint, scope, boundary, request, typed_surface=self.retains_budget_surface), value, tokens)))

    def forget_left(self, token: NativeLeftToken) -> None:
        code, diagnostic, _, _ = self._require().forget_left(token.access)
        if code != LeftCode.OK:
            raise NativeLeftError(LeftCode(code), diagnostic)

    def _measured_opening(self, endpoint: str, request: LLMRequestIR, seed: NativeGenerationInput,
                          config: EndpointConfiguration | None, timeout_ms: int, poll: bool,
                          left: NativeLeftToken | None, layout: NativeInputLayout) -> OpeningValue:
        if seed.source() is not request or seed.endpoint != endpoint or config is None or config.endpoint_id != endpoint:
            raise NativeModelError(NativeFailure(FailureKind.INVALID_REQUEST, SubmissionExtent.NOT_SUBMITTED,
                                                 "retained generation request binding changed"))
        if not 0 < timeout_ms <= 0xFFFFFFFF:
            raise NativeModelError(NativeFailure(FailureKind.INVALID_REQUEST, SubmissionExtent.NOT_SUBMITTED, "invalid timeout"))
        return (seed.handle, self._mount_value(config), timeout_ms, poll, left.access if left else None,
                layout.skip, layout.preamble, layout.leading, layout.active)

    def recovery_settings(self, value: RecoveryPolicyInput) -> OutputRecoverySettings:
        if not self.owns_recovery_policy:
            raise LLMTransportError("native output recovery policy unavailable")
        return OutputRecoverySettings(*self._binding_module.compile_model_recovery_policy(value))

    def recovery_committed_tools(self, response: LLMResponseIR) -> bool:
        if not self.owns_recovery_policy:
            raise LLMTransportError("native output recovery policy unavailable")
        pin = response.message.native_response_pin
        if pin is None or pin.kind is not NativeIRPinKind.RESPONSE:
            raise LLMTransportError("native recovery requires an immutable response pin")
        return self._binding_module.model_recovery_committed_tools(pin.handle)

    @staticmethod
    def recovery_fragment(response: LLMResponseIR) -> RecoveryFragmentValue:
        pin = response.message.native_response_pin
        if pin is None or pin.kind is not NativeIRPinKind.RESPONSE:
            raise LLMTransportError("native recovery requires an immutable response pin")
        return pin.handle, response.attempt_ids

    def recovery_transaction(self, endpoint: str, policy: RecoveryPolicyInput | RecoveryIntent, first: LLMResponseIR, *,
                             allow_discarded_retry: bool) -> NativeRecoveryTransaction:
        if not self.owns_recovery_transaction:
            raise LLMTransportError("native recovery transaction unavailable")
        return self._binding_module.RecoveryTransaction(
            endpoint, policy, self.recovery_fragment(first), allow_discarded_retry,
            first.native_recovery_binding.handle if first.native_recovery_binding is not None else None,
        )

    def transform_recovery_step(self, command: object | None) -> LLMResponseIR:
        if not self.owns_recovery_transform or command is None:
            raise LLMTransportError("native output recovery transform unavailable")
        value = self._observation(self._require().recover_transform(command))
        if isinstance(value, NativeFailure):
            raise NativeModelError(value)
        if not isinstance(value, NativeComplete):
            raise LLMTransportError("native recovery transform omitted its typed response")
        return value.response

    def recover_transform(self, endpoint: str, retained: tuple[LLMResponseIR, ...], *,
                          discarded: tuple[LLMResponseIR, ...] = (), sanitize: bool = False) -> LLMResponseIR:
        return self.transform_recovery_step((endpoint, 0 if sanitize else 1,
            tuple(self.recovery_fragment(response) for response in retained),
            tuple(self.recovery_fragment(response) for response in discarded)))

    @staticmethod
    def _recovery_budget_receipt(value: Any) -> NativeRecoveryBudgetReceipt:
        if type(value) is not tuple or len(value) != 9:
            raise LLMTransportError("invalid native recovery budget receipt")
        ticket, admitted, estimate, target, high, premium, source, failure, instruction_id = value
        if (type(ticket) is not int or ticket <= 0 or type(admitted) is not bool
                or any(type(n) is not int or n < 0 for n in (estimate, target, high))
                or type(premium) is not bool or type(source) is not int or source not in (0, 1, 2)
                or type(instruction_id) is not str):
            raise LLMTransportError("invalid native recovery budget facts")
        return NativeRecoveryBudgetReceipt(ticket, admitted, estimate, target, high, premium,
            RecoveryBudgetSource(source), _failure(failure) if failure is not None else None, instruction_id)

    @staticmethod
    def _policy_json(value: Mapping[str, Any]) -> str:
        from pal.shared.json_values import thaw_json
        return json.dumps(thaw_json(value), ensure_ascii=False, sort_keys=True,
                          allow_nan=False, separators=(",", ":"))

    def _binding_policy_command(self, assembly: str, *, provider: str, model: str, shape: str, url: str,
                                capabilities: Mapping[str, Any], minimum: int, threshold: int,
                                auth: str, transport: str, context_window: int,
                                strict_endpoint: bool = False, credential_ref: str = "", cold: ColdBindingValue | None = None) -> BindingPolicyCommand:
        base = (str(self._image(assembly)), provider, model, shape, url,
                self._policy_json(capabilities), minimum, threshold, auth, transport, context_window)
        if cold is not None:
            if not strict_endpoint:
                raise ValueError("cold policy observation requires a strict model binding")
            return (*base, True, credential_ref, cold)
        return (*base, True, credential_ref) if strict_endpoint else base

    def binding_policy(self, assembly: str, *, provider: str, model: str, shape: str, url: str,
                       capabilities: Mapping[str, Any], minimum: int, threshold: int,
                       auth: str = "api_key_ref", transport: str = "http", context_window: int = 0,
                       strict_endpoint: bool = False, credential_ref: str = "") -> NativeBindingPolicy:
        if not self.owns_binding_policy:
            raise RuntimeError("native model endpoint binding policy unavailable")
        key = self._binding_policy_command(assembly, provider=provider, model=model, shape=shape,
            url=url, capabilities=capabilities, minimum=minimum, threshold=threshold,
            auth=auth, transport=transport, context_window=context_window, strict_endpoint=strict_endpoint,
            credential_ref=credential_ref)
        return self._binding_policy_for_command(key)

    def bound_binding_policy(self, spec: LLMEndpointSpec, assembly: str, *,
                             selection: Mapping[str, Any] | None, minimum: int, threshold: int,
                             strict_endpoint: bool = False, observe_cold: bool = False,
                             default_recovery_attempts: int = 3) -> NativeBindingPolicy:
        if not self.owns_binding_policy:
            raise RuntimeError("native model endpoint binding policy unavailable")
        if type(spec) is not LLMEndpointSpec or not spec._validated:
            raise ValueError("native model policy requires a sealed endpoint spec")
        # Only an explicitly selected overlay varies between requests. Do
        # not recreate or serialize the entire sealed capability map on a
        # warm lookup. An overlay is compared by canonical bytes, never by
        # its mutable Python identity.
        overlay = self._policy_json(selection) if selection is not None else None
        cold_scope = (self.secret_store_configured, default_recovery_attempts) if observe_cold and strict_endpoint else None
        lookup: BoundBindingPolicyKey = (id(spec), assembly, minimum, threshold, overlay, strict_endpoint, cold_scope)
        existing = self._bound_binding_commands.get(lookup)
        if existing is not None and existing.spec is spec:
            return self._binding_policy_for_command(existing.command)
        # The retained sealed spec fixes all other cold inputs. Resolve the
        # route identity only on a miss, not for every warm observation.
        cold: ColdBindingValue | None = (self.route_identity(spec), spec.thinking_levels_blob,
                                         spec.supports_vision, *cold_scope) if cold_scope is not None else None
        capabilities = spec.request_capabilities
        if overlay is not None:
            # Use the same detached overlay that formed the key. A live
            # caller mapping may change after serialization.
            capabilities = {**capabilities, "prompt_cache": json.loads(overlay)}
        command = self._binding_policy_command(assembly, provider=spec.provider, model=spec.model_id,
            shape=spec.wire_shape, url=spec.base_url, capabilities=capabilities,
            minimum=minimum, threshold=threshold, auth=spec.auth_kind,
            transport=spec.transport, context_window=spec.context_window or 0, strict_endpoint=strict_endpoint,
            credential_ref=spec.credential_ref, cold=cold)
        value = self._binding_policy_for_command(command)
        # One authoritative DTO cache; this second map retains only the
        # precomputed command key, not another policy implementation.
        if len(self._bound_binding_commands) >= 256:
            self._bound_binding_commands.clear()
        self._bound_binding_commands[lookup] = _BoundBindingPolicyCommand(spec, command)
        return value

    def _binding_policy_for_command(self, key: BindingPolicyCommand) -> NativeBindingPolicy:
        from pal.shared.json_values import freeze_json_mapping
        from pal.llm.cache_policy import CacheProfileError
        cached = self._binding_policies.get(key)
        if cached is not None:
            return cached
        raw, allowed, append, descriptor_error, replay = self._require().typed_binding_policy(key)
        code, system, valid, why, mode, dialect, profile, strategy, affinity, affinity_profile, marker, economic, options, route = raw
        if code != RegistryCode.OK:
            raise NativeModelMountError(RegistryCode(code), system)
        if not valid:
            raise CacheProfileError(why)
        if descriptor_error:
            raise LLMTransportError(descriptor_error)
        # The owner has validated the descriptor and extracted typed effort
        # fields. This adapter only constructs the immutable public DTO.
        wire = json.loads(options)
        if not isinstance(wire, dict):
            raise LLMTransportError("invalid native model endpoint policy receipt")
        append_from = freeze_json_mapping(dict(append))
        counter, compact, physical_window, max_input, standard_input = route
        # An image without a cold replay descriptor declares no family.
        # Retain exact assembly identity only, never infer peer permission.
        replay_facts = ReplayAssemblyFacts(key[0], *(replay[:3] if replay is not None else ("", "", "")))
        cold = None if replay is None else NativeColdBindingPolicy(NativeHistoryAdmission(*replay[3]), replay[4], replay[5], replay[6], replay[7], replay[8])
        value = NativeBindingPolicy(mode, dialect, profile, strategy, affinity, affinity_profile,
                                    marker, economic, freeze_json_mapping(wire),
                                    NativeRoutePolicy(WireShape(counter) if counter else None, compact,
                                                      physical_window, max_input or None, standard_input or None),
                                    append_from, allowed, replay_facts, cold)
        if len(self._binding_policies) >= 256:
            self._binding_policies.clear()
        self._binding_policies[key] = value
        return value

    def compile_mount_options(self, command: _MountOptionsCommand) -> str:
        code, wire = self._mount_options(command)
        if code != 0 or not wire:
            raise LLMTransportError("native mount replay policy conflict" if code == 2 else "native mount options refused")
        return wire

    def cache_lifetime(self, assembly: str, *, provider: str, model: str, shape: str, url: str, auth: str,
                       transport: str, requested_ttls: tuple[str, ...], reminder_ttl: int | None, general: bool) -> NativeCacheLifetime:
        if not self.owns_cache_lifetime:
            raise RuntimeError("native model cache lifetime descriptor unavailable")
        key: CacheLifetimeCommand = (str(self._image(assembly)), provider, model, shape, url, auth, transport,
            tuple(sorted(set(requested_ttls))), reminder_ttl, general)
        cached = self._cache_lifetimes.get(key)
        if cached is not None:
            return cached
        code, system, ttl, source, terms = self._require().cache_lifetime(key)
        if code != RegistryCode.OK:
            raise NativeModelMountError(RegistryCode(code), system)
        if not ttl or not 0 <= source <= 4:
            raise LLMTransportError("invalid model cache lifetime descriptor")
        profile = NativeCacheLifetime(ttl, ("fallback_policy", "provider_policy", "model_policy", "endpoint_policy", "request_cache_ttl")[source], terms)
        if len(self._cache_lifetimes) >= 256:
            self._cache_lifetimes.clear()
        self._cache_lifetimes[key] = profile
        return profile

    def cache_reminder(self, command: CacheReminderCommand) -> CacheReminderValue:
        if not self.owns_cache_lifetime:
            raise RuntimeError("native cache reminder owner unavailable")
        value = self._require().cache_reminder(command)
        if value[0] != 0:
            raise RuntimeError(f"native cache reminder refused: {value[0]}")
        return value

    def cache_anchor_source(self, *, logical_scope_id: str, endpoint_id: str, confirmed_only: bool) -> dict[str, Any]:
        anchor = self._anchor_source
        if anchor is None:
            raise LLMTransportError("native cache source owner unavailable")
        value = _tagged(self._require().cache_anchor((logical_scope_id, endpoint_id, confirmed_only)))
        if value is None:
            return {}
        shell, message_id, dialect, shape, prefix, count, tool_pin, confirmed, scope_safe = value
        if (prefix is None or type(count) is not int or count <= 0 or not message_id or type(confirmed) is not bool
                or confirmed_only and not confirmed or type(scope_safe) is not bool):
            raise LLMTransportError("invalid native cache anchor source receipt")
        request = request_from_payload(json.loads(shell))
        if request.messages or request.request_instructions:
            raise LLMTransportError("native anchor shell contains request body")
        code, detail, ids, wire, raw, facts = anchor.compose(((prefix, prefix, 0, count, None),))
        if code or wire is None or raw is None or len(ids) != count or ids[-1] != message_id:
            raise LLMTransportError("native anchor prefix receipt disagrees with its boundary")

        def read_messages() -> tuple[LLMMessageIR, ...]:
            status, diagnostic, body = anchor.read(raw)
            if status:
                raise LLMTransportError("native anchor prefix read refused")
            return tuple(message_from_payload(message) for message in json.loads(body))

        def conversation_ids(pin: object) -> tuple[str, ...]:
            status, diagnostic, extent, selected = anchor.conversation_ids(pin)
            if status or extent != len(selected):
                raise LLMTransportError("native anchor conversation identity changed")
            return selected

        batch = NativeCompactBatch(ids, wire, raw, NativeHistoryFacts(*facts, compact_scope_clean=scope_safe), conversation_ids)
        request = replace(request, messages=NativeRightMessages(batch, (), read_messages),
                          native_tools=NativeFrozenTools(request.tools, tool_pin) if tool_pin is not None else None)
        reply = {"request": request, "anchor_message_id": message_id, "dialect": dialect, "wire_shape": shape, "compact_scope_safe": scope_safe}
        if not confirmed_only:
            reply["read_confirmed"] = confirmed
        return reply

    def keepalive_account(self, command: KeepaliveAccountCommand) -> KeepaliveAccountValue:
        if not self.owns_keepalive_account:
            raise RuntimeError("native keepalive account unavailable")
        value = self._require().keepalive_account(command)
        if value[0] != 0:
            raise RuntimeError(f"native keepalive account refused: {value[0]}")
        return value

    @staticmethod
    def _terminal_usage_receipt(value: tuple[BudgetReceiptValue, bool]) -> NativeTerminalUsage:
        reply, published = value
        code = BudgetCode(reply[0])
        if type(published) is not bool or (published and code != BudgetCode.OK):
            raise LLMTransportError("invalid native terminal usage receipt")
        return NativeTerminalUsage(code, published)

    def generation_call(self, command: GenerationCallCommandValue) -> NativeGenerationCall:
        if not self.owns_generation_terminal:
            raise LLMTransportError("native catalogue generation call owner unavailable")
        code, action, identity, endpoint, reason, started = self._require().generation_call(command)
        result = NativeGenerationCall(GenerationCallCode(code), GenerationCallAction(action), identity, endpoint, reason, started)
        if (type(identity) is not int or identity < 0 or type(endpoint) is not str or type(started) is not bool
                or type(reason) is not int or not 0 <= reason <= 16):
            raise LLMTransportError("invalid native generation call receipt")
        if result.code is GenerationCallCode.OK:
            if result.action in (GenerationCallAction.ADMITTED, GenerationCallAction.REFRESH) and (identity == 0 or not endpoint):
                raise LLMTransportError("native generation call omitted its authority")
            if result.action is GenerationCallAction.FAILED and (identity or not endpoint):
                raise LLMTransportError("native generation failure omitted its endpoint")
            if result.action is GenerationCallAction.RETIRED and (identity or endpoint):
                raise LLMTransportError("native generation retirement retained its authority")
        return result

    def finish_catalogue_generation(self, first: LLMResponseIR, intent: RecoveryIntent, *,
                                    allow_discarded_retry: bool, generation_call: int = 0) -> NativeGenerationSettled | int:
        if not self.owns_generation_terminal or first.native_generation_terminal is None:
            raise LLMTransportError("native joined generation terminal unavailable")
        tag, value = self._require().finish_catalogue_generation((first.native_generation_terminal.handle, intent,
            self.recovery_fragment(first), allow_discarded_retry, generation_call))
        if tag == 0 and type(value) is tuple and len(value) == 2 and type(value[0]) is bool:
            return NativeGenerationSettled(value[0], self._terminal_usage_receipt(value[1]))
        if tag == 2 and type(value) is int and value > 0:
            return value
        _tagged((tag, value))
        raise LLMTransportError("invalid native generation settlement receipt")

    def start_recovery_program(self, first: LLMResponseIR, intent: RecoveryIntent, *, allow_discarded_retry: bool) -> int:
        pin = first.native_recovery_binding or first.native_generation_terminal
        if not self.owns_recovery_program or pin is None:
            raise LLMTransportError("native recovery program unavailable")
        result = _tagged(self._require().start_recovery_program((pin.handle, intent,
            self.recovery_fragment(first), allow_discarded_retry)))
        if type(result) is not int or result <= 0:
            raise LLMTransportError("invalid native recovery program identity")
        return result

    def advance_recovery_program(self, identity: int, *, timeout_ms: int, poll: bool,
                                 submitted: LLMResponseIR | None = None, cancelled: bool = False
                                 ) -> NativeRecoveryProposal | NativeRecoveryFinished | NativeStreamReceipt:
        tag, value = self._require().advance_recovery_program((identity, timeout_ms, poll, cancelled,
            self.recovery_fragment(submitted) if submitted is not None else None))
        if tag == 2:
            return self._opened_receipt(value, poll)

        def response(raw: Tagged | None) -> LLMResponseIR | None:
            if raw is None:
                return None
            complete = self._observation(raw)
            if not isinstance(complete, NativeComplete):
                raise LLMTransportError("native recovery omitted semantic response")
            return complete.response

        if tag == 3:
            attempt, upper, instruction, permit, previous = value
            if permit is None or (attempt != 0 and (not instruction or previous is None)):
                raise LLMTransportError("native recovery omitted observer facts")
            return NativeRecoveryProposal(attempt, upper, instruction, permit, response(previous))
        if tag == 4:
            raw, event, escalated, attempt, upper, usage = value
            return NativeRecoveryFinished(response(raw), event, escalated, attempt, upper, self._terminal_usage_receipt(usage))
        _tagged((tag, value))
        raise LLMTransportError("invalid native recovery program receipt")

    def abort_recovery_program(self, identity: int) -> None:
        if _tagged(self._require().abort_recovery_program(identity)) != identity:
            raise LLMTransportError("native recovery program abort refused")

    def prepare_recovery_budget(self, command: object | None, *, timeout_ms: int, poll: bool) -> NativeRecoveryBudgetReceipt | NativeStreamReceipt:
        if not self.owns_recovery_budget or command is None or type(timeout_ms) is not int or not 0 < timeout_ms <= 0xffffffff:
            raise LLMTransportError("native recovery budget admission unavailable")
        tagged = self._require().prepare_recovery_budget((command, timeout_ms, poll))
        if tagged[0] == 2:
            return self._opened_receipt(tagged[1], poll)
        return self._recovery_budget_receipt(_tagged(tagged))

    def finish_recovery_budget(self, command: object | None, *, cancelled: bool = False) -> NativeRecoveryBudgetReceipt:
        if not self.owns_recovery_budget or command is None:
            raise LLMTransportError("native recovery budget settlement unavailable")
        return self._recovery_budget_receipt(_tagged(self._require().finish_recovery_budget((command, cancelled))))

    def generate_recovery(self, permit: object, response_id: str, *, stream: bool, timeout_ms: int,
                          poll: bool = False, cache_scope: NativeGenerationCacheScope | None = None,
                          context: NativeGenerationContext | None = None) -> NativeStreamReceipt:
        if not self.owns_recovery_requests or permit is None:
            raise LLMTransportError("native retained recovery request unavailable")
        if type(timeout_ms) is not int or not 0 < timeout_ms <= 0xffffffff or not response_id:
            raise LLMTransportError("invalid native recovery generation identity")
        tagged = self._require().generate_recovery(((False, permit), response_id, stream, timeout_ms, poll,
            cache_scope.wire() if cache_scope is not None else None, (context or NativeGenerationContext()).wire()))
        if tagged[0] != 3:
            raw = _tagged(tagged)  # Preserve typed refusal before reporting an invalid success.
            receipt = self._opened_receipt(raw, poll)
            if poll:
                self.close_poll(receipt.stream_id)
            self.close_stream(receipt.stream_id)
            raise LLMTransportError("native recovery generation omitted projection evidence")
        inner, left_count, right_count, active, access = tagged[1]
        receipt = self._opened_receipt(_tagged(inner), poll)
        try:
            if (type(left_count) is not int or left_count < 0 or type(right_count) is not int or right_count < 0
                    or type(active) is not bool):
                raise LLMTransportError("invalid native recovery projection counts")
            left = None
            if access is not None:
                if (not active or not left_count or type(access) is not tuple or len(access) != 3
                        or type(access[0]) is not str or type(access[1]) is not str or type(access[2]) is not int or access[2] <= 0):
                    raise LLMTransportError("invalid native recovery left authority")
                left = NativeLeftToken(access[0], access[1], access[2], left_count)
            return replace(receipt, recovery_projection=NativeRecoveryProjectionEvidence(left_count, right_count, active, left))
        except BaseException:
            if poll:
                self.close_poll(receipt.stream_id)
            self.close_stream(receipt.stream_id)
            raise

    def generate(self, endpoint: str, request: LLMRequestIR, response_id: str, *, stream: bool, timeout_ms: int,
                 expected_wire: Mapping[str, Any] | None = None, config: EndpointConfiguration | None = None,
                 poll: bool = False, left: NativeLeftToken | None = None,
                 generation_input: NativeGenerationInput | None = None, layout: NativeInputLayout = NativeInputLayout(),
                 cache_scope: NativeGenerationCacheScope | None = None,
                 context: NativeGenerationContext | None = None, retry_limit: int = 1, retry_entropy: int = 0,
                 retain_recovery_binding: bool = False, recovery_permit: object | None = None) -> NativeStreamReceipt:
        if (retain_recovery_binding or recovery_permit is not None) and not self.owns_recovery_binding:
            raise LLMTransportError("native recovery generation binding unavailable")
        if retain_recovery_binding and recovery_permit is not None:
            raise LLMTransportError("recovery continuation cannot mint another binding")
        recovery = (retain_recovery_binding, recovery_permit)
        if type(retry_limit) is not int or not 1 <= retry_limit <= 0xffffffff or type(retry_entropy) is not int or not 0 <= retry_entropy <= 1_000_000:
            raise LLMTransportError("invalid native logical retry policy")
        if retry_limit > 1 and (not self.owns_logical_retry or not poll or expected_wire is not None):
            raise LLMTransportError("native logical retry admission unavailable")
        if context is not None and not self.supports_generation_context:
            raise NativeModelError(NativeFailure(FailureKind.UNSUPPORTED, SubmissionExtent.NOT_SUBMITTED,
                                                 "native generation context unavailable"))
        if cache_scope is not None and cache_scope.compact_token is not None:
            if not self.supports_anthropic_compact_claim or not cache_scope.keepalive_requested:
                raise NativeModelError(NativeFailure(FailureKind.UNSUPPORTED, SubmissionExtent.NOT_SUBMITTED, "native Anthropic compact claim unavailable"))
        if cache_scope is not None and cache_scope.keepalive_requested and not self.supports_anthropic_keepalive_host:
            raise LLMTransportError("native keepalive host unavailable")
        if generation_input is not None:
            if expected_wire is not None:
                raise NativeModelError(NativeFailure(FailureKind.INVALID_REQUEST, SubmissionExtent.NOT_SUBMITTED,
                                                     "retained generation cannot take a wire override"))
            opening = self._measured_opening(endpoint, request, generation_input, config, timeout_ms, poll, left, layout)
            if retain_recovery_binding or recovery_permit is not None:
                tagged = self._require().generate_retained((opening, response_id, stream,
                    cache_scope.wire() if cache_scope is not None else None, (context or NativeGenerationContext()).wire(),
                    (retry_limit, retry_entropy), recovery))
            elif retry_limit > 1:
                tagged = self._require().generate_retained((opening, response_id, stream,
                    cache_scope.wire() if cache_scope is not None else None, (context or NativeGenerationContext()).wire(), (retry_limit, retry_entropy)))
            elif context is not None:
                tagged = self._require().generate_retained((opening, response_id, stream,
                    cache_scope.wire() if cache_scope is not None else None, context.wire()))
            elif cache_scope is None:
                tagged = self._require().generate_retained((opening, response_id, stream))
            else:
                tagged = self._require().generate_retained((opening, response_id, stream, cache_scope.wire()))
        else:
            mount = None if config is None else self._mount_value(config)
            access = left.access if left is not None else None
            proof = "" if expected_wire is None else json.dumps(dict(expected_wire), ensure_ascii=False, allow_nan=False, separators=(",", ":"))
            command = (self._request(endpoint, request, timeout_ms), response_id, stream, proof, mount, poll, access)
            if retain_recovery_binding or recovery_permit is not None:
                tagged = self._require().generate((*command, cache_scope.wire() if cache_scope is not None else None,
                    (context or NativeGenerationContext()).wire(), (retry_limit, retry_entropy), recovery))
            elif retry_limit > 1:
                tagged = self._require().generate((*command, cache_scope.wire() if cache_scope is not None else None,
                    (context or NativeGenerationContext()).wire(), (retry_limit, retry_entropy)))
            elif context is not None:
                tagged = self._require().generate((*command, cache_scope.wire() if cache_scope is not None else None, context.wire()))
            elif cache_scope is None:
                tagged = self._require().generate(command)
            else:
                tagged = self._require().generate((*command, cache_scope.wire()))
        if tagged[0] == 2:
            self._mount_receipt(tagged[1])
            raise LLMTransportError("invalid native model mount refusal")
        return self._opened_receipt(_tagged(tagged), poll)

    def _opened_receipt(self, value: Any, poll: bool, *, heartbeat: bool = False) -> NativeStreamReceipt:
        try:
            receipt = self._stream_receipt(value, poll)
            if heartbeat and (receipt.anthropic is not None or receipt.markers is not None or receipt.wire_description is not None):
                raise LLMTransportError("native keepalive unexpectedly returned generation evidence")
            return receipt
        except LLMTransportError as error:
            # A refused local receipt can still own an unopened provider stream.
            if isinstance(value, tuple) and value and type(value[0]) is int and value[0] > 0:
                number = value[0]
                if poll:
                    try:
                        self.close_poll(number)
                    except Exception as cleanup:
                        error.add_note(f"native poll cleanup failed: {cleanup}")
                try:
                    self.close_stream(number)
                except Exception as cleanup:
                    error.add_note(f"native stream cleanup failed: {cleanup}")
            raise

    def _stream_receipt(self, value: tuple[Any, ...], poll: bool) -> NativeStreamReceipt:
        if len(value) not in (3, 4, 5, 6):
            raise LLMTransportError("invalid native model stream receipt")
        number, wire_bytes, fd = value[:3]
        if len(value) == 4 and value[3] is True:
            if not poll or type(number) is not int or number <= 0 or wire_bytes != 0 or type(fd) is not int or fd < 0:
                raise LLMTransportError("invalid initial logical retry receipt")
            return NativeStreamReceipt(number, 0, fd, retry_pending=True)
        anthropic = None
        if len(value) == 6:
            if value[3] is not None or value[4] is None:
                raise LLMTransportError("invalid native Anthropic stream receipt")
            anthropic = NativeAnthropicEvidence.read(value[5])
            if self.supports_anthropic_ledger_observation and anthropic.observation is None:
                raise LLMTransportError("native Anthropic prepared ledger observation missing")
        markers = NativeCacheMarkerEvidence.read(value[3]) if len(value) in (4, 5) else None
        try:
            description = NativeWireDescription(NativeIRPin(NativeIRPinKind.WIRE_DESCRIPTION, value[4])) if len(value) >= 5 else None
        except (TypeError, ValueError) as exc:
            raise LLMTransportError("invalid native wire description pin") from exc
        if (type(number) is not int or number <= 0 or type(wire_bytes) is not int or wire_bytes < 0
                or type(fd) is not int or (poll and fd < 0) or (not poll and fd != -1)):
            raise LLMTransportError("invalid native model stream receipt")
        return NativeStreamReceipt(number, wire_bytes, fd if poll else None, markers, description, anthropic=anthropic)

    @staticmethod
    def _budget_counted(value: Any) -> NativeBudgetCounted:
        if type(value) is not tuple:
            raise LLMTransportError("invalid native budget count receipt")
        if len(value) == 3:  # Test-only older native ABI.
            return NativeBudgetCounted(*value)
        if len(value) not in (5, 6):
            raise LLMTransportError("invalid native budget count receipt")
        estimate, target, premium, high, failure = value[:5]
        advice = NativeModelHost._budget_advice(value[5]) if len(value) == 6 else None
        if (any(type(n) is not int or n < 0 for n in (estimate, target, high)) or type(premium) is not bool
                or high and failure is None):
            raise LLMTransportError("invalid native budget count settlement")
        return NativeBudgetCounted((high << 64) | estimate, target, premium,
                                   _failure(failure) if failure is not None else None, advice)

    def open_retained_count(self, request: LLMRequestIR, plan: NativeBudgetPlan, config: EndpointConfiguration, *,
                            timeout_ms: int, poll: bool, left: NativeLeftToken | None, skip: int, preamble: str,
                            leading: tuple[object, ...], active: object | None) -> NativeStreamReceipt | NativeBudgetCounted:
        if plan.terms is None or plan.source is None or plan.source() is not request:
            raise NativeBudgetError(BudgetCode.INVALID, "retained count request identity changed")
        if not 0 < timeout_ms <= 0xFFFFFFFF:
            raise NativeModelError(NativeFailure(FailureKind.INVALID_REQUEST, SubmissionExtent.NOT_SUBMITTED, "invalid timeout"))
        tagged = self._require().open_retained_count((plan.terms, self._mount_value(config), timeout_ms, poll,
            left.access if left is not None else None, skip, preamble, leading, active))
        if tagged[0] == 5:
            return self._budget_counted(tagged[1])
        if tagged[0] == 2:
            self._mount_receipt(tagged[1])
            raise LLMTransportError("invalid native count mount refusal")
        return self._stream_receipt(_tagged(tagged), poll)

    def compact_marker_from_pin(self, handle: object, endpoint: str, model: str) -> NativeSealedCompactMarker:
        if not self.seals_compact_marker or handle is None:
            raise LLMTransportError("native compact marker omitted its pin")
        return NativeSealedCompactMarker(handle, endpoint, model, self._read_compact_marker_fields, self._read_compact_marker_prefix)

    def open_owned_successor(self, attempt: int, context: NativeCompactSuccessorContext | None,
                             config: EndpointConfiguration, *, timeout_ms: int, poll: bool) -> NativeStreamReceipt | NativeCompactCount:
        if not self.reuses_compact_successor or not 0 < timeout_ms <= 0xFFFFFFFF:
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native successor preparation")
        if context is None:
            tagged = self._require().open_catalogue_successor((attempt, self._mount_value(config), timeout_ms, poll))
        else:
            if context.limits.verify:
                raise NativeBudgetError(BudgetCode.INVALID, "invalid native successor preparation")
            if any(type(n) is not int or not 0 <= n < 2**64 for n in (context.limits[:1] if isinstance(context.limits, NativeCatalogueBudgetLimits) else context.limits[:6])):
                raise NativeBudgetError(BudgetCode.LIMIT, "native budget limit outside token range")
            guard = self._guard_value(context.guard)
            tagged = self._require().open_owned_successor((attempt, self._mount_value(config),
                (context.scope, context.boundary, guard, context.limits), timeout_ms, poll))
        if tagged[0] == 10:
            self._budget_receipt(tagged[1])
            raise LLMTransportError("invalid native successor budget refusal")
        if tagged[0] == 8:
            return NativeCompactCount(*tagged[1])
        if tagged[0] == 2:
            self._mount_receipt(tagged[1])
            raise LLMTransportError("invalid native successor mount refusal")
        return self._stream_receipt(_tagged(tagged), poll)

    def advance_compact_program(self, attempt: int, measured: CompactDescriptionInput | None = None, *,
                                timeout_ms: int = 0, start: bool = False, submit: bool = False,
                                poll: bool = True) -> NativeCompactProgramResult:
        opening = None
        if measured is not None:
            request, seed, config, left, layout = measured
            opening = self._measured_opening(seed.endpoint, request, seed, config, 180000, poll, left, layout)
        tag, value = self._require().advance_compact_program((attempt, opening, timeout_ms, start, submit, poll))
        if tag == 3:
            return NativeCompactNeedPending()
        if tag == 4:
            return NativeCompactSubmitReady()
        if tag == 5:
            receipt = self._opened_receipt(value[:3], poll)
            markers = value[3]
            if markers is None or (submit and type(markers) is int and markers >= 0):
                return replace(receipt, compact_marker_count=markers)
            if poll:
                self.close_poll(receipt.stream_id)
            self.close_stream(receipt.stream_id)
            raise LLMTransportError("invalid compact program carrier receipt")
        if tag == 6:
            self._mount_receipt(value)
            raise LLMTransportError("invalid compact program mount refusal")
        if tag == 7:
            self._budget_receipt(value)
            raise LLMTransportError("invalid compact program budget refusal")
        return NativeCompactFinished(self._catalogue_compact_result((tag, value)))

    def finalize_catalogue_compact(self, attempt: int) -> tuple[ReplayEnvelope, int, dict[str, Any]]:
        return self._catalogue_compact_result(self._require().finalize_catalogue_compact(attempt))

    def _catalogue_compact_result(self, tagged: Tagged) -> tuple[ReplayEnvelope, int, dict[str, Any]]:
        if tagged[0] == 2:
            if tagged[1][0] != CompactAction.REFUSED:
                raise LLMTransportError("invalid native compact completion refusal")
            raise NativeCompactAdmissionError(tagged[1][2])
        output, marker, tokens, endpoint, model, raw_usage = _tagged(tagged)
        usage = json.loads(raw_usage)
        if not isinstance(usage, dict) or type(tokens) is not int or tokens < 0 or not endpoint or not model:
            raise LLMTransportError("invalid native compact completion facts")
        body = NativeCompactOutput(NativeIRPin(NativeIRPinKind.COMPACT_OUTPUT, output))
        bound = self.compact_marker_from_pin(marker, endpoint, model)
        return ReplayEnvelope(WireShape.OPENAI_RESPONSE, endpoint, model, NativeCompactPayload(body, bound)), tokens, usage

    def complete_compact_replay(self, attempt: int, *, same_adapter: bool | None = None) -> object:
        tagged = self._require().complete_compact_replay((attempt, same_adapter))
        if tagged[0] == 2:
            if tagged[1][0] != CompactAction.REFUSED:
                raise LLMTransportError("invalid native compact completion refusal")
            raise NativeCompactAdmissionError(tagged[1][2])
        return _tagged(tagged)

    def describe_compact_pair(self, attempt: int, source: CompactDescriptionInput, pending: CompactDescriptionInput | None) -> None:
        def opening(input: CompactDescriptionInput) -> OpeningValue:
            request, seed, config, left, layout = input
            return self._measured_opening(seed.endpoint, request, seed, config, 180000, False, left, layout)
        tag, value = self._require().describe_owned_compact_pair((opening(source), opening(pending) if pending is not None else None, attempt))
        if tag == 9:
            if value[0] == CompactAction.REFUSED:
                raise NativeCompactAdmissionError(value[2])
            if value[0] == CompactAction.SUBMIT:
                return
        elif tag == 2:
            self._mount_receipt(value)
        elif tag == 1:
            _tagged((tag, value))
        raise LLMTransportError("invalid native compact description receipt")

    def seal_compact_marker(self, source: NativeCompactionEvidence, successor: NativeCompactionEvidence | None,
                            *, endpoint: str, model: str, origin: str, adapter: str, base: str | None) -> NativeSealedCompactMarker:
        before = source._prefix
        after = successor._prefix if successor is not None else before
        if not self.seals_compact_marker or not isinstance(before, NativeCompactPrefix) or not isinstance(after, NativeCompactPrefix):
            raise LLMTransportError("invalid native compact marker evidence")
        handle = _tagged(self._seal_compact_marker(before.handle, after.handle,
            (endpoint, model, origin, adapter, base, source.effective_effort)))
        if handle is None:
            raise LLMTransportError("native compact marker omitted its pin")
        return NativeSealedCompactMarker(handle, endpoint, model, self._read_compact_marker_fields, self._read_compact_marker_prefix)

    def bound_compact_marker(self, marker: NativeSealedCompactMarker, count: int) -> NativeSealedCompactMarker:
        if not self.seals_compact_marker or type(count) is not int or not 0 <= count < 2**64:
            raise LLMTransportError("invalid native compact marker count")
        handle = _tagged(self._bound_compact_marker(marker.handle, count))
        if handle is None:
            raise LLMTransportError("native compact marker omitted its bound pin")
        return NativeSealedCompactMarker(handle, marker.endpoint, marker.model, self._read_compact_marker_fields, self._read_compact_marker_prefix)

    def begin_compact(self, seed: NativeGenerationInput, *, pending: bool, tail: bool) -> int:
        value = _tagged(self._require().begin_compact((seed.handle, pending, tail)))
        if type(value) is not int or value <= 0:
            raise LLMTransportError("invalid native compact attempt")
        return value

    def control_compact(self, attempt: int, action: CompactControl, *, same_adapter: bool = False) -> CompactStep:
        return self._require().control_compact((attempt, int(action), same_adapter))

    def finish_compact(self, attempt: int, possibly_submitted: bool) -> bool:
        return self._require().finish_compact((attempt, possibly_submitted))

    def prepare_auxiliary(self, endpoint: str, request: LLMRequestIR, *, kind: NativeAuxKind,
                          mode: NativeCountMode = NativeCountMode.GENERATION, target: int = 0,
                          timeout_ms: int, config: EndpointConfiguration | None = None, poll: bool = False,
                          left: NativeLeftToken | None = None, budget_plan: NativeBudgetPlan | None = None,
                          measured_input: NativeGenerationInput | None = None, layout: NativeInputLayout = NativeInputLayout(),
                          compact_count: CompactCountQuery | None = None, owned_compact: OwnedCompactQuery | None = None,
                          ) -> NativeStreamReceipt | NativeCounted | NativeSourceTier | NativeCompactCount | NativeCompactionEvidence | NativeCompactDescription:
        if owned_compact is not None and (not self.owns_compact_submit or measured_input is None
                or kind is not (NativeAuxKind.COMPACT if owned_compact[1] is OwnedCompactOp.SUBMIT else NativeAuxKind.DESCRIBE_COMPACT) or target or compact_count is not None
                or budget_plan is not None or mode is not NativeCountMode.GENERATION):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid owned compact operation")
        price_query = mode is NativeCountMode.COMPACT_SOURCE_PRICE
        if compact_count is not None and (not self.owns_compact or measured_input is None or kind is not NativeAuxKind.COUNT or target
                or budget_plan is not None or mode is not (NativeCountMode.COMPACT_SOURCE if compact_count[1] is CompactCountStage.SOURCE else NativeCountMode.GENERATION)):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid retained compact count query")
        if price_query and (not self.prices_compact_source or measured_input is None or kind is not NativeAuxKind.COUNT or target):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid retained compact source price query")
        if measured_input is not None:
            if budget_plan is not None:
                raise NativeBudgetError(BudgetCode.INVALID, "conflicting count plans")
            opening = self._measured_opening(endpoint, request, measured_input, config, timeout_ms, poll, left, layout)
            if owned_compact is not None:
                tagged = self._require().open_owned_compact((opening, owned_compact[0], int(owned_compact[1])))
            elif compact_count is not None:
                tagged = self._require().open_compact_count((opening, compact_count[0], int(compact_count[1])))
            elif price_query:
                tagged = self._require().open_source_price(opening)
            elif kind is NativeAuxKind.DESCRIBE_COMPACT and mode is NativeCountMode.GENERATION and not target and self._select_compact_prefix is not None:
                tagged = self._require().describe_retained_input(opening)
            else:
                tagged = self._require().prepare_retained_aux((opening, int(kind), int(mode), target))
        else:
            mount = None if config is None else self._mount_value(config)
            value = (self._request(endpoint, request, timeout_ms), int(kind), int(mode), target, mount, poll,
                     left.access if left is not None else None)
            if budget_plan is None:
                tagged = self._require().prepare_aux(value)
            else:
                if not self.joins_budget_count or budget_plan.terms is None or kind is not NativeAuxKind.COUNT:
                    raise NativeBudgetError(BudgetCode.INVALID, "invalid planned native count")
                tagged = self._require().prepare_budget_count((value, budget_plan.terms))
        if tagged[0] == 5:
            if budget_plan is None:
                raise LLMTransportError("unexpected settled budget receipt")
            return self._budget_counted(tagged[1])
        if tagged[0] == 2:
            self._mount_receipt(tagged[1])
            raise LLMTransportError("invalid native auxiliary mount refusal")
        if tagged[0] == 9:
            if owned_compact is None:
                raise LLMTransportError("invalid owned compact admission receipt")
            if tagged[1][0] == CompactAction.REFUSED:
                raise NativeCompactAdmissionError(tagged[1][2])
            if (not self.owns_compact_replay or kind is not NativeAuxKind.DESCRIBE_COMPACT
                    or tagged[1][0] not in (CompactAction.DESCRIBE, CompactAction.SUBMIT)):
                raise LLMTransportError("invalid owned compact description receipt")
            return NativeCompactDescription(tagged[1])
        if tagged[0] == 8:
            if compact_count is None:
                raise LLMTransportError("unexpected cached compact count receipt")
            return NativeCompactCount(*tagged[1])
        if tagged[0] == 7:
            if not price_query or type(tagged[1]) is not bool:
                raise LLMTransportError("invalid cached source price receipt")
            return NativeSourceTier(tagged[1])
        if tagged[0] == 3:
            if kind is not NativeAuxKind.COUNT or price_query or compact_count is not None:
                raise LLMTransportError("unexpected cached auxiliary receipt")
            return NativeCounted(int(tagged[1]))
        if tagged[0] == 6:
            if kind is not NativeAuxKind.DESCRIBE_COMPACT or self._select_compact_prefix is None:
                raise LLMTransportError("unexpected pinned compact evidence")
            handle, effort = tagged[1]
            if handle is None or (effort is not None and not isinstance(effort, str)):
                raise LLMTransportError("invalid pinned compact evidence")
            return NativeCompactionEvidence(NativeCompactPrefix(handle, self._read_compact_prefix, self._select_compact_prefix), effort)
        if tagged[0] == 4:
            if kind is not NativeAuxKind.DESCRIBE_COMPACT:
                raise LLMTransportError("unexpected native compact evidence")
            from pal.shared.json_values import freeze_json_mapping
            payload = json.loads(tagged[1])
            effort = payload["effective_effort"]
            if effort is not None and not isinstance(effort, str):
                raise LLMTransportError("invalid native effort evidence")
            return NativeCompactionEvidence(tuple(freeze_json_mapping(item) for item in payload["covered_prefix"]), effort)
        raw = _tagged(tagged)
        receipt = self._stream_receipt(raw[:3], poll)
        try:
            if kind is NativeAuxKind.COMPACT and len(raw) == 4 and type(raw[3]) is int and raw[3] >= 0:
                return replace(receipt, compact_marker_count=raw[3])
            if len(raw) != 3 or (kind is NativeAuxKind.COMPACT and self.supports_compact_cache_markers):
                raise LLMTransportError("invalid native auxiliary wire receipt")
            return receipt
        except BaseException as error:
            if receipt.poll_fd is not None:
                try:
                    self.close_poll(receipt.stream_id)
                except Exception as cleanup:
                    error.add_note(f"native auxiliary poll cleanup failed: {cleanup}")
            try:
                self.close_stream(receipt.stream_id)
            except Exception as cleanup:
                error.add_note(f"native auxiliary stream cleanup failed: {cleanup}")
            raise

    @staticmethod
    def _compact_proposal(value: str | tuple[object, str] | tuple[object, str, object]) -> NativeCompactionProposal:
        from pal.shared.json_values import freeze_json_mapping
        if isinstance(value, tuple):
            if len(value) not in (2, 3):
                raise LLMTransportError("invalid native compact proposal")
            handle, meta = value[:2]
            body = NativeCompactOutput(NativeIRPin(NativeIRPinKind.COMPACT_OUTPUT, handle))
            fields = json.loads(meta)
            return NativeCompactionProposal(body, freeze_json_mapping(fields["usage"]), freeze_json_mapping(fields["diagnostics"]),
                                            NativeIRPin(NativeIRPinKind.COMPACT_MARKER, value[2]) if len(value) == 3 else None)
        payload = json.loads(value)
        return NativeCompactionProposal(tuple(freeze_json_mapping(item) for item in payload["output"]),
                                        freeze_json_mapping(payload["usage"]), freeze_json_mapping(payload["diagnostics"]))

    @staticmethod
    def _observation(value: Tagged) -> NativeObservation:
        kind, payload = value
        if kind in (25, 26):
            if type(payload) is not tuple or len(payload) != 2 or payload[1] is None:
                raise LLMTransportError("invalid native recovery binding receipt")
            result = NativeModelHost._observation(payload[0])
            if not isinstance(result, NativeComplete):
                raise LLMTransportError("native generation binding does not name a terminal response")
            pin = NativeRecoveryBindingPin(payload[1])
            if kind == 26:
                return replace(result, response=replace(result.response, native_generation_terminal=pin))
            if result.response.finish_reason.value != "length":
                raise LLMTransportError("native recovery binding does not name a length response")
            return replace(result, response=replace(result.response, native_recovery_binding=pin))
        if kind == 23:
            if type(payload) is not tuple or len(payload) != 5:
                raise LLMTransportError("invalid rejected attempt receipt")
            response_id, index, delay, reason, raw = payload
            failure = NativeModelHost._observation(raw)
            if (type(response_id) is not str or not response_id or type(index) is not int or index < 0
                    or type(delay) is not int or (delay != 0 and not 500 <= delay <= 40_000)
                    or type(reason) is not int or not 0 <= reason <= 16 or not isinstance(failure, NativeFailure)):
                raise LLMTransportError("invalid rejected attempt facts")
            return NativeAttemptRejected(response_id, index, delay, reason, failure)
        if kind == 24:
            if type(payload) is not tuple or len(payload) != 6:
                raise LLMTransportError("invalid opened attempt receipt")
            response_id, index, wire_bytes, markers, description, economic = payload
            if (type(response_id) is not str or not response_id or type(index) is not int or index <= 0
                    or type(wire_bytes) is not int or wire_bytes <= 0 or (economic is not None and description is None)):
                raise LLMTransportError("invalid opened attempt facts")
            try:
                wire = NativeWireDescription(NativeIRPin(NativeIRPinKind.WIRE_DESCRIPTION, description)) if description is not None else None
            except (TypeError, ValueError) as exc:
                raise LLMTransportError("invalid retry wire description") from exc
            return NativeAttemptOpened(response_id, index, wire_bytes,
                NativeCacheMarkerEvidence.read(markers) if markers is not None else None, wire,
                NativeAnthropicEvidence.read(economic) if economic is not None else None)
        if kind == 22:
            base, capture = payload
            if type(base) is not tuple or len(base) != 2 or base[0] not in (5, 7, 14, 15):
                raise LLMTransportError("invalid native diagnostic terminal receipt")
            observation = NativeModelHost._observation(base)
            if not isinstance(observation, (NativeFailure, NativeComplete)):
                raise LLMTransportError("native diagnostic receipt is not terminal")
            return replace(observation, diagnostic_frames=NativeDiagnosticFrames.read(capture))
        if kind == 0:
            if payload is None:
                return NativeActivity()
            if len(payload) == 1:
                if payload[0] is not True:
                    raise LLMTransportError("invalid native socket frame receipt")
                return NativeActivity(first_socket_frame=True)
            if len(payload) == 4:
                if ((payload[0] is not None and type(payload[0]) is not int) or (payload[0] is None and payload[1] != ())
                        or type(payload[2]) is not int or payload[2] <= 0 or type(payload[3]) is not bool):
                    raise LLMTransportError("invalid native wire send receipt")
                return NativeActivity(payload[0], payload[1], wire_bytes=payload[2], previous_parent=payload[3])
            if len(payload) == 3:
                if payload[0] is not None or payload[1] != ():
                    raise LLMTransportError("invalid native provider activity receipt")
                return NativeActivity(evidence=NativeProviderEvidence.read(json.loads(payload[2])))
            return NativeActivity(payload[0], payload[1])
        if kind == 1:
            return NativeText(payload)
        if kind == 2:
            return NativeReasoning(*payload)
        if kind == 3:
            call = json.loads(payload)
            return NativeTool(ToolCallIR(call["call_id"], call["name"], call["arguments"]))
        if kind == 4:
            return NativeItem(*payload)
        if kind in (10, 11, 12, 13):
            if type(payload) is not tuple or len(payload) not in (6, 7):
                raise LLMTransportError("invalid native preview receipt")
            view, raw_pin, raw_preview, sequence, count, has_tools = payload[:6]
            commits = payload[6] if len(payload) == 7 else None
            if len(payload) == 7 and type(commits) is not int:
                raise LLMTransportError("invalid native preview commitment count")
            pin = NativeIRPin(NativeIRPinKind.ASSISTANT_DELTA, raw_pin)
            preview = NativePreviewReceipt(NativeIRPin(NativeIRPinKind.ASSISTANT_PREVIEW, raw_preview), sequence, count, has_tools, commits)
            if kind == 10:
                return NativeText(view, pin, preview)
            if kind == 11:
                return NativeReasoning(*view, pin, preview)
            if kind == 12:
                call = json.loads(view)
                return NativeTool(ToolCallIR(call["call_id"], call["name"], call["arguments"]), pin, preview)
            if commits is not None:
                if type(view) is not tuple or len(view) != 4:
                    raise LLMTransportError("invalid native item commitment receipt")
                item, item_kind, call_id, linked = view
                call = None
                if linked is not None:
                    fields = json.loads(linked)
                    call = ToolCallIR(fields["call_id"], fields["name"], fields["arguments"])
                    if call.call_id != call_id:
                        raise LLMTransportError("native item commitment call identity changed")
                return NativeItem(item, item_kind, call_id, pin, preview, call)
            return NativeItem(*view, pin, preview)
        if kind in (5, 14, 15):
            if kind in (14, 15) and (type(payload) is not tuple or len(payload) != 4):
                raise LLMTransportError("invalid indexed native terminal receipt")
            if isinstance(payload, tuple):
                if len(payload) not in (2, 3, 4):
                    raise LLMTransportError("invalid native terminal receipt")
                raw, raw_pin = payload[:2]
                if raw_pin is None:
                    raise LLMTransportError("native terminal has no response pin")
                pin = NativeIRPin(NativeIRPinKind.RESPONSE, raw_pin)
                fields = json.loads(raw)
                evidence = NativeProviderEvidence.read(fields.pop("provider_evidence")) if "provider_evidence" in fields else None
                if len(payload) >= 3:
                    shape, endpoint, model, has_source = payload[2]
                    receipt = NativeReplayReceipt(pin, WireShape(shape), endpoint, model, has_source)
                    replay = ReplayEnvelope(receipt.wire_shape, endpoint, model,
                        NativeReplayPayload(receipt, False),
                        NativeReplayPayload(receipt, True) if has_source else None)
                    parts = None
                    if len(payload) == 4:
                        facts = payload[3]
                        if kind == 15:
                            if type(facts) is not tuple or len(facts) != 5 or type(facts[4]) is not bool:
                                raise LLMTransportError("invalid native answer classification")
                            count, text, reasoning, locators, nonblank = facts
                        else:
                            count, text, reasoning, locators = facts
                            nonblank = None
                        calls = tuple(NativeCallLocator(call_id, position) for call_id, position in locators)
                        terminal_parts = (NativeTerminalPartsReceipt(pin, count, text, reasoning, calls) if kind == 5
                            else NativeIndexedTerminalReceipt(pin, count, text, reasoning, calls, nonblank))
                        parts = NativeTerminalParts(terminal_parts)
                    return NativeComplete(response_from_native_facts(fields, replay, pin, parts), evidence)
                response = response_from_payload(fields)
                object.__setattr__(response.message, "native_response_pin", pin)
                return NativeComplete(response, evidence)
            fields = json.loads(payload)
            evidence = NativeProviderEvidence.read(fields.pop("provider_evidence")) if "provider_evidence" in fields else None
            return NativeComplete(response_from_payload(fields), evidence)
        if kind == 21:
            return NativeKeepaliveCompleted(NativeProviderEvidence.read(json.loads(payload)))
        if kind == 6:
            return NativeCancelled()
        if kind == 7:
            return _failure(payload)
        if kind == 19:
            return NativeCompactCount(*payload)
        if kind == 18:
            if type(payload) is not bool:
                raise LLMTransportError("invalid joined source price receipt")
            return NativeSourceTier(payload)
        if kind == 17:
            return NativeModelHost._budget_counted(payload)
        if kind == 8:
            return NativeCounted(int(payload))
        if kind in (9, 16):
            return NativeModelHost._compact_proposal(payload)
        raise LLMTransportError("invalid native model observation tag")

    def next(self, stream: int) -> NativeObservation:
        return self._observation(self._require().next(stream))

    @staticmethod
    def _poll_error(value: tuple[int, int]) -> NativePollError | None:
        code, system = value
        return None if code == PollCode.OK else NativePollError(PollCode(code), system)

    def begin_delay(self, milliseconds: int) -> NativeDelayTicket:
        if not self.supports_retry_delay:
            raise LLMTransportError("native retry delay unavailable")
        code, system, number, fd = self._require().begin_delay(milliseconds)
        if error := self._poll_error((code, system)):
            raise error
        if type(number) is not int or number <= 0 or type(fd) is not int or fd < 0:
            raise LLMTransportError("invalid native delay ticket")
        return NativeDelayTicket(number, fd)

    def take_delay(self, ticket: NativeDelayTicket) -> NativeDelayOutcome:
        code, system, outcome, timer_error = self._require().take_delay(ticket.number)
        if error := self._poll_error((code, system)):
            raise error
        result = NativeDelayOutcome(outcome)
        if result is NativeDelayOutcome.FAILED:
            raise NativePollError(PollCode.IO, timer_error)
        return result

    def cancel_delay(self, ticket: NativeDelayTicket) -> None:
        if error := self._poll_error(self._require().cancel_delay(ticket.number)):
            raise error

    def begin_poll(self, stream: int, *, presentation: bool = False) -> int:
        binding = self._require()
        if presentation and self.filters_presentation_activity:
            status, ticket = binding.begin_presentation_poll(stream)
        else:
            status, ticket = binding.begin_poll(stream)
        if error := self._poll_error(status):
            raise error
        if type(ticket) is not int or ticket <= 0:
            raise LLMTransportError("invalid native poll ticket")
        return ticket

    def take_poll(self, stream: int, ticket: int) -> tuple[NativeObservation | None, NativePollError | None]:
        status, value = self._require().take_poll((stream, ticket))
        return (self._observation(value) if value is not None else None), self._poll_error(status)

    def take_presentation_poll(self, stream: int, ticket: int, response_id: str) -> tuple[NativeObservation | NativePresentationUpdate | None, NativePollError | None]:
        if not self.presents_native_updates:
            raise LLMTransportError("native presentation poll unavailable")
        status, value = self._require().take_presentation_poll((stream, ticket))
        error = self._poll_error(status)
        if value is None:
            return None, error
        kind, payload = value
        if kind != 20:
            return self._observation(value), error
        if type(payload) is not tuple or len(payload) != 7:
            raise LLMTransportError("invalid native presentation receipt")
        delta, fragment, raw_preview, sequence, count, has_tools, commits = payload
        kinds = (LLMResponseDeltaKind.TEXT, LLMResponseDeltaKind.REASONING,
                 LLMResponseDeltaKind.TOOL_CALL, LLMResponseDeltaKind.ITEM_COMMITTED)
        if type(delta) is not int or not 0 <= delta < len(kinds) or type(commits) is not int:
            raise LLMTransportError("invalid native presentation facts")
        preview = NativePreviewReceipt(NativeIRPin(NativeIRPinKind.ASSISTANT_PREVIEW, raw_preview),
                                       sequence, count, has_tools, commits)
        return NativePresentationUpdate(kinds[delta], fragment, response_id, preview), error

    def close_poll(self, stream: int) -> None:
        if error := self._poll_error(self._require().close_poll(stream)):
            raise error

    def cancel(self, stream: int) -> None:
        _tagged(self._require().cancel(stream))

    def close_stream(self, stream: int) -> None:
        _tagged(self._require().close_stream(stream))

    def accept_stream(self, stream: int) -> NativeAnthropicSettlement | NativeCarrierSettlement | None:
        """Close a physically joined stateful generation with explicit acceptance."""
        value = _tagged(self._require().accept_stream(stream))
        if type(value) is int and self.supports_retained_marker_keepalive and value > 0:
            return NativeCarrierSettlement(NativeKeepaliveToken(value))
        return NativeAnthropicSettlement.read(value) if value is not None else None

    def prepare_keepalive(self, endpoint: str, token: NativeKeepaliveToken, *, timeout_ms: int, poll: bool = False) -> NativeStreamReceipt:
        if not self.supports_anthropic_keepalive_host:
            raise LLMTransportError("native keepalive host unavailable")
        value = _tagged(self._require().prepare_keepalive((token, endpoint, timeout_ms, poll)))
        return self._opened_receipt(value, poll, heartbeat=True)

    def drop_keepalive(self, token: NativeKeepaliveToken) -> None:
        if not self.supports_anthropic_keepalive_host:
            raise LLMTransportError("native keepalive host unavailable")
        _tagged(self._require().drop_keepalive(token))

    def apply_usage(self, value: UsageCommand) -> UsageReceipt:
        if not self.owns_usage_ledger:
            raise LLMTransportError("native usage accounting unavailable")
        return self._require().apply_usage(value)

    def read_endpoint_catalog(self, enabled_only: bool) -> EndpointCatalogReceipt:
        if not self.owns_endpoint_catalog:
            raise LLMTransportError("native endpoint catalogue unavailable")
        return self._require().read_endpoint_catalog(enabled_only)

    def read_endpoint_catalog_revision(self, query: EndpointRevisionQuery) -> EndpointRevisionReceipt:
        if not self.owns_endpoint_catalog_revision:
            raise LLMTransportError("native endpoint catalogue revision unavailable")
        return self._require().read_endpoint_catalog_revision(query)

    def resolve_configured_effort_batch(self, value: tuple[EffortQuery, ...]) -> EffortBatchReceipt:
        if not self.owns_effort_batch:
            raise LLMTransportError("native effort settings batch unavailable")
        return self._require().resolve_configured_effort_batch(value)

    def resolve_configured_effort(self, value: EffortQuery) -> EffortReceipt:
        if not self.owns_effort_resolution:
            raise LLMTransportError("native effort settings owner unavailable")
        return self._require().resolve_configured_effort(value)

    def selection_settings(self, value: SelectionCommand) -> SelectionReceipt:
        if not self.owns_selection_settings:
            raise LLMTransportError("native selection service unavailable")
        return self._require().selection_settings(value)

    def apply_settings(self, value: SettingsCommand) -> SettingsReceipt:
        if not self.owns_settings_store:
            raise LLMTransportError("native model settings store unavailable")
        return self._require().apply_settings(value)

    def snapshot_settings(self, value: SettingsSnapshotCommand) -> SettingsSnapshotReceipt:
        if not self.owns_settings_snapshot:
            raise LLMTransportError("native model settings snapshot unavailable")
        return self._require().snapshot_settings(value)

    def cache_configuration(self, value: CacheConfigurationCommand) -> CacheConfigurationReceipt:
        if not self.owns_cache_configuration:
            raise LLMTransportError("native cache configuration unavailable")
        return self._require().cache_configuration(value)

    def assess_catalogue_switch(self, endpoint: str, digest: str, generation: int, history: LLMRequestIR,
                                fixed: LLMRequestIR | None, policy: CatalogPolicyRequest, limits: NativeCatalogueBudgetLimits,
                                *, handoff: bool, incompatible: bool, effort_updates: bool | None
                                ) -> tuple[RetainedPolicyDecision, NativeSwitchAssessment | None]:
        if not self.owns_catalogue_switch:
            raise NativeBudgetError(BudgetCode.INVALID, "native catalogue switch owner unavailable")
        if limits.verify or type(limits.safety_margin) is not int or not 0 <= limits.safety_margin < 2**64:
            raise NativeBudgetError(BudgetCode.INVALID, "invalid read-only catalogue switch budget")
        query: CatalogPolicyQuery = (endpoint, digest, generation, policy, None, False, "", effort_updates)
        history_value = self._budget_value(endpoint, "", "", history, typed_surface=self.retains_budget_surface, defer_policy=True)
        fixed_value = (self._budget_value(endpoint, "", "", fixed, typed_surface=self.retains_budget_surface, defer_policy=True)
                       if fixed is not None else None)
        admission, result = self._require().assess_catalogue_switch((query, (history_value, limits), fixed_value, handoff, incompatible))
        decision, guard = self._catalogue_admission_receipt(admission, persist=False, check_route=False, check_history=False)
        if guard is None:
            if result is not None:
                raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue switch refusal")
            return decision, None
        if result is None:
            raise NativeBudgetError(BudgetCode.INVALID, "native catalogue switch omitted its assessment")
        code, diagnostic, stage, advice, history_prepared, fixed_prepared = result
        if code != BudgetCode.OK:
            raise NativeSwitchAdviceError(BudgetCode(code), diagnostic, stage)
        fits, compact, available, output = advice
        if not fits:
            raise ValueError("The target model cannot fit Pal's fixed prompt and tools; Compact cannot help.")
        return decision, NativeSwitchAssessment(compact, available, output, history_prepared, fixed_prepared)

    def assess_switch_advice(self, endpoint: str, history: LLMRequestIR, fixed: LLMRequestIR, *,
                             guard: ReplayGuard, source_model: str | None, target_model: str,
                             handoff: bool, incompatible: bool, budget_compact: bool,
                             target_budget: int, reserved_output: int) -> NativeSwitchAssessment:
        facts: SwitchAdviceFacts = (source_model or "", target_model, source_model is not None,
                                   handoff, incompatible, budget_compact, target_budget, 0, reserved_output)
        history_value = self._budget_value(endpoint, "", "", history, guard, typed_surface=self.retains_budget_surface)
        fixed_guard = replace(guard, check_route=False, check_payload=False) if isinstance(guard, NativeReplayGuard) and (guard.history is not None or guard.catalogue_history) else None
        fixed_value = self._budget_value(endpoint, "", "", fixed, fixed_guard, typed_surface=self.retains_budget_surface)
        code, diagnostic, stage, advice, history_prepared, fixed_prepared = self._require().measure_switch_advice(
            (history_value, fixed_value, facts))
        if code != BudgetCode.OK:
            raise NativeSwitchAdviceError(BudgetCode(code), diagnostic, stage)
        fits, compact, available, output = advice
        if not fits:
            raise ValueError("The target model cannot fit Pal's fixed prompt and tools; Compact cannot help.")
        return NativeSwitchAssessment(compact, available, output, history_prepared, fixed_prepared)

    def switch_advice(self, source_model: str | None, target_model: str, handoff: bool,
                      incompatible: bool, budget_compact: bool, target_budget: int, fixed_tokens: int,
                      reserved_output: int) -> tuple[bool, int, int]:
        return compile_switch_advice(self._binding_module, source_model, target_model, handoff,
                                     incompatible, budget_compact, target_budget, fixed_tokens, reserved_output)

    def selection_commit(self, source: str | None, target: str, level: str,
                         digest: str, generation: int) -> NativeSelectionCommit:
        return NativeSelectionCommit(self._binding_module, source, target, level, digest, generation)

    def _cold_access_value(self, assembly: str, spec: LLMEndpointSpec) -> ColdAccessValue:
        profile = spec.capabilities_blob.get("access_profile") or ""
        if not isinstance(profile, str):
            raise LLMTransportError("invalid cold endpoint access profile")
        return (str(self._image(assembly)), spec.endpoint_id, spec.model_id, spec.base_url,
                spec.wire_shape, spec.auth_kind, spec.transport, spec.credential_ref, profile)

    def capture_catalogue_settings(self, value: CatalogueSettingsQuery) -> CatalogueSettingsReceipt:
        if not self.owns_catalogue_settings:
            raise LLMTransportError("native catalogue settings capture unavailable")
        return self._require().capture_catalogue_settings(value)

    def read_catalogue_output(self, value: CatalogueOutputQuery) -> CatalogueOutputReceipt:
        if not self.owns_catalogue_output:
            raise LLMTransportError("native catalogue output owner unavailable")
        return self._require().read_catalogue_output(value)

    def read_catalogue_effort(self, value: CatalogueEffortRead) -> CatalogueEffortReadReceipt:
        if not self.owns_catalogue_effort_read:
            raise LLMTransportError("native catalogue effort read unavailable")
        return self._require().read_catalogue_effort(value)

    def write_catalogue_effort(self, value: CatalogueEffortCommit) -> CatalogueEffortReceipt:
        if not self.owns_catalogue_effort:
            raise LLMTransportError("native catalogue effort owner unavailable")
        return self._require().write_catalogue_effort(value)

    def select_catalogue_route(self, generation: int, preferred: str | None, *, requires_vision: bool) -> str | None:
        code, endpoint = self._require().select_catalogue_route((generation, preferred, requires_vision))
        if code in (NativeCatalogCode.STALE, NativeCatalogCode.BUSY):
            raise NativeBudgetError(BudgetCode.STALE_CATALOG, "native endpoint catalogue generation changed")
        if code != NativeCatalogCode.OK:
            raise NativeBudgetError(BudgetCode.INVALID, f"native catalogue route {NativeCatalogCode(code).name.lower()}")
        if endpoint is not None and (type(endpoint) is not str or not endpoint):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue route receipt")
        return endpoint

    def read_catalogue_view(self, generation: int) -> NativeCatalogueView:
        if not self.owns_catalogue_view:
            raise LLMTransportError("native committed catalogue view unavailable")
        code, observed, selected, effective, entries = self._require().read_catalogue_view(generation)
        status = NativeCatalogCode(code)
        if status in (NativeCatalogCode.STALE, NativeCatalogCode.BUSY):
            raise NativeBudgetError(BudgetCode.STALE_CATALOG, f"native catalogue view {status.name.lower()}")
        if status is not NativeCatalogCode.OK:
            raise NativeBudgetError(BudgetCode.INVALID, f"native catalogue view {status.name.lower()}")
        if any(type(entry) is not tuple or len(entry) != 4
               or any(type(item) is not str or not item for item in entry[:3])
               or type(entry[3]) is not str or not entry[3] for entry in entries):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native catalogue entry")
        identities = {entry[0] for entry in entries}
        if (observed != generation or len(identities) != len(entries)
                or any(value is not None and (type(value) is not str or not value) for value in (selected, effective))
                or effective != (selected if selected in identities else None)):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native committed catalogue view")
        presentations = tuple(decode_catalogue_presentation(entry) for entry in entries)
        return NativeCatalogueView(observed, selected, effective,
                                   tuple((entry[0], entry[1], entry[2]) for entry in entries), presentations)

    def read_catalogue_cache_snapshot(self, generation: int) -> dict[str, Any]:
        if not self.owns_catalogue_cache_snapshot:
            raise LLMTransportError("native committed cache snapshot unavailable")
        code, observed, payload = self._require().read_catalogue_cache_snapshot(generation)
        status = NativeCatalogCode(code)
        if status in (NativeCatalogCode.STALE, NativeCatalogCode.BUSY):
            raise NativeBudgetError(BudgetCode.STALE_CATALOG, f"native cache snapshot {status.name.lower()}")
        if status is not NativeCatalogCode.OK:
            raise NativeBudgetError(BudgetCode.INVALID, f"native cache snapshot {status.name.lower()}")
        if observed != generation:
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native committed cache receipt")
        return decode_catalogue_cache_snapshot(payload, generation)

    def read_catalogue_reminder(self, generation: int, *, now: float) -> dict[str, Any]:
        from pal.llm.cache_reminder import decode_native_reminder
        if not self.owns_catalogue_reminder:
            raise LLMTransportError("native committed cache reminder unavailable")
        code, observed, reason, value = self._require().read_catalogue_reminder((generation, now))
        status = NativeCatalogCode(code)
        if status in (NativeCatalogCode.STALE, NativeCatalogCode.BUSY):
            raise NativeBudgetError(BudgetCode.STALE_CATALOG, f"native cache reminder {status.name.lower()}")
        if status is not NativeCatalogCode.OK or observed != generation:
            raise NativeBudgetError(BudgetCode.INVALID, f"native cache reminder {status.name.lower()}")
        if reason == 1:
            return {"eligible": False, "estimated": True, "reason": "no_active_endpoint"}
        if reason == 2:
            return {"eligible": False, "estimated": True, "reason": "cache_disabled"}
        if reason != 0:
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native cache reminder receipt")
        return decode_native_reminder(value)

    def read_catalogue_metadata(self, generation: int, preferred: str | None) -> tuple[str | None, dict[str, Any] | None]:
        if not self.owns_catalogue_metadata:
            raise LLMTransportError("native committed model metadata unavailable")
        code, observed, selected, payload = self._require().read_catalogue_metadata((generation, preferred, False))
        status = NativeCatalogCode(code)
        if status in (NativeCatalogCode.STALE, NativeCatalogCode.BUSY):
            raise NativeBudgetError(BudgetCode.STALE_CATALOG, f"native model metadata {status.name.lower()}")
        if status is not NativeCatalogCode.OK:
            raise NativeBudgetError(BudgetCode.INVALID, f"native model metadata {status.name.lower()}")
        if observed != generation or (selected is not None and (type(selected) is not str or not selected)):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native model metadata generation")
        if payload is None:
            return selected, None
        try:
            facts = json.loads(payload)
        except (TypeError, ValueError) as error:
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native model metadata receipt") from error
        if (not isinstance(facts, dict)
                or facts.get("endpoint_id") != (preferred or selected)
                or any(type(facts.get(name)) is not str or not facts[name] for name in ("endpoint_id", "model_id", "wire_shape", "route_origin"))
                or any(type(facts.get(name)) is not bool for name in (*PUBLIC_INSTRUCTION_FACTS, "supports_effort_updates"))
                or not isinstance(facts.get("replay_compatible_bindings"), list)
                or any(not isinstance(row, list) or len(row) != 3 or any(type(item) is not str for item in row)
                       for row in facts["replay_compatible_bindings"])):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native model metadata receipt")
        if "effort_append_from" in facts:
            relation = facts["effort_append_from"]
            if (not isinstance(relation, dict) or any(not isinstance(levels, list) or any(type(level) is not str for level in levels)
                    for levels in relation.values())):
                raise NativeBudgetError(BudgetCode.INVALID, "invalid native model metadata effort receipt")
            facts["effort_append_from"] = {key: tuple(levels) for key, levels in relation.items()}
        for field in ("context_window", "max_output_tokens", "max_output_tokens_upper_limit"):
            if field not in facts:
                raise NativeBudgetError(BudgetCode.INVALID, "missing native model presentation limit")
            raw = facts[field]
            if raw is not None:
                if type(raw) is not str or not raw or raw[0] not in "123456789" or not raw.isascii() or not raw.isdecimal():
                    raise NativeBudgetError(BudgetCode.INVALID, "invalid native model presentation limit")
                try:
                    facts[field] = int(raw)
                except ValueError as error:
                    raise NativeBudgetError(BudgetCode.INVALID, "invalid native model presentation limit") from error
        if (any(type(facts.get(field)) is not bool for field in (
                "supports_streaming", "supports_tools", "supports_vision", "direct_projection"))
                or any(not isinstance(facts.get(field), list) or any(type(item) is not str for item in facts[field])
                       for field in ("input_modalities", "output_modalities", "thinking_levels"))
                or "default_thinking_level" not in facts
                or (facts["default_thinking_level"] is not None and type(facts["default_thinking_level"]) is not str)):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native model presentation facts")
        try:
            capabilities = json.loads(facts.pop("capabilities_wire"))
        except (KeyError, TypeError, ValueError) as error:
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native model presentation capabilities") from error
        if not isinstance(capabilities, dict):
            raise NativeBudgetError(BudgetCode.INVALID, "invalid native model presentation capabilities")
        if facts.pop("direct_projection"):
            capabilities["_pal_native_direct_projection"] = True
        facts["capabilities"] = capabilities
        return selected, facts

    def catalogue_facts_input(self, spec: LLMEndpointSpec, policy: NativeBindingPolicy, *,
                                digest: str, origin: str, bindings: ReplayBindings, aliases: tuple[str, ...],
                                direct: bool) -> SelectedCatalogueRow:
        if not spec._validated or policy.cold is None:
            raise LLMTransportError("native catalogue requires a sealed endpoint and cold policy")
        from pal.shared.json_values import thaw_json
        payload = spec.to_payload()
        capabilities = payload["capabilities_blob"]
        route, cold = policy.route, policy.cold
        command: _SelectedCatalogueCommand = (
            payload, spec.provider.lower(),
            json.dumps(capabilities, separators=(",", ":")),
            json.dumps(thaw_json(capabilities.get("prompt_cache") or {}), ensure_ascii=False, allow_nan=False, separators=(",", ":")),
            direct, (digest, origin, bindings, aliases),
            (tuple(policy.effort_append_from.items()), policy.effort_allowed_levels,
             (str(route.counter) if route.counter is not None else "", route.compact, route.physical_window,
              route.max_input or 0, route.standard_input or 0), policy.mode,
             cold.history.wire(), cold.instructions, cold.reasoning_context, cold.recovery),
        )
        return ("native-cold.v1", command)

    def inspect_catalogue_row(self, value: CatalogueCandidateRow) -> CatalogEndpointFacts:
        """Detached diagnostic receipt; never used for catalogue publication."""
        if len(value) != 2:
            return cast(CatalogEndpointFacts, value)
        _, command = value
        code, result = self._catalogue_facts(command)
        identity = command[5]
        if code != 0 or result is None or result[:3] != (command[0]["endpoint_id"], identity[0], identity[1]):
            raise LLMTransportError("native catalogue facts refused")
        return result

    def compile_catalogue_facts(self, spec: LLMEndpointSpec, policy: NativeBindingPolicy, *,
                                digest: str, origin: str, bindings: ReplayBindings, aliases: tuple[str, ...],
                                direct: bool) -> CatalogEndpointFacts:
        return self.inspect_catalogue_row(self.catalogue_facts_input(spec, policy, digest=digest, origin=origin,
                                                                   bindings=bindings, aliases=aliases, direct=direct))

    def configure_catalog(self, expected_generation: int, entries: tuple[CatalogueCandidateRow, ...]) -> NativeCatalogReceipt:
        if not self.owns_endpoint_configuration:
            raise LLMTransportError("native endpoint configuration service unavailable")
        return NativeCatalogReceipt.from_value(self._require().configure_catalog((expected_generation, entries)))

    def prepare_selection(self, assembly: str, spec: LLMEndpointSpec, observed: str | None,
                          level: str, digest: str, generation: int) -> NativeSelectionTransaction:
        if not self.owns_selection_transaction:
            raise LLMTransportError("native model selection transaction unavailable")
        return NativeSelectionTransaction.from_value(self._require().prepare_selection(
            (self._cold_access_value(assembly, spec), observed, level, digest, generation)))

    def commit_selection(self, assembly: str, spec: LLMEndpointSpec, observed: str | None,
                         level: str, digest: str, generation: int) -> NativeSelectionTransaction:
        binding = self._require()
        if not self.owns_terminal_selection:
            raise LLMTransportError("native terminal model selection unavailable")
        return NativeSelectionTransaction.from_value(binding.commit_selection(
            ((self._cold_access_value(assembly, spec), observed, level, digest, generation), utc_now())))

    def finish_selection(self, ticket: int, digest: str, generation: int, *, abort: bool = False) -> NativeSelectionTransaction:
        if not self.owns_selection_transaction:
            raise LLMTransportError("native model selection transaction unavailable")
        return NativeSelectionTransaction.from_value(self._require().finish_selection(
            (ticket, digest, utc_now(), generation, abort)))

    def user_selected(self, assembly: str, spec: LLMEndpointSpec) -> str:
        """Explicit user selection through the model image, without generation admission."""
        if not self.supports_user_selection:
            raise LLMTransportError("native model user-selection contract unavailable")
        value = _tagged(self._require().user_selected(self._cold_access_value(assembly, spec)))
        if type(value) is not int or value not in (0, 1, 2):
            raise LLMTransportError("invalid native access selection receipt")
        return ("not_applicable", "no_change", "rearmed")[value]

    def activate_endpoint(self, endpoint: str) -> None:
        if not self.supports_transport_retirement:
            raise LLMTransportError("native transport retirement unavailable")
        _tagged(self._require().activate_endpoint(endpoint))

    def retire_cache_turn(self, turn: str) -> int:
        if not self.supports_anthropic_scope_retirement or not turn:
            raise LLMTransportError("native cache turn retirement unavailable")
        count = _tagged(self._require().retire_cache_turn(turn))
        if type(count) is not int or not 0 <= count < 2**64:
            raise LLMTransportError("invalid native cache retirement receipt")
        return count

    def count(self, endpoint: str, request: LLMRequestIR, *, timeout_ms: int) -> int:
        return int(_tagged(self._require().count(self._request(endpoint, request, timeout_ms))))

    def compact(self, endpoint: str, request: LLMRequestIR, *, target: int, timeout_ms: int) -> NativeCompactionProposal:
        return self._compact_proposal(_tagged(self._require().compact((self._request(endpoint, request, timeout_ms), target))))

    def shutdown(self) -> bool:
        code, system, joined = self._require().shutdown()
        if code != RegistryCode.OK:
            raise NativeModelMountError(RegistryCode(code), system)
        self.clear_endpoint_plans()
        return joined

    def close(self) -> None:
        if self._binding is None:
            return
        if not self.shutdown():
            raise NativeModelMountError(RegistryCode.BOUND_WITH_WORK)
        self.clear_endpoint_plans()
        self._binding = None
