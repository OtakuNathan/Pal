from __future__ import annotations

from pal.shared.tool_protocol import ToolCallIR

import asyncio
from collections.abc import Generator, Sequence
from dataclasses import dataclass, field
from typing import Any, Protocol, cast
from uuid import uuid4

from pal.core.channel_preview import ChannelPreview, PortableChannelPreview, PreviewText
from pal.llm.contracts import LLMGenerationResult
from pal.llm.ir import NativeIndexedTerminalReceipt
from pal.shared import EffectKind, PromptAssemblyContext, RuntimeStatus, ToolExecutionResult, TurnDeliveryBinding
from pal.foundation import EventEnvelope
from pal.memory import L1TranscriptMessage
from pal.shared.agent_io import ChannelMessage, ChannelStreamUpdate


@dataclass(frozen=True)
class ToolObservation:
    tool_name: str
    ok: bool
    summary: str
    structured: dict[str, Any] | None = None
    call_id: str = ""

    def to_prompt_block(self) -> str:
        status = RuntimeStatus.OK if self.ok else RuntimeStatus.ERROR
        lines = [f"tool={self.tool_name}", f"status={status}", f"summary={self.summary}"]
        if self.structured:
            lines.append(f"structured={self.structured}")
        return "\n".join(lines)


@dataclass(frozen=True)
class L1CommitPayload:
    turn_id: str
    transcript: list[L1TranscriptMessage] = field(default_factory=list)
    tool_observations: list[ToolObservation] = field(default_factory=list)


@dataclass(frozen=True)
class TurnOutcome:
    turn_id: str
    final_reply: str
    commit_payload: L1CommitPayload
    reply_texts: tuple[str, ...] = ()


@dataclass(frozen=True)
class EffectRequest:
    kind: str
    effect_id: str = field(default_factory=lambda: str(uuid4()))


@dataclass(frozen=True, slots=True)
class NativeToolPosition:
    """Exact scheduler-owned position of one published batch member."""

    index: int
    count: int
    sequence: int

    def __post_init__(self) -> None:
        if (any(type(value) is not int or not 0 <= value < (1 << 64)
                for value in (self.index, self.count, self.sequence))
                or not self.index < self.count or not self.index <= self.sequence < (1 << 64) - 1):
            raise ValueError("invalid native invocation position")


@dataclass(frozen=True)
class EffectResult:
    status: str
    payload: Any = None
    text: str = ""
    finalization_required: bool = False


@dataclass(frozen=True)
class LLMPreflightEffect(EffectRequest):
    assembly_context: PromptAssemblyContext = field(default_factory=PromptAssemblyContext)
    model_hint: str | None = None
    max_output_tokens: int = 1024
    tools_override: list[dict[str, Any]] | None = None
    kind: str = EffectKind.LLM_PREFLIGHT


@dataclass(frozen=True)
class LLMRequestEffect(EffectRequest):
    assembly_context: PromptAssemblyContext = field(default_factory=PromptAssemblyContext)
    model_hint: str | None = None
    max_output_tokens: int = 1024
    tools_override: list[dict[str, Any]] | None = None
    kind: str = EffectKind.LLM_REQUEST


@dataclass(frozen=True)
class ToolCallEffect(EffectRequest):
    tool_call: ToolCallIR | None = None
    kind: str = EffectKind.TOOL_CALL


@dataclass(frozen=True)
class MemoryCompactEffect(EffectRequest):
    assembly_context: PromptAssemblyContext = field(default_factory=PromptAssemblyContext)
    target_input_budget: int = 0
    reserved_output_tokens: int = 0
    kind: str = EffectKind.MEMORY_COMPACT


@dataclass(frozen=True)
class MailboxReplyEffect(EffectRequest):
    text: str = ""
    message: ChannelMessage | None = None
    terminal: bool = True
    # Text already represented by the current LLM stream. Buffered channels
    # may suppress this copy while still delivering explicit tool echoes,
    # which are also non-terminal but are not stream companions.
    stream_companion: bool = False
    kind: str = EffectKind.MAILBOX_REPLY


@dataclass(frozen=True)
class MailboxReplyStreamUpdateEffect(EffectRequest):
    update: ChannelStreamUpdate = field(default_factory=ChannelStreamUpdate)
    kind: str = EffectKind.MAILBOX_REPLY_STREAM


TurnProgram = Generator[EffectRequest, EffectResult, TurnOutcome]


class _PendingTextOwner(Protocol):
    pending_tool_text_source: str | NativeIndexedTerminalReceipt


class PendingToolText:
    """Preserve string inspection and construction while the accepted answer is pinned."""

    def __get__(self, owner: _PendingTextOwner | None, cls: type | None = None) -> str:
        if owner is None:
            return ""
        source = owner.pending_tool_text_source
        return source if isinstance(source, str) else source.text

    def __set__(self, owner: _PendingTextOwner, text: str) -> None:
        owner.pending_tool_text_source = text


@dataclass(kw_only=True)
class TurnEffectState:
    """Python business-effect state shared by scheduled and externally driven turns."""

    opening_event: EventEnvelope | None = None
    delivery_binding: TurnDeliveryBinding | None = None
    control_scope_key: str = ""
    waiting_effect_id: str | None = None
    finalization_only: bool = False
    finalization_attempted: bool = False
    finalization_reason: str = ""
    interrupted: bool = False
    stop_after_tool_batch: bool = False
    accepted_tool_batch_open: bool = False
    recovery_generation_task: asyncio.Task[LLMGenerationResult] | None = None
    interrupt_reason: str = ""
    tool_batch_count: int = 0
    llm_round_index: int = 0
    last_response_mode: str = "chat"
    preferred_llm_endpoint_id: str | None = None
    preferred_llm_model_id: str | None = None
    turn_settings_snapshot: dict[str, Any] = field(default_factory=dict)
    tool_observations: list[ToolObservation] = field(default_factory=list)
    pending_tool_call_batch: Sequence[ToolCallIR] = field(default_factory=list)
    pending_tool_results: list[ToolExecutionResult] = field(default_factory=list)
    pending_tool_text_source: str | NativeIndexedTerminalReceipt = field(default="", init=False, repr=False, compare=False)
    pending_assistant_tool_text: str = cast(str, PendingToolText())
    emitted_reply_texts: list[str] = field(default_factory=list)
    pending_compact_memory_candidate_batches: list[dict[str, Any]] = field(default_factory=list)
    budget_failure_feedback_text: str = ""
    prompt_budget_snapshot: dict[str, Any] = field(default_factory=dict)
    echoed_keys: set[str] = field(default_factory=set)
    channel_stream_active: bool = False
    channel_stream_terminal_text: str = ""
    channel_stream_terminal_finish_reason: str = ""
    channel_preview: ChannelPreview = field(default_factory=PortableChannelPreview, init=False, repr=False, compare=False)
    channel_preview_text: str = cast(str, PreviewText())


@dataclass
class TurnContinuation(TurnEffectState):
    turn_id: str
    program: TurnProgram
    correlation_id: str
    started: bool = False


@dataclass
class ExternalTurnContext(TurnEffectState):
    """Effect state for an external scheduler; no Python program or task owner."""

    turn_id: str
    correlation_id: str


def _as_llm_outcome(payload: Any) -> LLMGenerationResult | None:
    return payload if isinstance(payload, LLMGenerationResult) else None


def _as_tool_result(payload: Any) -> ToolExecutionResult | None:
    return payload if isinstance(payload, ToolExecutionResult) else None


def _append_tool_observation(observations: list[ToolObservation], payload: Any) -> None:
    tool_result = _as_tool_result(payload)
    if tool_result is None:
        return
    observations.append(
        ToolObservation(
            tool_name=tool_result.name,
            ok=tool_result.ok,
            summary=tool_result.text or ("tool succeeded" if tool_result.ok else "tool failed"),
            structured=tool_result.structured,
            call_id=tool_result.call_id or "",
        )
    )
