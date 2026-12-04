from __future__ import annotations

from pal.shared.tool_protocol import ToolCallIR

import asyncio
from collections.abc import Generator, Sequence
from dataclasses import dataclass, field
from typing import Any, Callable, Protocol, cast
from uuid import uuid4

from pal.core.channel_preview import ChannelPreview, PortableChannelPreview, PreviewText
from pal.llm.contracts import LLMGenerationResult
from pal.llm.ir import NativeIndexedTerminalReceipt
from pal.shared import EffectKind, LLMFinishReason, LLMPreflightStatus, PromptAssemblyContext, RuntimeStatus, ToolExecutionResult, TurnDeliveryBinding
from pal.foundation import EventEnvelope
from pal.shared.payloads import extract_text_from_payload
from pal.memory import L1MessageKind, L1TranscriptMessage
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


@dataclass(frozen=True)
class AgentLoopFrame:
    retry_note: str = ""
    observations: tuple[ToolObservation, ...] = ()
    reply_texts: tuple[str, ...] = ()


BuildAgentContext = Callable[[AgentLoopFrame], PromptAssemblyContext]
RenderAgentFinalText = Callable[[LLMGenerationResult | None], str]
BuildAgentCommitPayload = Callable[[str, list[ToolObservation], list[str]], L1CommitPayload]
BuildMailboxEffect = Callable[[str], MailboxReplyEffect | None]
BuildRetryNote = Callable[[LLMGenerationResult | None, list[ToolObservation], int], str]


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


def channel_turn_program(
    opening_event: EventEnvelope,
    *,
    core_mode: str = "default",
    max_output_tokens: int = 1024,
) -> TurnProgram:
    def build_context(frame: AgentLoopFrame) -> PromptAssemblyContext:
        metadata = {}
        if frame.retry_note:
            metadata["retry_note"] = frame.retry_note
        return PromptAssemblyContext(
            event=opening_event,
            core_mode=core_mode,
            metadata=metadata,
        )

    def build_commit_payload(final_reply: str, observations: list[ToolObservation], reply_texts: list[str]) -> L1CommitPayload:
        return L1CommitPayload(
            turn_id=opening_event.event_id,
            transcript=_build_turn_transcript(opening_event, final_reply, observations=observations, reply_texts=reply_texts),
            tool_observations=list(observations),
        )

    return (
        yield from agent_turn_program(
            turn_id=opening_event.event_id,
            build_assembly_context=build_context,
            render_final_text=lambda outcome: outcome.text if outcome is not None else "",
            build_commit_payload=build_commit_payload,
            max_output_tokens=max_output_tokens,
            emit_mid_text=lambda text: MailboxReplyEffect(
                text=text,
                terminal=False,
                stream_companion=True,
            ),
            emit_final_text=lambda text: MailboxReplyEffect(text=text),
        )
    )


def agent_turn_program(
    *,
    turn_id: str,
    build_assembly_context: BuildAgentContext,
    render_final_text: RenderAgentFinalText,
    build_commit_payload: BuildAgentCommitPayload,
    max_output_tokens: int = 1024,
    emit_mid_text: BuildMailboxEffect | None = None,
    emit_final_text: BuildMailboxEffect | None = None,
    tools_override: list[dict[str, Any]] | None = None,
    build_retry_note: BuildRetryNote | None = None,
) -> TurnProgram:
    observations: list[ToolObservation] = []
    reply_texts: list[str] = []
    retry_note = ""
    retry_count = 0
    compact_generation_count = 0
    while True:
        frame = AgentLoopFrame(
            retry_note=retry_note,
            observations=tuple(observations),
            reply_texts=tuple(reply_texts),
        )
        assembly_context = build_assembly_context(frame)
        retry_note = ""
        advice = yield LLMPreflightEffect(
            assembly_context=assembly_context,
            max_output_tokens=max_output_tokens,
            tools_override=tools_override,
        )
        if getattr(advice.payload, "status", "") == LLMPreflightStatus.COMPACT_REQUIRED:
            if compact_generation_count >= 3:
                return (yield from _finish_compaction_failure_turn(
                    turn_id=turn_id,
                    text=(
                        "Context remains over budget after three atomic L1 "
                        "compactions; stopping instead of compacting the same "
                        "logical turn again."
                    ),
                    emit_final_text=emit_final_text,
                    build_commit_payload=build_commit_payload,
                    observations=observations,
                    reply_texts=reply_texts,
                ))
            compact_result = yield MemoryCompactEffect(
                assembly_context=assembly_context,
                target_input_budget=getattr(advice.payload, "target_input_budget", 0),
                reserved_output_tokens=getattr(advice.payload, "reserved_output_tokens", 0),
            )
            if compact_result.status != RuntimeStatus.OK:
                return (yield from _finish_compaction_failure_turn(
                    turn_id=turn_id,
                    text=compact_result.text,
                    emit_final_text=emit_final_text,
                    build_commit_payload=build_commit_payload,
                    observations=observations,
                    reply_texts=reply_texts,
                ))
            compact_generation_count += 1
            continue
        outcome_result = yield LLMRequestEffect(
            assembly_context=assembly_context,
            max_output_tokens=max_output_tokens,
            tools_override=tools_override,
        )
        outcome = _as_llm_outcome(outcome_result.payload)
        if outcome is not None and outcome.finish_reason == LLMFinishReason.COMPACT_REQUIRED:
            if compact_generation_count >= 3:
                return (yield from _finish_compaction_failure_turn(
                    turn_id=turn_id,
                    text=(
                        "Context remains over budget after three atomic L1 "
                        "compactions; stopping instead of compacting the same "
                        "logical turn again."
                    ),
                    emit_final_text=emit_final_text,
                    build_commit_payload=build_commit_payload,
                    observations=observations,
                    reply_texts=reply_texts,
                ))
            compact_result = yield MemoryCompactEffect(
                assembly_context=assembly_context,
                target_input_budget=outcome.target_input_budget,
                reserved_output_tokens=outcome.reserved_output_tokens,
            )
            if compact_result.status != RuntimeStatus.OK:
                return (yield from _finish_compaction_failure_turn(
                    turn_id=turn_id,
                    text=compact_result.text,
                    emit_final_text=emit_final_text,
                    build_commit_payload=build_commit_payload,
                    observations=observations,
                    reply_texts=reply_texts,
                ))
            compact_generation_count += 1
            continue
        if outcome is not None and outcome.tool_calls:
            retry_count = 0
            mid_text = str(outcome.text or "").strip()
            if mid_text:
                rendered = mid_text if emit_mid_text is None else ""
                effect = emit_mid_text(mid_text) if emit_mid_text is not None else None
                if effect is not None:
                    reply_result = yield effect
                    if reply_result.status == RuntimeStatus.QUEUED:
                        rendered = reply_result.text or mid_text
                if rendered.strip():
                    reply_texts.append(rendered)
            for tool_call in outcome.tool_calls:
                tool_result = yield ToolCallEffect(tool_call=tool_call)
                _append_tool_observation(observations, tool_result.payload)
            continue
        if build_retry_note is not None:
            note = build_retry_note(outcome, observations, retry_count)
            if str(note or "").strip():
                retry_note = str(note).strip()
                retry_count += 1
                continue
        final_reply = render_final_text(outcome)
        if not str(final_reply or "").strip():
            final_reply = "The LLM completed this turn without producing a final answer."
        effect = emit_final_text(final_reply) if emit_final_text is not None else None
        if effect is not None:
            reply_result = yield effect
            if reply_result.status != RuntimeStatus.QUEUED:
                final_reply = reply_result.text or final_reply
            elif reply_result.text:
                final_reply = reply_result.text
        if final_reply.strip():
            reply_texts.append(final_reply)
        return TurnOutcome(
            turn_id=turn_id,
            final_reply=final_reply,
            commit_payload=build_commit_payload(final_reply, observations, reply_texts),
            reply_texts=tuple(reply_texts),
        )


def background_observation_program(event: EventEnvelope, *, core_mode: str,
                                   max_output_tokens: int) -> TurnProgram:
    """Python host adapter for an internal observation (not a fresh user input)."""
    def commit(final_reply, observations, replies):
        return L1CommitPayload(turn_id=event.event_id, tool_observations=list(observations), transcript=[
            L1TranscriptMessage(role="user", content=event.payload.text, kind=L1MessageKind.RUNTIME_CONTEXT_ARTIFACT),
            *[L1TranscriptMessage(role="assistant", content=text, kind=L1MessageKind.ASSISTANT_REPLY)
              for text in (replies or [final_reply]) if text],
        ])

    return (yield from agent_turn_program(
        turn_id=event.event_id,
        build_assembly_context=lambda frame: PromptAssemblyContext(event=event, core_mode=core_mode,
            metadata={"retry_note": frame.retry_note} if frame.retry_note else {}),
        render_final_text=lambda outcome: str(outcome.text or "") if outcome else "",
        build_commit_payload=commit, max_output_tokens=max_output_tokens,
        emit_mid_text=lambda text: MailboxReplyEffect(text=text, terminal=False, stream_companion=True),
        emit_final_text=lambda text: MailboxReplyEffect(text=text),
    ))


def _finish_compaction_failure_turn(
    *,
    turn_id: str,
    text: str,
    emit_final_text: BuildMailboxEffect | None,
    build_commit_payload: BuildAgentCommitPayload,
    observations: list[ToolObservation],
    reply_texts: list[str],
) -> TurnProgram:
    detail = str(
        text or "Memory compaction failed; the current turn cannot safely continue."
    ).strip()
    recovery = "Please run `/compact` manually, then resend your request."
    final_reply = detail if recovery in detail else f"{detail}\n\n{recovery}"
    effect = emit_final_text(final_reply) if emit_final_text is not None else None
    if effect is not None:
        reply_result = yield effect
        if reply_result.status != RuntimeStatus.QUEUED:
            final_reply = reply_result.text or final_reply
        elif reply_result.text:
            final_reply = reply_result.text
    if final_reply:
        reply_texts.append(final_reply)
    return TurnOutcome(
        turn_id=turn_id,
        final_reply=final_reply,
        commit_payload=build_commit_payload(final_reply, observations, reply_texts),
        reply_texts=tuple(reply_texts),
    )


def _build_turn_transcript(
    opening_event: EventEnvelope,
    final_reply: str,
    observations: list[ToolObservation] | None = None,
    reply_texts: list[str] | tuple[str, ...] | None = None,
) -> list[L1TranscriptMessage]:
    _ = observations
    user_text = extract_text_from_payload(opening_event.payload)
    transcript: list[L1TranscriptMessage] = []
    if user_text:
        transcript.append(L1TranscriptMessage(role="user", content=user_text, kind=L1MessageKind.USER_REQUEST))
    replies = tuple(str(item).strip() for item in (reply_texts or (final_reply,)) if str(item).strip())
    for assistant_content in replies:
        transcript.append(
            L1TranscriptMessage(
                role="assistant",
                content=assistant_content,
                kind=L1MessageKind.ASSISTANT_REPLY,
            )
        )
    return transcript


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
