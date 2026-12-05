from __future__ import annotations

from pal.shared.tool_protocol import ToolCallIR
from pal.llm.response_blocks import ResponseBlock, ResponseBlockSnapshot, ResponseBlockUpdate

import json
from dataclasses import dataclass, replace
from typing import Any, Mapping

from pal.llm.replay_compatibility import accepts_replay
from pal.llm.ir import (
    ImagePartIR,
    InstructionScopeIR,
    LLMFinishReason,
    LLMRequestIR,
    LLMResponseDeltaKind,
    LLMResponseItemKind,
    MessageRole,
    PromptRegionIR,
    ReasoningPartIR,
    TextPartIR,
    ThinkingLevel,
    WireShape,
)
from pal.llm.shapes.base import (
    EncodedRequest,
    EncodedMessageSpan,
    ShapeCodecBase,
    ShapeContext,
    ShapeDecodeError,
    _JSONFrame,
    finalize_cache_spans,
    apply_request_root_instructions,
    request_parameter_supported,
)
from pal.llm.shapes.builder import ResponseBlockBuilder, canonical_finish_reason
from pal.llm.shapes.common import anthropic_tool_definition, tool_results
from pal.shared.json_values import thaw_json


@dataclass(frozen=True)
class AnthropicMessagesCodec(ShapeCodecBase):
    wire_shape: WireShape = WireShape.ANTHROPIC_MESSAGES

    def prepare_keepalive(self, encoded: EncodedRequest, context: ShapeContext) -> EncodedRequest | None:
        payload, extra = thaw_json(encoded.payload), thaw_json(encoded.extra_body)
        merged = {**payload, **extra}
        if ((merged.get("thinking") or {}).get("type") == "enabled"
                or (merged.get("output_config") or {}).get("format")
                or (merged.get("tool_choice") or {}).get("type") in {"tool", "any"}
                or any(tool.get("type") not in {None, "custom"} for tool in merged.get("tools", ()))):
            return None
        if context.base_url.rstrip("/") == "https://openrouter.ai/api":
            # The gateway accepts zero but silently treats it as a regular
            # generation. A one-token request was verified instead.
            if "messages" in extra:
                return None
            payload["max_tokens"] = 1
            payload["messages"].append({"role": "user", "content": "Reply with PING only."})
        else:
            payload["max_tokens"] = 0
        extra.pop("max_tokens", None)
        return replace(encoded, payload=payload, extra_body=extra)

    def encode(self, request: LLMRequestIR, context: ShapeContext) -> EncodedRequest:
        system_parts: list[dict[str, Any]] = []
        messages: list[dict[str, Any]] = []
        spans: list[EncodedMessageSpan] = []
        from pal.llm.cache_capabilities import supports_turn_scoped_instructions, canonical_claude_model
        scoped_supported = supports_turn_scoped_instructions(context.wire_shape, context.model_id, context.base_url, context.capabilities)
        opus55 = canonical_claude_model(context.model_id) == "claude-opus-5-5"
        from pal.llm.effort_updates import message_effort_update
        for message in request.messages:
            wire_start = len(messages)
            system_start = len(system_parts)
            try:
                if message.instruction_scope == InstructionScopeIR.NEXT_USER_MESSAGE:
                    if not scoped_supported:
                        raise ShapeDecodeError("endpoint does not support turn-scoped system messages")
                    if (not messages and not context.has_conversation_prefix) or (
                            messages and messages[-1].get("role") not in {"user", "system"}):
                        raise ShapeDecodeError("turn-scoped system message must follow a user or tool result")
                    messages.append({"role": "system", "clear_at": "next_user_message", "content": [
                        {"type": "text", "text": part.text} for part in message.parts]})
                    spans.append(EncodedMessageSpan(message.message_id))
                    continue
                # Boundary-aware hoisting (review G2): system/developer content
                # joins the top-level ``system`` ONLY at the request head — no
                # chronological message emitted yet AND no conversation prefix
                # preceding this batch (the incremental tail cannot see the
                # frozen prefix, so the boundary comes from the context flag).
                # Mid-conversation system/developer content degrades to a
                # chronological user block so the complete and incremental
                # encodings agree on presence, placement, and role.
                at_request_head = (
                    not messages and not context.has_conversation_prefix
                )
                if at_request_head and (
                    message.role == MessageRole.SYSTEM
                    or (
                        message.role == MessageRole.DEVELOPER
                        and message.prompt_region != PromptRegionIR.ACTIVE_DYNAMIC
                    )
                ):
                    text = "".join(part.text for part in message.parts if isinstance(part, TextPartIR))
                    if text:
                        system_parts.append({"type": "text", "text": text})
                        spans.append(
                            EncodedMessageSpan(
                                message.message_id,
                                (("system", len(system_parts) - 1),),
                            )
                        )
                    else:
                        spans.append(EncodedMessageSpan(message.message_id))
                    continue
                if message.role in (MessageRole.SYSTEM, MessageRole.DEVELOPER):
                    # Legacy/compatible endpoints lack the scoped system
                    # contract. Preserve
                    # chronological placement by degrading runtime developer
                    # guidance (and mid-stream system content) to a distinct
                    # user content block. Keeping it distinct lets a cache
                    # marker remain on the immutable user block immediately
                    # before this dynamic suffix.
                    blocks = _anthropic_user_content(message.parts)
                    if blocks:
                        _append_message(messages, "user", blocks)
                    spans.append(
                        EncodedMessageSpan(
                            message.message_id,
                            _last_message_cache_targets(messages) if blocks else (),
                        )
                    )
                    continue
                if message.role == MessageRole.TOOL:
                    blocks = [
                        {
                            "type": "tool_result",
                            "tool_use_id": result.call_id,
                            "content": result.content,
                            "is_error": not result.ok,
                        }
                        for result in tool_results(message)
                    ]
                    if blocks:
                        _append_message(messages, "user", blocks)
                    spans.append(
                        EncodedMessageSpan(
                            message.message_id,
                            _last_message_cache_targets(messages) if blocks else (),
                        )
                    )
                    continue
                if (
                    message.role == MessageRole.ASSISTANT
                    and message.replay is not None
                    and accepts_replay(message.replay,
                        capabilities=context.capabilities,
                        wire_shape=self.wire_shape,
                        endpoint_id=context.endpoint_id,
                        model_id=context.model_id,
                    )
                ):
                    content = message.replay.payload.get("content")
                    if isinstance(content, (list, tuple)):
                        _append_message(messages, "assistant", [thaw_json(item) for item in content if isinstance(item, Mapping)])
                        spans.append(
                            EncodedMessageSpan(
                                message.message_id,
                                _last_message_cache_targets(messages),
                            )
                        )
                        continue
                if message.role == MessageRole.ASSISTANT:
                    blocks: list[dict[str, Any]] = []
                    # Anthropic requires a valid provider signature on every
                    # thinking block and opaque data on redacted_thinking. Only
                    # native replay carries those fields; never synthesize
                    # unsigned thinking blocks from provider-neutral IR.
                    text = "".join(part.text for part in message.parts if isinstance(part, TextPartIR))
                    if text:
                        blocks.append({"type": "text", "text": text})
                    for part in message.parts:
                        if isinstance(part, ToolCallIR):
                            blocks.append(
                                {
                                    "type": "tool_use",
                                    "id": part.call_id,
                                    "name": part.name,
                                    "input": thaw_json(part.arguments),
                                }
                            )
                    if blocks:
                        _append_message(messages, "assistant", blocks)
                    spans.append(
                        EncodedMessageSpan(
                            message.message_id,
                            _last_message_cache_targets(messages) if blocks else (),
                        )
                    )
                    continue
                blocks = _anthropic_user_content(message.parts)
                if blocks:
                    effort = message_effort_update(message, context)
                    if effort is not None:
                        messages.append({"role": "system", "content": [], "output_config": {"effort": effort}})
                    _append_message(messages, "user", blocks)
                spans.append(
                    EncodedMessageSpan(
                        message.message_id,
                        _last_message_cache_targets(messages) if blocks else (),
                    )
                )
            finally:
                if spans and spans[-1].message_id == message.message_id:
                    paths = tuple(("messages", i) for i in range(wire_start, len(messages)))
                    paths += tuple(("system", i) for i in range(system_start, len(system_parts)))
                    spans[-1] = replace(spans[-1], wire_item_paths=paths or spans[-1].cache_targets)
        if not messages:
            messages.append({"role": "user", "content": "Continue."})

        policy = request.policy
        payload: dict[str, Any] = {
            "model": context.model_id,
            "messages": messages,
            "max_tokens": policy.max_output_tokens,
        }
        if system_parts:
            payload["system"] = system_parts
        thinking_active = policy.thinking_level not in {None, ThinkingLevel.OFF}
        if (
            policy.temperature is not None and not opus55
            and (not thinking_active or context.capabilities.get("supports_temperature") is True)
            and request_parameter_supported(context, "temperature", thinking_level=policy.thinking_level)
        ):
            payload["temperature"] = policy.temperature
        if request.tools:
            payload["tools"] = [anthropic_tool_definition(tool) for tool in request.tools]
            if policy.tool_choice not in {"", "auto", "omit"}:
                tool_choice_type = "any" if policy.tool_choice == "required" else policy.tool_choice
                if not (thinking_active and tool_choice_type == "any"):
                    payload["tool_choice"] = {"type": tool_choice_type}
        if policy.thinking_level == ThinkingLevel.MINIMAL:
            raise ValueError("anthropic_messages does not support effort 'minimal'")
        if policy.thinking_budget_tokens is not None and (
            policy.thinking_level in {None, ThinkingLevel.OFF}
            or not 1024 <= policy.thinking_budget_tokens < policy.max_output_tokens
        ):
            raise ValueError(
                "manual thinking requires a non-off level and "
                "1024 <= thinking_budget_tokens < max_output_tokens"
            )
        if opus55:
            if policy.thinking_level == ThinkingLevel.OFF or policy.thinking_budget_tokens is not None:
                raise ShapeDecodeError("Claude Opus 5.5 uses always-adaptive thinking; select an effort")
            if policy.thinking_level is not None:
                payload["output_config"] = {"effort": policy.thinking_level.value}
        elif policy.thinking_level == ThinkingLevel.OFF:
            payload["thinking"] = {"type": "disabled"}
        elif policy.thinking_level is not None:
            payload["output_config"] = {"effort": policy.thinking_level.value}
            if policy.thinking_budget_tokens is not None:
                payload["thinking"] = {
                    "type": "enabled",
                    "budget_tokens": policy.thinking_budget_tokens,
                }
            else:
                payload["thinking"] = {"type": "adaptive"}
        return finalize_cache_spans(apply_request_root_instructions(
            EncodedRequest(payload, tuple(spans)), context, request.request_instructions))

    def _new_decoder(self, context: ShapeContext) -> "AnthropicMessagesDecoder":
        return AnthropicMessagesDecoder(context)


class AnthropicMessagesDecoder:
    def __init__(self, context: ShapeContext) -> None:
        self.context = context
        self.builder = ResponseBlockBuilder(context)
        self.blocks: dict[int, dict[str, Any]] = {}
        self.tool_drafts: dict[int, dict[str, Any]] = {}
        self.complete = False

    def feed(self, frame: _JSONFrame) -> tuple[ResponseBlockUpdate, ...]:
        self.builder.observe_frame(frame)
        payload = dict(frame.payload)
        if isinstance(payload.get("content"), (list, tuple)):
            return self._feed_complete_message(payload)
        event_type = str(payload.get("type") or "")
        updates: list[ResponseBlockUpdate] = []
        if event_type == "content_block_start":
            updates.extend(self._start_block(payload))
        elif event_type == "content_block_delta":
            updates.extend(self._append_delta(payload))
        elif event_type == "content_block_stop":
            updates.extend(self._finish_block(_block_index(payload)))
        elif event_type == "message_delta":
            delta = payload.get("delta")
            stop_reason = delta.get("stop_reason") if isinstance(delta, Mapping) else None
            if stop_reason:
                reason = canonical_finish_reason(stop_reason, has_tools=self.builder.has_tools)
                if reason in {
                    LLMFinishReason.LENGTH,
                    LLMFinishReason.ERROR,
                    LLMFinishReason.CONTENT_FILTER,
                }:
                    if reason == LLMFinishReason.LENGTH and self.tool_drafts:
                        source = [dict(self.blocks[index]) for index in sorted(self.blocks)]
                        for position, index in enumerate(sorted(self.blocks)):
                            if index in self.tool_drafts:
                                raw = "".join(self.tool_drafts[index].get("input_json", ()))
                                if raw:
                                    source[position]["input"] = raw
                        self.builder.replay_source_payload = {"content": source}
                    self._discard_open_tools()
                    if reason in {
                        LLMFinishReason.ERROR,
                        LLMFinishReason.CONTENT_FILTER,
                    }:
                        self.builder.discard_tool_calls()
                else:
                    updates.extend(self._finalize_tools())
                self._refresh_replay()
                updates.append(self.builder.mark_complete(reason))
                self.complete = True
        elif event_type == "message_stop":
            updates.extend(self._finalize_tools())
            self._refresh_replay()
            if not self.complete:
                updates.append(self.builder.mark_complete("tool_calls" if self.builder.has_tools else "stop"))
            self.complete = True
        return tuple(updates)

    def finish(self) -> ResponseBlockSnapshot:
        if not self.builder.complete:
            self._discard_open_tools()
            self.builder.mark_complete(
                LLMFinishReason.TOOL_CALLS
                if self.builder.has_tools
                else LLMFinishReason.ERROR
            )
        self._refresh_replay()
        return self.builder.finish()

    def _feed_complete_message(self, payload: Mapping[str, Any]) -> tuple[ResponseBlockUpdate, ...]:
        updates: list[ResponseBlockUpdate] = []
        content = list(payload.get("content") or [])
        reason = canonical_finish_reason(payload.get("stop_reason") or "stop", has_tools=False)
        self.blocks = {index: dict(block) for index, block in enumerate(content) if isinstance(block, Mapping)}
        if reason == LLMFinishReason.LENGTH and self.blocks and self.blocks[max(self.blocks)].get("type") == "tool_use":
            self.builder.replay_source_payload = {"content": [self.blocks[index] for index in sorted(self.blocks)]}
            self.blocks.pop(max(self.blocks))
        for index in sorted(self.blocks):
            block = self.blocks[index]
            block_type = str(block.get("type") or "")
            if block_type == "text":
                update = self.builder.append_text(str(block.get("text") or ""))
            elif block_type == "thinking":
                update = self.builder.append_reasoning(str(block.get("thinking") or ""))
            elif block_type == "redacted_thinking":
                update = self.builder.append_reasoning("", redacted=True)
            elif block_type == "tool_use" and reason not in {
                LLMFinishReason.ERROR,
                LLMFinishReason.CONTENT_FILTER,
            }:
                call_id = str(block.get("id") or "").strip()
                if not call_id:
                    self.blocks.pop(index, None)
                    continue
                update = self.builder.append_tool_block(
                    call_id=call_id,
                    name=str(block.get("name") or ""),
                    arguments=block.get("input") or {}, label="Anthropic tool input",
                )
            else:
                update = None
            if update is not None:
                updates.append(update)
                item_kind = (
                    LLMResponseItemKind.TOOL_CALL
                    if block_type == "tool_use"
                    else LLMResponseItemKind.REASONING
                    if block_type in {"thinking", "redacted_thinking"}
                    else LLMResponseItemKind.MESSAGE
                )
                committed = self.builder.commit_item(
                    item_id=str(block.get("id") or f"{self.builder.message_id}:{index}"),
                    item_kind=item_kind,
                    tool_block=update.tool_block,
                )
                if committed is not None:
                    updates.append(committed)
        self._refresh_replay()
        updates.append(self.builder.mark_complete(canonical_finish_reason(reason, has_tools=self.builder.has_tools)))
        self.complete = True
        return tuple(updates)

    def _start_block(self, payload: Mapping[str, Any]) -> list[ResponseBlockUpdate]:
        index = _block_index(payload)
        block = payload.get("content_block")
        if not isinstance(block, Mapping):
            return []
        self.blocks[index] = dict(block)
        update = None
        if block.get("type") == "text":
            update = self.builder.append_text(str(block.get("text") or ""))
        elif block.get("type") == "thinking":
            update = self.builder.append_reasoning(str(block.get("thinking") or ""))
        if block.get("type") == "tool_use":
            self.tool_drafts[index] = {
                "id": str(block.get("id") or ""),
                "name": str(block.get("name") or ""),
                "input_json": [],
            }
        self._refresh_replay()
        return [update] if update is not None else []

    def _append_delta(self, payload: Mapping[str, Any]) -> list[ResponseBlockUpdate]:
        index = _block_index(payload)
        delta = payload.get("delta")
        if not isinstance(delta, Mapping):
            return []
        delta_type = str(delta.get("type") or "")
        block = self.blocks.setdefault(index, {})
        expected_block = {
            "text_delta": "text",
            "thinking_delta": "thinking",
            "signature_delta": "thinking",
            "citations_delta": "text",
            "input_json_delta": "tool_use",
        }.get(delta_type)
        if expected_block is not None and block.get("type") != expected_block:
            raise ShapeDecodeError(
                f"Anthropic {delta_type} does not match block {index} type {block.get('type')!r}"
            )
        if delta_type == "text_delta":
            text = str(delta.get("text") or "")
            block["type"] = "text"
            block["text"] = str(block.get("text") or "") + text
            update = self.builder.append_text(text)
            self._refresh_replay()
            return [update] if update is not None else []
        if delta_type == "thinking_delta":
            text = str(delta.get("thinking") or "")
            block["type"] = "thinking"
            block["thinking"] = str(block.get("thinking") or "") + text
            update = self.builder.append_reasoning(text)
            self._refresh_replay()
            return [update] if update is not None else []
        if delta_type == "signature_delta":
            block["signature"] = str(delta.get("signature") or "")
            self._refresh_replay()
            return []
        if delta_type == "citations_delta":
            # Native block extensions belong to the codec/replay envelope, not
            # to provider-independent text parts. Preserve the entire object.
            citation = delta.get("citation")
            if not isinstance(citation, Mapping):
                raise ShapeDecodeError("Anthropic citations_delta has no citation object")
            citations = list(block.get("citations") or ())
            citations.append(thaw_json(citation))
            block["citations"] = citations
            self._refresh_replay()
            return []
        if delta_type == "input_json_delta":
            draft = self.tool_drafts.setdefault(index, {"id": "", "name": "", "input_json": []})
            draft["input_json"].append(str(delta.get("partial_json") or ""))
        return []

    def _finish_block(self, index: int) -> list[ResponseBlockUpdate]:
        draft = self.tool_drafts.get(index)
        if draft is None:
            block = dict(self.blocks.get(index) or {})
            kind = str(block.get("type") or "")
            committed = self.builder.commit_item(
                item_id=str(block.get("id") or f"{self.builder.message_id}:{index}"),
                item_kind=(
                    LLMResponseItemKind.REASONING
                    if kind in {"thinking", "redacted_thinking"}
                    else LLMResponseItemKind.MESSAGE
                    if kind == "text"
                    else LLMResponseItemKind.UNKNOWN
                ),
            )
            return [committed] if committed is not None else []
        if not str(draft.get("id") or "").strip():
            self.tool_drafts.pop(index, None)
            self.blocks.pop(index, None)
            return []
        name = str(draft.get("name") or "").strip()
        raw = "".join(str(item) for item in draft.get("input_json") or []) or "{}"
        arguments = raw
        self.tool_drafts.pop(index, None)
        self.blocks[index] = {
            "type": "tool_use",
            "id": str(draft["id"]),
            "name": name,
            "input": _decode_tool_input_for_replay(arguments),
        }
        self._refresh_replay()
        tool_update = self.builder.append_tool_block(
            call_id=str(draft["id"]),
            name=name,
            arguments=arguments, label=f"tool {name} input",
        )
        committed = self.builder.commit_item(
            item_id=str(draft["id"]),
            item_kind=LLMResponseItemKind.TOOL_CALL,
            tool_block=tool_update.tool_block,
        )
        return [
            tool_update,
            *([committed] if committed is not None else []),
        ]

    def _finalize_tools(self) -> list[ResponseBlockUpdate]:
        updates: list[ResponseBlockUpdate] = []
        for index in sorted(tuple(self.tool_drafts)):
            draft = self.tool_drafts.pop(index)
            call_id = str(draft.get("id") or "").strip()
            if not call_id:
                self.blocks.pop(index, None)
                continue
            name = str(draft.get("name") or "").strip()
            arguments = draft.get("parsed_input")
            if not isinstance(arguments, Mapping):
                raw = "".join(str(item) for item in draft.get("input_json") or []) or "{}"
                arguments = raw
            self.blocks[index] = {
                "type": "tool_use",
                "id": call_id,
                "name": name,
                "input": _decode_tool_input_for_replay(arguments),
            }
            updates.append(
                self.builder.append_tool_block(
                    call_id=call_id,
                    name=name,
                    arguments=arguments, label=f"tool {name} input",
                )
            )
            committed = self.builder.commit_item(
                item_id=call_id,
                item_kind=LLMResponseItemKind.TOOL_CALL,
                tool_block=updates[-1].tool_block,
            )
            if committed is not None:
                updates.append(committed)
        return updates

    def _discard_open_tools(self) -> None:
        for index in tuple(self.tool_drafts):
            self.blocks.pop(index, None)
        self.tool_drafts.clear()

    def _refresh_replay(self) -> None:
        self.builder.replay_payload = {"content": [self.blocks[index] for index in sorted(self.blocks)]}


def _append_message(messages: list[dict[str, Any]], role: str, content: Any) -> None:
    if messages and messages[-1].get("role") == role:
        previous = messages[-1].get("content")
        if isinstance(previous, (list, tuple)) and isinstance(content, (list, tuple)):
            previous.extend(content)
            return
        if isinstance(previous, str) and isinstance(content, str):
            messages[-1]["content"] = previous + "\n\n" + content
            return
    messages.append({"role": role, "content": content})


def _anthropic_user_content(parts: tuple[Any, ...]) -> list[dict[str, Any]]:
    rendered: list[dict[str, Any]] = []
    for part in parts:
        if isinstance(part, TextPartIR) and part.text:
            rendered.append({"type": "text", "text": part.text})
        elif isinstance(part, ImagePartIR):
            if part.source.startswith("data:") and ";base64," in part.source:
                header, data = part.source.split(",", 1)
                media_type = part.media_type or header.removeprefix("data:").split(";", 1)[0]
                rendered.append({"type": "image", "source": {"type": "base64", "media_type": media_type, "data": data}})
            else:
                rendered.append({"type": "image", "source": {"type": "url", "url": part.source}})
    return rendered


def _last_message_cache_targets(
    messages: list[dict[str, Any]],
) -> tuple[tuple[str | int, ...], ...]:
    message_index = len(messages) - 1
    if messages[message_index].get("clear_at") == "next_user_message":
        return ()
    content = messages[message_index].get("content")
    if isinstance(content, str):
        return (("messages", message_index),) if content else ()
    if not isinstance(content, (list, tuple)) or not content:
        return ()
    cacheable = {
        "text",
        "image",
        "document",
        "tool_use",
        "tool_result",
    }
    for index in range(len(content) - 1, -1, -1):
        block = content[index]
        if isinstance(block, Mapping) and str(block.get("type") or "") in cacheable:
            return (("messages", message_index, "content", index),)
    return ()


def _block_index(payload: Mapping[str, Any]) -> int:
    value = payload.get("index")
    if type(value) is not int or value < 0:
        raise ShapeDecodeError("Anthropic stream event requires a non-negative integer index")
    return value


def _decode_tool_input_for_replay(arguments: Any) -> Any:
    if isinstance(arguments, str):
        try:
            parsed = json.loads(arguments)
        except ValueError:
            return arguments
        if isinstance(parsed, dict):
            return parsed
        return arguments
    return thaw_json(arguments)
