from __future__ import annotations

from pal.shared.tool_protocol import ToolCallIR as _ToolCallIR

from dataclasses import dataclass, field
from typing import Any, AsyncGenerator, AsyncIterator, Callable, Protocol, Mapping, runtime_checkable

from pal.llm.ir import ReplayEnvelope
from pal.llm.ir import LLMRequestIR, LLMResponseIR, LLMResponseUpdate, NativePresentationUpdate, LLMMessageIR, LLMUsageIR, MessageRole, ReasoningPartIR, TextPartIR
from pal.llm.conversions import request_ir_from_prompt
from pal.llm.projection_contracts import ProjectionSendReceipt
from pal.llm.projection_contracts import EndpointBinding, ProjectionSessionPort
from pal.llm.request_contracts import LLMPreparedPlan, RequestSubmission
from pal.llm.shapes.base import EncodedRequest
from pal.shared.ports import PortKey
from pal.shared.enums import LLMFinishReason


@dataclass(frozen=True)
class ThinkingChoice:
    choice_id: str
    label: str
    aliases: tuple[str, ...] = ()

    def __post_init__(self) -> None:
        choice_id = _normalize_thinking_name(self.choice_id)
        if not choice_id:
            raise ValueError("thinking choice_id must be non-empty")
        label = str(self.label or "").strip()
        if not label:
            raise ValueError("thinking choice label must be non-empty")
        aliases = tuple(
            alias
            for alias in (_normalize_thinking_name(item) for item in self.aliases)
            if alias and alias != choice_id
        )
        object.__setattr__(self, "choice_id", choice_id)
        object.__setattr__(self, "label", label)
        object.__setattr__(self, "aliases", tuple(dict.fromkeys(aliases)))


@dataclass(frozen=True)
class ThinkingContract:
    choices: tuple[ThinkingChoice, ...]
    default_choice_id: str

    def __post_init__(self) -> None:
        choices = tuple(self.choices)
        if not choices:
            raise ValueError("thinking contract must declare at least one choice")
        lookup: dict[str, str] = {}
        choice_ids: set[str] = set()
        for choice in choices:
            if choice.choice_id in choice_ids:
                raise ValueError(f"thinking choice_id is duplicated: {choice.choice_id}")
            choice_ids.add(choice.choice_id)
            for name in (choice.choice_id, *choice.aliases):
                previous = lookup.get(name)
                if previous is not None and previous != choice.choice_id:
                    raise ValueError(f"thinking choice name is ambiguous: {name}")
                lookup[name] = choice.choice_id
        default_choice_id = _normalize_thinking_name(self.default_choice_id)
        canonical_default = lookup.get(default_choice_id)
        if canonical_default is None or canonical_default != default_choice_id:
            raise ValueError("thinking default_choice_id must name a declared canonical choice")
        object.__setattr__(self, "choices", choices)
        object.__setattr__(self, "default_choice_id", default_choice_id)

    def resolve(self, value: object) -> str | None:
        normalized = _normalize_thinking_name(value)
        if not normalized:
            return None
        for choice in self.choices:
            if normalized == choice.choice_id or normalized in choice.aliases:
                return choice.choice_id
        return None

    def choice(self, choice_id: object) -> ThinkingChoice | None:
        resolved = self.resolve(choice_id)
        if resolved is None:
            return None
        return next((choice for choice in self.choices if choice.choice_id == resolved), None)


def _normalize_thinking_name(value: object) -> str:
    return str(value or "").strip().lower()


@dataclass(frozen=True)
class LLMGenerationResult:
    response: LLMResponseIR
    response_mode: str | None = None
    target_input_budget: int = 0
    reserved_output_tokens: int = 0
    preferred_endpoint_id: str | None = None
    preferred_model_id: str | None = None
    # F2 (review af51d74): proof of what the transport did with the owner's
    # projection — None when no projection was offered for this generation.
    projection_receipt: ProjectionSendReceipt | None = None

    @property
    def text(self) -> str:
        return self.response.text

    @property
    def reasoning_text(self) -> str:
        return self.response.reasoning_text

    @property
    def tool_calls(self) -> tuple[_ToolCallIR, ...]:
        return self.response.tool_calls

    @property
    def finish_reason(self) -> LLMFinishReason:
        return self.response.finish_reason

    @property
    def input_tokens(self) -> int:
        return self.response.usage.input_tokens

    @property
    def uncached_input_tokens(self) -> int:
        return self.response.usage.uncached_input_tokens

    @property
    def cached_input_tokens(self) -> int:
        return self.response.usage.cached_input_tokens

    @property
    def cache_write_input_tokens(self) -> int:
        return self.response.usage.cache_write_input_tokens

    @property
    def output_tokens(self) -> int:
        return self.response.usage.output_tokens

    @property
    def reasoning_tokens(self) -> int:
        return self.response.usage.reasoning_tokens

    @property
    def reasoning_tokens_reported(self) -> bool:
        return self.response.usage.reasoning_tokens_reported

    @property
    def cost(self) -> float:
        return self.response.usage.cost

    @property
    def usage_reported(self) -> bool:
        return self.response.usage.reported

    @property
    def provider_response_count(self) -> int:
        return self.response.provider_response_count


@dataclass(frozen=True)
class LLMPreflightRequest:
    request: LLMRequestIR


@dataclass(frozen=True)
class LLMPreflightAdvice:
    status: str
    active_model: str | None = None
    fallback_chain: list[str] = field(default_factory=list)
    target_input_budget: int = 0
    reserved_output_tokens: int = 0
    breakdown: dict[str, int | bool | str | None] = field(default_factory=dict)


class LLMProjectionPort(Protocol):
    def prepare_generation_plan(self, request: LLMRequestIR) -> LLMPreparedPlan | None: ...

    def endpoint_projection_session(
        self, scope_id: str, *, plan: LLMPreparedPlan | None = None, rebind: bool = True,
    ) -> ProjectionSessionPort | None:
        """With rebind=False, inspect only an already hosted lineage."""
        ...

    def retire_projection_sessions(self) -> None: ...


@dataclass(frozen=True)
class LLMTurnSettings:
    thinking_levels: Mapping[str, str] = field(default_factory=dict)
    cache_policy: Mapping[str, Any] = field(default_factory=dict)

    def __post_init__(self) -> None:
        from pal.shared.json_values import freeze_json_mapping
        object.__setattr__(self, "thinking_levels", freeze_json_mapping(self.thinking_levels))
        object.__setattr__(self, "cache_policy", freeze_json_mapping(self.cache_policy))

    def to_payload(self) -> dict[str, Any]:
        from pal.shared.json_values import thaw_json
        return {"think_levels": dict(self.thinking_levels), "cache_policy_snapshot": thaw_json(self.cache_policy)}


class NativeCompactionService(Protocol):
    async def native_source_over_standard_limit(self, request: LLMRequestIR) -> bool: ...

    async def acompact_native(self, request: LLMRequestIR, *, timeout_seconds: float = 180.0,
                              next_request: LLMRequestIR | None = None) -> tuple[ReplayEnvelope, int, dict[str, Any]]: ...


class LLMService(Protocol):
    def snapshot_turn_settings(self) -> LLMTurnSettings: ...

    def resolve_output_budget(self, *, preferred_endpoint_id: str | None = None,
        preferred_endpoint_source: str | None = None, requested: int | None = None) -> int: ...

    def plan_compaction(self, endpoint_id: str | None = None, *, force_semantic: bool = False) -> LLMCompactionPlan: ...

    def release_context(self, context_id: str) -> None: ...

    def end_prompt_cache_turn(self, turn_id: str) -> None: ...

    def prompt_cache_keepalive_snapshot(self) -> dict[str, Any]: ...

    async def keepalive_once(self, epoch: str) -> bool: ...

    def clear_keepalive(self) -> None: ...

    def claim_keepalive_compact(self, epoch: str) -> bool: ...

    def keepalive_compact_valid(self, epoch: str) -> bool: ...

    def prompt_cache_reminder_snapshot(self) -> dict[str, Any]: ...

    def prompt_cache_warm_deadline_snapshot(self) -> dict[str, Any]: ...

    def prompt_cache_eligible_anchor_request(
        self, *, logical_scope_id: str = "pal:resident", endpoint_id: str = "",
    ) -> dict[str, Any]: ...

    def prompt_cache_confirmed_anchor_request(
        self, *, logical_scope_id: str = "pal:resident", endpoint_id: str = "",
    ) -> dict[str, Any]: ...


    def resolve_max_output_tokens(
        self, *, preferred_endpoint_id: str | None = None,
        preferred_endpoint_source: str | None = None,
    ) -> int | None: ...


    def metadata(self, *, preferred_endpoint_id: str | None = None, preferred_endpoint_source: str | None = None) -> LLMMetadata: ...

    @property
    def projection_port(self) -> LLMProjectionPort | None: ...

    async def preflight(self, request: LLMPreflightRequest) -> LLMPreflightAdvice:
        ...


    def generate(
        self, request: LLMRequestIR, *,
        projection: EncodedRequest | None = None,
        projection_binding: EndpointBinding | None = None,
        projection_attempt_id: str = "",
        generation_plan: LLMPreparedPlan | None = None,
        on_submitted: Callable[[RequestSubmission], None] | None = None,
        on_event: Callable[[dict[str, Any]], None] | None = None,
    ) -> AsyncGenerator[LLMResponseUpdate, None]:
        ...


@runtime_checkable
class ResidentPresentationPort(Protocol):
    """Optional private stream surface for a resident that publishes only joined terminal IR."""

    def generate_presentation(
        self, request: LLMRequestIR, *,
        projection: EncodedRequest | None = None,
        projection_binding: EndpointBinding | None = None,
        projection_attempt_id: str = "",
        generation_plan: LLMPreparedPlan | None = None,
        on_submitted: Callable[[RequestSubmission], None] | None = None,
        on_event: Callable[[dict[str, Any]], None] | None = None,
    ) -> AsyncGenerator[LLMResponseUpdate | NativePresentationUpdate, None]: ...


LLM_RUNTIME = PortKey[LLMService]("llm:llm", LLMService)


def generation_result_from_values(
    text: str = "",
    *,
    reasoning_text: str = "",
    tool_calls: list[_ToolCallIR] | tuple[_ToolCallIR, ...] = (),
    finish_reason: LLMFinishReason | str = LLMFinishReason.STOP,
    input_tokens: int = 0,
    uncached_input_tokens: int = 0,
    cached_input_tokens: int = 0,
    cache_write_input_tokens: int = 0,
    output_tokens: int = 0,
    reasoning_tokens: int = 0,
    reasoning_tokens_reported: bool | None = None,
    cost: float = 0.0,
    usage_reported: bool = False,
    provider_response_count: int = 1,
    response_mode: str | None = None,
    target_input_budget: int = 0,
    reserved_output_tokens: int = 0,
    preferred_endpoint_id: str | None = None,
    preferred_model_id: str | None = None,
) -> LLMGenerationResult:
    reason = _normalize_finish_reason(finish_reason)
    parts: list[Any] = []
    if reasoning_text:
        parts.append(ReasoningPartIR(str(reasoning_text)))
    if text:
        parts.append(TextPartIR(str(text)))
    parts.extend(tool_calls)
    return LLMGenerationResult(
        response=LLMResponseIR(
            message=LLMMessageIR(role=MessageRole.ASSISTANT, parts=tuple(parts)),
            finish_reason=reason,
            usage=LLMUsageIR(
                input_tokens=input_tokens,
                uncached_input_tokens=uncached_input_tokens,
                cached_input_tokens=cached_input_tokens,
                cache_write_input_tokens=cache_write_input_tokens,
                output_tokens=output_tokens,
                reasoning_tokens=reasoning_tokens,
                reasoning_tokens_reported=(
                    bool(reasoning_tokens) and bool(usage_reported)
                    if reasoning_tokens_reported is None
                    else bool(reasoning_tokens_reported)
                ),
                cost=cost,
                reported=usage_reported,
            ),
            provider_response_count=provider_response_count,
        ),
        response_mode=response_mode,
        target_input_budget=target_input_budget,
        reserved_output_tokens=reserved_output_tokens,
        preferred_endpoint_id=preferred_endpoint_id,
        preferred_model_id=preferred_model_id,
    )


def _normalize_finish_reason(value: LLMFinishReason | str) -> LLMFinishReason:
    if isinstance(value, LLMFinishReason):
        return value
    normalized = str(value or "").strip().lower()
    if normalized in {"length", "max_tokens", "max_output_tokens", "token_limit", "output_truncated"}:
        return LLMFinishReason.LENGTH
    if normalized in {"tool_calls", "tool_use", "function_call"}:
        return LLMFinishReason.TOOL_CALLS
    if normalized in {"error", "failed", "cancelled", "canceled"}:
        return LLMFinishReason.ERROR
    return LLMFinishReason(normalized or LLMFinishReason.STOP.value)


async def collect_generation(stream: AsyncIterator[LLMResponseUpdate]) -> LLMGenerationResult:
    """Collect the terminal semantic response without selecting a transport."""
    response = None
    completion = None
    async for update in stream:
        response = update.response
        completion = update.completion
    if response is None:
        raise RuntimeError("LLM generation ended without a semantic response")
    return completion if completion is not None else LLMGenerationResult(response=response)


@dataclass(frozen=True)
class LLMMetadata:
    endpoint_id: str | None = None
    model_id: str | None = None
    wire_shape: str | None = None
    context_window: int | None = None
    max_output_tokens: int | None = None
    max_output_tokens_upper_limit: int | None = None
    supports_streaming: bool = False
    supports_tools: bool = False
    supports_vision: bool = False
    input_modalities: list[str] = field(default_factory=list)
    output_modalities: list[str] = field(default_factory=list)
    capabilities: dict[str, Any] = field(default_factory=dict)
    thinking_levels: list[str] = field(default_factory=list)
    default_thinking_level: str | None = None

    route_origin: str | None = None
    replay_compatible_bindings: list[list[str]] | None = None
    supports_effort_updates: bool = False
    effort_append_from: dict[str, tuple[str, ...]] | None = None
    supports_suffix_instructions: bool = False
    supports_response_instructions: bool = False
    supports_request_instructions: bool = False
    supports_turn_scoped_instructions: bool = False
    supports_interaction_instructions: bool = False

    def to_payload(self) -> dict[str, Any]:
        from pal.shared.json_values import thaw_json

        # A sealed endpoint may have nested immutable JSON mappings. The
        # compatibility DTO must convert those explicitly, not deepcopy
        # arbitrary runtime objects through dataclasses.asdict.
        result = {
            "endpoint_id": self.endpoint_id,
            "model_id": self.model_id,
            "wire_shape": self.wire_shape,
            "context_window": self.context_window,
            "max_output_tokens": self.max_output_tokens,
            "max_output_tokens_upper_limit": self.max_output_tokens_upper_limit,
            "supports_streaming": self.supports_streaming,
            "supports_tools": self.supports_tools,
            "supports_vision": self.supports_vision,
            "input_modalities": list(self.input_modalities),
            "output_modalities": list(self.output_modalities),
            "capabilities": thaw_json(self.capabilities),
            "thinking_levels": list(self.thinking_levels),
            "default_thinking_level": self.default_thinking_level,
            "route_origin": self.route_origin,
            "replay_compatible_bindings": (None if self.replay_compatible_bindings is None else
                                           [list(binding) for binding in self.replay_compatible_bindings]),
            "supports_effort_updates": self.supports_effort_updates,
            **({"effort_append_from": {key: tuple(levels) for key, levels in self.effort_append_from.items()}}
               if self.effort_append_from is not None else {}),
            "supports_suffix_instructions": self.supports_suffix_instructions,
            "supports_response_instructions": self.supports_response_instructions,
            "supports_request_instructions": self.supports_request_instructions,
            "supports_turn_scoped_instructions": self.supports_turn_scoped_instructions,
            "supports_interaction_instructions": self.supports_interaction_instructions,
        }
        return result


@dataclass(frozen=True)
class LLMCompactionPlan:
    strategy: str = "semantic_checkpoint"
    response_continuation: bool = False

    @property
    def include_completed_tail(self) -> bool:
        return self.strategy == "openai_responses"

    @property
    def promote_before_capture(self) -> bool:
        return not self.include_completed_tail
