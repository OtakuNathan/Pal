from __future__ import annotations

from pal.foundation.diagnostics import diagnostic_value

from pal.shared.tool_protocol import ToolCallIR
from pal.llm.response_blocks import ResponseBlock, ResponseBlockSnapshot, ResponseBlockUpdate

import json
from dataclasses import dataclass, replace
from typing import Any, Mapping

from pal.llm.replay_compatibility import accepts_replay
from pal.llm.compaction import NATIVE_WINDOW_KEY, is_native_window, validate_native_window
from pal.llm.ir import (
    ImagePartIR,
    LLMFinishReason,
    LLMRequestIR,
    LLMResponseDeltaKind,
    LLMResponseItemKind,
    MessageRole,
    ReasoningPartIR,
    TextPartIR,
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
    openai_reasoning_effort,
    request_parameter_supported,
)
from pal.llm.shapes.builder import (
    ResponseBlockBuilder,
    canonical_finish_reason,
)
from pal.llm.shapes.common import responses_tool_definition, tool_results
from pal.shared.json_values import thaw_json
from pal.llm.chatgpt import ChatGPTError, UNSUPPORTED_PARAMETERS, is_chatgpt, response_error


@dataclass(frozen=True)
class OpenAIResponseCodec(ShapeCodecBase):
    wire_shape: WireShape = WireShape.OPENAI_RESPONSE
    # Endpoint assembly binds access policy once. None preserves the direct
    # codec API, whose callers supply their profile through ShapeContext.
    subscription: bool | None = None

    def prepare_keepalive(self, encoded: EncodedRequest, context: ShapeContext) -> EncodedRequest | None:
        if self.subscription or not request_parameter_supported(context, "max_output_tokens"):
            return None
        payload, extra = thaw_json(encoded.payload), thaw_json(encoded.extra_body)
        if any(tool.get("type") != "function" for tool in extra.get("tools", payload.get("tools", ()))):
            return None
        if any(k in extra for k in ("input", "max_output_tokens", "instructions")) or payload.get("tool_choice") not in (None, "auto", "none"):
            return None
        if payload.get("previous_response_id") or extra.get("previous_response_id") or payload.get("store") is True:
            return None
        payload["max_output_tokens"] = 16
        ping = "Reply only with PING. Do not call tools."
        # A suffix-capable instructions field can still change the provider's
        # reasoning replay context. Retain it (including absence) verbatim and
        # append an unmarked, disposable user item after the last cache cut.
        payload["input"].append({"role": "user", "content": [{"type": "input_text", "text": ping}]})
        return replace(encoded, payload=payload, extra_body=extra)

    def encode(self, request: LLMRequestIR, context: ShapeContext) -> EncodedRequest:
        subscription = self.subscription if self.subscription is not None else is_chatgpt(context.capabilities)
        input_items: list[dict[str, Any]] = []
        spans: list[EncodedMessageSpan] = []
        from pal.llm.effort_updates import message_effort_update, EFFORT_PIN
        for message in request.messages:
            replaced_prefix = []
            replaced_spans = []
            if is_native_window(message):
                validate_native_window(message.replay)
                if not accepts_replay(message.replay, capabilities=context.capabilities,
                        wire_shape=self.wire_shape, endpoint_id=context.endpoint_id, model_id=context.model_id):
                    raise ShapeDecodeError("native compact history needs a handoff on its source endpoint")
                prefix = thaw_json(message.replay.payload[NATIVE_WINDOW_KEY].get("covered_prefix", ()))
                if prefix and input_items[-len(prefix):] == prefix:
                    replaced_prefix = prefix
                    replaced_spans = list(spans)
                    del input_items[-len(prefix):]
                    spans = [EncodedMessageSpan(span.message_id) for span in spans]
            wire_start = len(input_items)
            try:
                targets: list[tuple[str | int, ...]] = []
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
                    output = message.replay.payload.get("output")
                    if isinstance(output, (list, tuple)):
                        input_items.extend(thaw_json(item) for item in output if isinstance(item, Mapping))
                        if is_native_window(message):
                            pin = message.replay.payload[NATIVE_WINDOW_KEY].get(EFFORT_PIN)
                            if (pin and pin["effective"] != pin["base"]
                                    and request.policy.thinking_level in {None, pin["base"]}):
                                input_items.append({"type": "configuration_update",
                                    "reasoning": {"effort": pin["effective"]}})
                        if replaced_prefix and input_items[wire_start:wire_start + len(replaced_prefix)] == replaced_prefix:
                            spans = replaced_spans
                        spans.append(EncodedMessageSpan(message.message_id))
                        continue
                if message.role in {MessageRole.SYSTEM, MessageRole.DEVELOPER}:
                    text = "".join(part.text for part in message.parts if isinstance(part, TextPartIR))
                    if text:
                        input_items.append(
                            {
                                "role": "developer" if subscription else message.role.value,
                                "content": [{"type": "input_text", "text": text}],
                            }
                        )
                        targets.append(("input", len(input_items) - 1, "content", 0))
                    spans.append(EncodedMessageSpan(message.message_id, tuple(targets)))
                    continue
                if message.role == MessageRole.TOOL:
                    for result in tool_results(message):
                        input_items.append(
                            {
                                "type": "function_call_output",
                                "call_id": result.call_id,
                                "output": [
                                    {"type": "input_text", "text": result.content}
                                ],
                            }
                        )
                        targets.append(
                            ("input", len(input_items) - 1, "output", 0)
                        )
                    spans.append(
                        EncodedMessageSpan(message.message_id, tuple(targets))
                    )
                    continue
                if message.role == MessageRole.ASSISTANT:
                    text = "".join(part.text for part in message.parts if isinstance(part, TextPartIR))
                    if text:
                        input_items.append(
                            {
                                "type": "message",
                                "role": "assistant",
                                "content": [{"type": "output_text", "text": text}],
                            }
                        )
                    for part in message.parts:
                        if isinstance(part, ToolCallIR):
                            input_items.append(
                                {
                                    "type": "function_call",
                                    "call_id": part.call_id,
                                    "name": part.name,
                                    "arguments": json.dumps(thaw_json(part.arguments), ensure_ascii=False),
                                }
                            )
                    spans.append(EncodedMessageSpan(message.message_id, tuple(targets)))
                    continue
                content = _responses_user_content(message.parts)
                if content:
                    effort = message_effort_update(message, context)
                    if effort is not None:
                        input_items.append({"type": "configuration_update", "reasoning": {"effort": effort}})
                    input_items.append({"role": "user", "content": content})
                    if isinstance(content[-1], Mapping):
                        targets.append(("input", len(input_items) - 1, "content", len(content) - 1))
                spans.append(EncodedMessageSpan(message.message_id, tuple(targets)))
            finally:
                if spans and spans[-1].message_id == message.message_id:
                    paths = tuple(("input", i) for i in range(wire_start, len(input_items)))
                    spans[-1] = replace(spans[-1], wire_item_paths=paths or spans[-1].cache_targets)
                    if message.metadata.get("continuity_part_index") == 0 and paths:
                        spans[-1] = replace(spans[-1], continuity_target=(*paths[0], "content", 0))
        if not input_items:
            input_items.append({"role": "user", "content": "Continue."})
        policy = request.policy
        payload: dict[str, Any] = {
            "model": context.model_id,
            "input": input_items,
            "max_output_tokens": policy.max_output_tokens,
        }
        from pal.llm.cache_capabilities import supports_response_instructions, supports_suffix_instructions
        if request.request_instructions:
            if not supports_response_instructions(context.wire_shape, context.capabilities):
                raise ShapeDecodeError("request-scoped instructions disabled for this endpoint")
            payload["instructions"] = request.request_instructions
        # L1 owns the conversation. Request portable reasoning instead of
        # relying on provider-side response storage. The explicit include
        # also supports endpoints predating automatic stateless encryption.
        if request_parameter_supported(context, "store"):
            payload["store"] = False
        if request_parameter_supported(context, "include"):
            payload["include"] = ["reasoning.encrypted_content"]
        if (
            policy.temperature is not None
            and request_parameter_supported(context, "temperature", thinking_level=policy.thinking_level)
        ):
            payload["temperature"] = policy.temperature
        if request.tools:
            payload["tools"] = [responses_tool_definition(tool) for tool in request.tools]
            if policy.tool_choice != "omit":
                payload["tool_choice"] = policy.tool_choice
        effort = openai_reasoning_effort(context, policy.thinking_level)
        if effort is not None:
            payload["reasoning"] = {"effort": effort}
        if policy.reasoning_context is not None:
            if not request_parameter_supported(context, "reasoning.context"):
                raise ShapeDecodeError("endpoint does not support requested reasoning.context")
            payload.setdefault("reasoning", {})["context"] = policy.reasoning_context
        if subscription:
            for parameter in UNSUPPORTED_PARAMETERS:
                payload.pop(parameter, None)
            payload["store"] = False
            if request.tools:
                payload["tools"] = [{"type": "namespace", "name": "pal",
                                     "description": "Pal tools", "tools": payload["tools"]}]
            for item in input_items:
                if item.get("type") == "function_call":
                    item["namespace"] = "pal"
        return finalize_cache_spans(EncodedRequest(payload, tuple(spans),
            instructions_are_suffix=supports_suffix_instructions(context.wire_shape, context.model_id, context.base_url, context.capabilities)))

    def _new_decoder(self, context: ShapeContext) -> "OpenAIResponseDecoder":
        return OpenAIResponseDecoder(context, subscription=self.subscription)


def _incomplete_response_call(item: Mapping[str, Any]) -> bool:
    return item.get("type") == "function_call" and item.get("status") == "incomplete"


def _response_incomplete_reason(payload: Mapping[str, Any]) -> str:
    details = payload.get("incomplete_details")
    reason = details.get("reason") if isinstance(details, Mapping) else None
    if reason == "max_output_tokens":
        return "length"
    if reason == "content_filter":
        return "content_filter"
    return "error"


class OpenAIResponseDecoder:
    def __init__(self, context: ShapeContext, *, subscription: bool | None = None) -> None:
        self.context = context
        self.subscription = subscription if subscription is not None else is_chatgpt(context.capabilities)
        self.builder = ResponseBlockBuilder(context)
        self.tool_drafts: dict[int, dict[str, Any]] = {}
        self.replay_items: dict[int, dict[str, Any]] = {}
        self.complete = False

    def feed(self, frame: _JSONFrame) -> tuple[ResponseBlockUpdate, ...]:
        if self.subscription:
            event = str(frame.payload.get("type") or "")
            if not event:
                raise ChatGPTError("missing_stream_event")
            response = frame.payload.get("response")
            if event == "response.completed" and isinstance(response, Mapping):
                for item in response.get("output", ()):
                    if isinstance(item, Mapping) and item.get("namespace") not in (None, "pal"):
                        raise ChatGPTError("unexpected_tool_namespace")
            if event in {"response.failed", "error"}:
                self.builder.discard_tool_calls()
                raise response_error(frame.payload.get("response") or frame.payload)
            if event == "response.incomplete":
                self.builder.discard_tool_calls()
                raise ChatGPTError("response_incomplete")
            item = frame.payload.get("item")
            if isinstance(item, Mapping) and item.get("namespace") not in (None, "pal"):
                raise ChatGPTError("unexpected_tool_namespace")
        self.builder.observe_frame(frame)
        payload = dict(frame.payload)
        if isinstance(payload.get("output"), (list, tuple)):
            return self._feed_complete_response(payload)
        event_type = str(payload.get("type") or "").strip()
        response = payload.get("response")
        if event_type in {"response.failed", "error"}:
            self.builder.metadata["provider_error"] = json.dumps(diagnostic_value(thaw_json(payload)), ensure_ascii=False)
        if event_type == "error":
            self._discard_open_tools()
            self.builder.discard_tool_calls()
            self.complete = True
            return (self.builder.mark_complete("error"),)
        updates: list[ResponseBlockUpdate] = []
        if event_type in {"response.output_text.delta", "response.refusal.delta"}:
            text = str(payload.get("delta") or "")
            if text:
                self.builder.append_text(text)
                self._refresh_replay()
                updates.append(self.builder.update(LLMResponseDeltaKind.TEXT, text_delta=text))
        elif event_type in {
            "response.reasoning_summary_text.delta",
            "response.reasoning_text.delta",
        }:
            text = str(payload.get("delta") or "")
            if text:
                self.builder.append_reasoning(text)
                self._refresh_replay()
                updates.append(self.builder.update(LLMResponseDeltaKind.REASONING, text_delta=text))
        elif event_type == "response.output_item.added":
            self._start_item(payload)
        elif event_type == "response.function_call_arguments.delta":
            self._append_tool_arguments(payload)
        elif event_type == "response.output_item.done":
            updates.extend(self._finish_item(payload))
        elif event_type in {"response.completed", "response.incomplete", "response.failed"}:
            if isinstance(response, Mapping) and not self.builder.parts:
                final = dict(response)
                if event_type != "response.completed":
                    final.setdefault("status", "incomplete" if event_type == "response.incomplete" else "failed")
                return self._feed_complete_response(final)
            if isinstance(response, Mapping) and isinstance(response.get("output"), (list, tuple)):
                # Final items can carry opaque fields absent from deltas.
                self.replay_items = {
                    index: dict(item) for index, item in enumerate(response["output"])
                    if isinstance(item, Mapping)
                }
            status_reason = (
                _response_incomplete_reason(response if isinstance(response, Mapping) else {})
                if event_type == "response.incomplete"
                else "error"
                if event_type == "response.failed"
                else "tool_calls"
                if self.builder.has_tools
                else "stop"
            )
            if event_type == "response.completed" and any(_incomplete_response_call(item) for item in self.replay_items.values()):
                status_reason = "error"
            if status_reason in {"length", "error", "content_filter"}:
                self._discard_open_tools()
                if status_reason != "length":
                    self.builder.discard_tool_calls()
                if status_reason == "error":
                    self.builder.metadata["provider_error"] = json.dumps(diagnostic_value(thaw_json(response or {})), ensure_ascii=False)
            else:
                updates.extend(self._finalize_tools())
            self._refresh_replay()
            updates.append(self.builder.mark_complete(status_reason))
            self.complete = True
        return tuple(updates)

    def finish(self) -> ResponseBlockSnapshot:
        if self.subscription and not self.complete:
            self.builder.discard_tool_calls()
            raise ChatGPTError("stream_interrupted")
        if not self.builder.complete:
            self._discard_open_tools()
            self.builder.mark_complete(
                LLMFinishReason.TOOL_CALLS
                if self.builder.has_tools
                else LLMFinishReason.ERROR
            )
        self._refresh_replay()
        return self.builder.finish()

    def _feed_complete_response(self, payload: dict[str, Any]) -> tuple[ResponseBlockUpdate, ...]:
        updates: list[ResponseBlockUpdate] = []
        output = list(payload.get("output") or [])
        status = str(payload.get("status") or "").strip().lower()
        failed = status in {"failed", "error", "cancelled", "canceled"}
        incomplete = bool(payload.get("incomplete_details") or status == "incomplete")
        incomplete_finish = _response_incomplete_reason(payload) if incomplete else None
        failed = failed or incomplete_finish == "error" or (
            status == "completed" and any(isinstance(item, Mapping) and _incomplete_response_call(item) for item in output)
        )
        if failed:
            self.builder.metadata["provider_error"] = json.dumps(diagnostic_value(thaw_json(payload)), ensure_ascii=False)
        self.replay_items = {
            index: dict(item)
            for index, item in enumerate(output)
            if isinstance(item, Mapping)
        }
        for index, item in tuple(self.replay_items.items()):
            kind = str(item.get("type") or "")
            if kind == "message":
                for block in list(item.get("content") or []):
                    if not isinstance(block, Mapping):
                        continue
                    if block.get("type") in {"output_text", "refusal"}:
                        update = self.builder.append_text(str(block.get("text") or block.get("refusal") or ""))
                        if update is not None:
                            updates.append(update)
                committed = self.builder.commit_item(
                    item_id=_response_item_id(self.builder.message_id, index, item),
                    item_kind=LLMResponseItemKind.MESSAGE,
                )
                if committed is not None:
                    updates.append(committed)
                continue
            if kind == "reasoning":
                for block in list(item.get("summary") or []):
                    if isinstance(block, Mapping):
                        update = self.builder.append_reasoning(str(block.get("text") or ""))
                        if update is not None:
                            updates.append(update)
                committed = self.builder.commit_item(
                    item_id=_response_item_id(self.builder.message_id, index, item),
                    item_kind=LLMResponseItemKind.REASONING,
                )
                if committed is not None:
                    updates.append(committed)
                continue
            item_complete = not _incomplete_response_call(item) and (
                not incomplete or str(item.get("status") or "").lower() == "completed"
            )
            if kind == "function_call" and item_complete and not failed and incomplete_finish != "content_filter":
                call_id = str(item.get("call_id") or "").strip()
                if not call_id:
                    self.replay_items.pop(index, None)
                    continue
                tool_update = self.builder.append_tool_block(
                    call_id=call_id,
                    name=str(item.get("name") or ""),
                    arguments=item.get("arguments") or {}, label="Responses tool arguments",
                )
                updates.append(tool_update)
                committed = self.builder.commit_item(
                    item_id=_response_item_id(self.builder.message_id, index, item),
                    item_kind=LLMResponseItemKind.TOOL_CALL,
                    tool_block=tool_update.tool_block,
                )
                if committed is not None:
                    updates.append(committed)
        self._refresh_replay()
        finish = (
            "error"
            if failed
            else incomplete_finish
            if incomplete
            else "tool_calls"
            if self.builder.has_tools
            else "stop"
        )
        updates.append(self.builder.mark_complete(finish))
        self.complete = True
        return tuple(updates)

    def _start_item(self, payload: Mapping[str, Any]) -> None:
        index = _output_index(payload)
        item = payload.get("item")
        if not isinstance(item, Mapping):
            return
        self.replay_items[index] = dict(item)
        if item.get("type") == "function_call":
            self.tool_drafts[index] = {
                "call_id": str(item.get("call_id") or ""),
                "name": str(item.get("name") or ""),
                "arguments": [str(item.get("arguments") or "")],
            }

    def _append_tool_arguments(self, payload: Mapping[str, Any]) -> None:
        index = _output_index(payload)
        draft = self.tool_drafts.setdefault(
            index,
            {
                "call_id": str(payload.get("call_id") or ""),
                "name": str(payload.get("name") or ""),
                "arguments": [],
            },
        )
        delta = payload.get("delta")
        if isinstance(delta, str):
            draft["arguments"].append(delta)

    def _finish_item(self, payload: Mapping[str, Any]) -> list[ResponseBlockUpdate]:
        index = _output_index(payload)
        item = payload.get("item")
        if isinstance(item, Mapping):
            self.replay_items[index] = dict(item)
            if _incomplete_response_call(item):
                self.tool_drafts.pop(index, None)
                self._refresh_replay()
                return []
            if item.get("type") == "function_call":
                draft = self.tool_drafts.setdefault(index, {"arguments": []})
                draft["call_id"] = str(item.get("call_id") or draft.get("call_id") or "")
                draft["name"] = str(item.get("name") or draft.get("name") or "")
                if item.get("arguments") is not None:
                    draft["arguments"] = [str(item.get("arguments") or "")]
        kind = str(dict(item or {}).get("type") or self.replay_items.get(index, {}).get("type") or "")
        updates: list[ResponseBlockUpdate] = []
        tool_block = None
        if kind == "function_call":
            tool_updates = self._finalize_tool(index)
            updates.extend(tool_updates)
            if tool_updates:
                tool_block = tool_updates[-1].tool_block
            item_kind = LLMResponseItemKind.TOOL_CALL
        elif kind == "reasoning":
            item_kind = LLMResponseItemKind.REASONING
        elif kind == "message":
            item_kind = LLMResponseItemKind.MESSAGE
        else:
            item_kind = LLMResponseItemKind.UNKNOWN
        committed = self.builder.commit_item(
            item_id=_response_item_id(
                self.builder.message_id,
                index,
                dict(item or self.replay_items.get(index) or {}),
            ),
            item_kind=item_kind,
            tool_block=tool_block,
        )
        if committed is not None:
            updates.append(committed)
        return updates

    def _finalize_tool(self, index: int) -> list[ResponseBlockUpdate]:
        draft = self.tool_drafts.pop(index, None)
        if draft is None:
            return []
        call_id = str(draft.get("call_id") or "").strip()
        if not call_id:
            self.replay_items.pop(index, None)
            return []
        name = str(draft.get("name") or "").strip()
        arguments = "".join(str(value) for value in draft.get("arguments") or []) or "{}"
        return [
            self.builder.append_tool_block(
                call_id=call_id,
                name=name,
                arguments=arguments, label=f"tool {name} arguments",
            )
        ]

    def _finalize_tools(self) -> list[ResponseBlockUpdate]:
        updates: list[ResponseBlockUpdate] = []
        for index in sorted(tuple(self.tool_drafts)):
            updates.extend(self._finalize_tool(index))
        return updates

    def _discard_open_tools(self) -> None:
        for index in tuple(self.tool_drafts):
            self.replay_items.pop(index, None)
        self.tool_drafts.clear()

    def _refresh_replay(self) -> None:
        if self.replay_items:
            output = [self.replay_items[index] for index in sorted(self.replay_items)]
        else:
            output = _semantic_response_items(self.builder.parts)
        if any(_incomplete_response_call(item) for item in output):
            self.builder.replay_source_payload = {"output": output}
            output = [item for item in output if not _incomplete_response_call(item)]
        self.builder.replay_payload = {"output": output}


def _responses_user_content(parts: tuple[Any, ...]) -> list[dict[str, Any]]:
    rendered: list[dict[str, Any]] = []
    for part in parts:
        if isinstance(part, TextPartIR) and part.text:
            rendered.append({"type": "input_text", "text": part.text})
        elif isinstance(part, ImagePartIR):
            rendered.append({"type": "input_image", "image_url": part.source})
    return rendered


def _response_item_id(
    message_id: str,
    index: int,
    item: Mapping[str, Any],
) -> str:
    return str(item.get("id") or item.get("call_id") or f"{message_id}:{index}")


def _semantic_response_items(parts: list[Any]) -> list[dict[str, Any]]:
    items: list[dict[str, Any]] = []
    text = "".join(part.text for part in parts if isinstance(part, TextPartIR))
    if text:
        items.append(
            {
                "type": "message",
                "role": "assistant",
                "content": [{"type": "output_text", "text": text}],
            }
        )
    for part in parts:
        if isinstance(part, ResponseBlock):
            items.append(
                {
                    "type": "function_call",
                    "call_id": part.call_id,
                    "name": part.name,
                    "arguments": (part.arguments if isinstance(part.arguments, str)
                                  else json.dumps(thaw_json(part.arguments), ensure_ascii=False)),
                }
            )
    return items


def _output_index(payload: Mapping[str, Any]) -> int:
    value = payload.get("output_index")
    if type(value) is not int or value < 0:
        raise ShapeDecodeError("Responses stream event requires a non-negative integer output_index")
    return value
