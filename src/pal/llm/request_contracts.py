"""Generation plans and transport admission receipts, independent of runtime owners."""
from __future__ import annotations

from dataclasses import dataclass, field, replace
from typing import TYPE_CHECKING, Any, Mapping, Protocol, runtime_checkable
from weakref import ReferenceType

from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.ir import LLMRequestIR, NativeControlHistory, NativeHistoryProjection, NativeProjectedMessages, PromptRegionIR
from pal.llm.projection_contracts import EndpointBinding

if TYPE_CHECKING:
    from pal.llm.native_model_service import NativeReplayGuard


# Legacy interprocess semantic RPC vocabulary. Native in-process generation
# does not use this owner-field list for admission or serialization.
NATIVE_LOCAL_REQUEST_FIELDS = frozenset({
    "_pal_replay_compatible_bindings", "artifact_scope_key", "artifact_turn_id",
    "cache_policy_selection", "cache_policy_snapshot", "context_candidates",
    "continuity_id", "developer_sections", "failure_context", "fragment_sections",
    "history_states", "history_visibility", "llm_capabilities", "llm_round_index",
    "prompt_cache_scope_id", "prompt_ir", "prompt_log_enabled", "reminder_sections",
    "runtime_reminder_text", "system_sections", "task_id", "think_levels",
    "turn_id", "user_context_blocks", "timeout_seconds", "stream_wall_timeout_seconds",
    "preferred_endpoint_id", "preferred_model_id", "purpose", "compaction_policy", "compact_includes_right_tail",
    "compaction_strategy", "compaction_op_id", "retained_result_call_ids", "typed_l1_projection",
    "compaction_attempt", "compaction_clock_kind", "compaction_clock_value", "response_mode_hint",
    "model_hooks_already_applied", "single_compaction_attempt", "preferred_endpoint_source",
    "endpoint_fallback_policy", "projection_scope_id", "transient_history",
    "max_output_recovery_enabled", "max_output_recovery_stage", "max_output_recovery_attempt",
    "retry_cause", "keepalive_compact_epoch",
})

@dataclass(frozen=True, slots=True)
class NativeSwitchPrompt:
    """Read-only control request, never a provider submission contract."""
    fixed: LLMRequestIR
    history: NativeControlHistory

    def compatibility_request(self) -> LLMRequestIR:
        return replace(self.fixed, messages=(*self.fixed.messages, *self.history.read_left()))

    def budget_request(self) -> LLMRequestIR:
        # Fixed control prompt is authored locally, not part of the L pin.
        # Its regions matter only to the budget recipe, not to any send.
        preamble = tuple(replace(m, prompt_region=PromptRegionIR.STABLE_SYSTEM) for m in self.fixed.messages)
        messages = NativeProjectedMessages(preamble, self.history.batches, (), self.history.read_left, self.history.series)
        return replace(self.fixed, messages=messages,
            native_history_projection=NativeHistoryProjection(len(preamble), self.history.batches, messages))


@runtime_checkable
class NativeSwitchAdviceSupport(Protocol):
    def supports_native_switch_advice(self, endpoint_id: str) -> bool: ...


@dataclass(frozen=True)
class RequestSubmission:
    """Observed response admission, independent of output or cache success."""

    request_id: str
    endpoint_id: str
    model_id: str
    message_ids: tuple[str, ...]


@dataclass(frozen=True)
class LLMProgressEvent:
    payload: dict[str, Any]


@dataclass(frozen=True, slots=True)
class NativeUsagePrefix:
    """Measured semantic facts for one exact effective request and endpoint scope."""
    source: ReferenceType[LLMRequestIR] = field(repr=False)
    binding: tuple[str, str]
    handle: object = field(repr=False)


@dataclass(frozen=True, slots=True)
class NativeGenerationInput:
    """Decoded input shared by model operations on this exact effective request."""
    source: ReferenceType[LLMRequestIR] = field(repr=False)
    endpoint: str
    handle: object = field(repr=False)


@dataclass(frozen=True, slots=True)
class NativeBudgetAdvice:
    compact_required: bool
    generation_target: int
    reserved_output: int


@dataclass(frozen=True)
class PreparedLLMRequest:
    endpoint: LLMEndpointSpec
    request: LLMRequestIR
    estimated_input_tokens: int
    target_input_budget: int
    budget_details: Mapping[str, Any] | None = None
    usage_prefix: NativeUsagePrefix | None = field(default=None, repr=False, compare=False)
    generation_input: NativeGenerationInput | None = field(default=None, repr=False, compare=False)

    switch_history_incompatible: bool = field(default=False, kw_only=True)
    native_replay_guard: NativeReplayGuard | None = field(default=None, repr=False, compare=False, kw_only=True)
    native_budget_advice: NativeBudgetAdvice | None = field(default=None, repr=False, compare=False, kw_only=True)

    @property
    def compact_required(self) -> bool:
        if self.native_budget_advice is not None:
            return self.native_budget_advice.compact_required
        return (
            self.target_input_budget > 0
            and self.estimated_input_tokens > self.target_input_budget
        )


@dataclass(frozen=True)
class LLMPreparedPlan:
    """One immutable prepared-generation plan (F1, review af51d74).

    Derived BEFORE any projection encodes anything: the resolved endpoint
    (the request's explicit preference or active endpoint), the compiled
    EFFECTIVE request (model hooks, effective thinking, output caps, cache
    policy selection), the validated capability profile, and the strong
    projection binding.  A live projection encodes ``effective_request``
    and only THIS plan's endpoint may apply it; anything else must report
    the projection unapplied (F2 receipt).
    """

    endpoint: LLMEndpointSpec
    prepared: PreparedLLMRequest
    binding: EndpointBinding
    capabilities: Mapping[str, Any]

    @property
    def effective_request(self) -> LLMRequestIR:
        return self.prepared.request

    @property
    def endpoint_id(self) -> str:
        return str(self.endpoint.endpoint_id)

    @property
    def model_id(self) -> str:
        return str(self.endpoint.model_id)

    @property
    def wire_shape(self) -> str:
        return str(self.endpoint.wire_shape)

    @property
    def compact_required(self) -> bool:
        return self.prepared.compact_required
