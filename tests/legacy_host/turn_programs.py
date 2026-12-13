"""Historical Python generation loops for the mixed-host regression suite."""
from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Callable

from pal.core.turns import (
    L1CommitPayload, LLMPreflightEffect, LLMRequestEffect, MailboxReplyEffect,
    MemoryCompactEffect, ToolCallEffect, ToolObservation, TurnOutcome, TurnProgram,
    _append_tool_observation, _as_llm_outcome,
)
from pal.foundation import EventEnvelope
from pal.llm.contracts import LLMGenerationResult
from pal.memory import L1MessageKind, L1TranscriptMessage
from pal.shared import LLMFinishReason, LLMPreflightStatus, PromptAssemblyContext, RuntimeStatus, ToolExecutionResult
from pal.shared.payloads import extract_text_from_payload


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
