from __future__ import annotations

import hashlib
import json
from dataclasses import dataclass, field, replace
from collections.abc import Iterator
from typing import Any, Iterable, Mapping, Protocol, TypeAlias

from pal.llm.ir import (
    LLMRequestIR,
    LLMResponseDeltaKind,
    LLMResponseIR,
    LLMResponseUpdate,
    ThinkingLevel,
    WireShape,
)
from pal.shared.json_values import freeze_json_mapping, thaw_json
from pal.llm.decode_contracts import ShapeDecodeError
from pal.llm.request_capabilities import bind_request_capabilities
from pal.llm.cache_capabilities import PromptCacheCapabilities, bind_prompt_cache_capabilities
from pal.llm.response_blocks import ResponseBlockSnapshot, ResponseBlockUpdate, decode_response_blocks


@dataclass(frozen=True)
class ShapeContext:
    wire_shape: WireShape
    endpoint_id: str
    model_id: str
    provider_id: str = ""
    base_url: str = ""
    capabilities: Mapping[str, Any] = field(default_factory=dict)
    # Explicit boundary context for incremental (tail-only) encodes: True
    # means conversation items precede this batch even though they are not
    # present in ``messages``.  Position-sensitive projections (e.g. the
    # Completion codec promoting a leading developer message to system)
    # must consult this instead of inferring position from an empty list,
    # because encode(prefix + tail) != encode(prefix) + encode(tail).
    has_conversation_prefix: bool = False
    route_origin: str | None = None
    cache_capabilities: PromptCacheCapabilities = field(init=False)
    native_cache_binding: PromptCacheCapabilities | None = field(default=None, kw_only=True, repr=False, compare=False)

    def __post_init__(self) -> None:
        if self.native_cache_binding is not None:
            object.__setattr__(self, "capabilities", freeze_json_mapping(self.capabilities))
            object.__setattr__(self, "cache_capabilities", self.native_cache_binding)
            return
        object.__setattr__(self, "capabilities", bind_request_capabilities(
            self.wire_shape, self.model_id, self.capabilities,
        ))
        object.__setattr__(self, "cache_capabilities", bind_prompt_cache_capabilities(
            wire_shape=self.wire_shape, provider_id=self.provider_id, model_id=self.model_id,
            base_url=self.base_url, capabilities=self.capabilities,
        ))


JSONPathPart: TypeAlias = str | int


@dataclass(frozen=True)
class EncodedMessageSpan:
    message_id: str
    cache_targets: tuple[tuple[JSONPathPart, ...], ...] = ()
    cache_prefix_fingerprint: str = ""
    estimated_cache_prefix_tokens: int = 0
    wire_item_paths: tuple[tuple[JSONPathPart, ...], ...] = ()
    continuity_target: tuple[JSONPathPart, ...] = ()


@dataclass(frozen=True)
class EncodedRequest:
    payload: Mapping[str, Any]
    message_spans: tuple[EncodedMessageSpan, ...] = ()
    extra_body: Mapping[str, Any] = field(default_factory=dict)
    applied_cache_breakpoint_message_ids: tuple[str, ...] = ()
    # Local route evidence, never serialized into the provider payload.
    instructions_are_suffix: bool = False


def apply_request_root_instructions(encoded: EncodedRequest, context: ShapeContext,
                                    instructions: str) -> EncodedRequest:
    """Apply ordinary Messages/Chat system guidance to this wire request only.

    The same operation is used by cold and assembled encodes. It never
    manufactures a durable history record or claims cache-independent scope.
    """
    if not instructions:
        return encoded
    from pal.llm.cache_capabilities import supports_root_instructions
    if not supports_root_instructions(context.wire_shape, context.capabilities):
        raise ShapeDecodeError("request-scoped root instructions disabled for this endpoint")
    payload = thaw_json(encoded.payload)
    if context.wire_shape == WireShape.ANTHROPIC_MESSAGES:
        system = payload.get("system") or []
        if isinstance(system, str):
            system = [{"type": "text", "text": system}]
        payload["system"] = [*system, {"type": "text", "text": instructions}]
        return replace(encoded, payload=payload)

    messages = payload["messages"]
    head_end = next((i for i, item in enumerate(messages)
                     if item.get("role") not in {"system", "developer"}), len(messages))
    if head_end:
        content = messages[head_end - 1].get("content")
        if isinstance(content, list):
            content.append({"type": "text", "text": instructions})
        else:
            messages[head_end - 1]["content"] = "\n\n".join(filter(None, (content, instructions)))
        return replace(encoded, payload=payload)
    messages.insert(0, {"role": "system", "content": instructions})

    def shift(path: tuple[JSONPathPart, ...]) -> tuple[JSONPathPart, ...]:
        if len(path) >= 2 and path[0] == "messages" and isinstance(path[1], int):
            return (path[0], path[1] + 1, *path[2:])
        return path

    return replace(encoded, payload=payload, message_spans=tuple(
        replace(span, cache_targets=tuple(shift(p) for p in span.cache_targets),
                wire_item_paths=tuple(shift(p) for p in span.wire_item_paths),
                continuity_target=shift(span.continuity_target))
        for span in encoded.message_spans))


def finalize_cache_spans(encoded: EncodedRequest) -> EncodedRequest:
    """Describe the exact provider prefix ending at each span's last target."""

    payload = thaw_json(encoded.payload)
    spans: list[EncodedMessageSpan] = []
    for span in encoded.message_spans:
        paths = span.cache_targets or span.wire_item_paths
        if not paths:
            spans.append(span)
            continue
        prefix = _provider_prefix(payload, paths[-1], instructions_are_suffix=encoded.instructions_are_suffix)
        if prefix is None:
            spans.append(span)
            continue
        serialized = json.dumps(
            prefix,
            ensure_ascii=False,
            separators=(",", ":"),
            sort_keys=True,
        )
        spans.append(
            EncodedMessageSpan(
                message_id=span.message_id,
                cache_targets=span.cache_targets,
                wire_item_paths=span.wire_item_paths,
                continuity_target=span.continuity_target,
                cache_prefix_fingerprint=hashlib.sha256(
                    serialized.encode("utf-8")
                ).hexdigest(),
                estimated_cache_prefix_tokens=max(1, (len(serialized) + 3) // 4),
            )
        )
    return EncodedRequest(
        payload=encoded.payload,
        message_spans=tuple(spans),
        extra_body=encoded.extra_body,
        applied_cache_breakpoint_message_ids=(
            encoded.applied_cache_breakpoint_message_ids
        ),
        instructions_are_suffix=encoded.instructions_are_suffix,
    )


def _provider_prefix(
    payload: dict[str, Any],
    path: tuple[JSONPathPart, ...],
    *, instructions_are_suffix: bool = False,
) -> dict[str, Any] | None:
    if len(path) < 2 or path[0] not in {"input", "messages", "system"}:
        return None
    root = str(path[0])
    try:
        root_index = int(path[1])
    except (TypeError, ValueError):
        return None
    sequence = payload.get(root)
    if not isinstance(sequence, list) or not (0 <= root_index < len(sequence)):
        return None

    # Output budget and sampling settings do not change the rendered input
    # prefix. Cache policy/routing fields are injected after this description.
    prefix = {
        key: (None if key == root else thaw_json(value))
        for key, value in payload.items()
        if key not in {"max_tokens", "max_output_tokens", "temperature"}
    }
    if root == "input" and instructions_are_suffix:
        prefix.pop("instructions", None)
    prefix_sequence = thaw_json(sequence[: root_index + 1])
    if len(path) >= 4 and path[2] in {"content", "output"}:
        try:
            content_index = int(path[3])
            item = prefix_sequence[-1]
            content_key = str(path[2])
            content = item.get(content_key) if isinstance(item, dict) else None
            if not isinstance(content, list) or not (
                0 <= content_index < len(content)
            ):
                return None
            item[content_key] = content[: content_index + 1]
        except (TypeError, ValueError):
            return None
    prefix[root] = prefix_sequence
    if root == "system":
        prefix.pop("messages", None)
    return prefix


@dataclass(frozen=True)
class _JSONFrame:
    """Private transport-to-codec frame; never crosses the codec boundary."""

    sequence: int
    payload: Mapping[str, Any]

    def __post_init__(self) -> None:
        if self.sequence < 0:
            raise ValueError("JSON frame sequence must be non-negative")
        if not isinstance(self.payload, Mapping):
            raise TypeError("JSON frame payload must be an object")
        object.__setattr__(self, "payload", freeze_json_mapping(self.payload))


class _ShapeDecoder(Protocol):
    def feed(self, frame: _JSONFrame) -> tuple[ResponseBlockUpdate, ...]:
        ...

    def finish(self) -> ResponseBlockSnapshot:
        ...


class ShapeCodec(Protocol):
    wire_shape: WireShape

    def encode(self, request: LLMRequestIR, context: ShapeContext) -> EncodedRequest:
        ...

    def prepare_keepalive(self, encoded: EncodedRequest, context: ShapeContext) -> EncodedRequest | None:
        ...

    def decode(
        self,
        frames: Iterable[_JSONFrame],
        context: ShapeContext,
    ) -> Iterator[LLMResponseUpdate]:
        ...

    def split(
        self, frames: Iterable[_JSONFrame], context: ShapeContext,
    ) -> Iterator[ResponseBlockUpdate]:
        ...


def request_parameter_supported(
    context: ShapeContext,
    parameter: str,
    *,
    thinking_level: ThinkingLevel | None = None,
) -> bool:
    """Return whether an endpoint accepts one optional generation parameter."""

    normalized = str(parameter or "").strip().lower()
    if not normalized:
        return False
    if normalized in {"temperature", "top_p", "top_logprobs", "logprobs"}:
        sampling_policy = context.capabilities.get("sampling_policy")
        if sampling_policy == "unsupported":
            return False
        if sampling_policy == "requires_no_reasoning" and thinking_level != ThinkingLevel.OFF:
            return False
    return request_parameter_declared(context, normalized)


def request_parameter_declared(context: ShapeContext, parameter: str) -> bool:
    """Endpoint declaration only; model sampling semantics belong to the codec."""
    normalized = parameter.strip().lower()
    if not normalized:
        return False
    explicit = context.capabilities.get(f"supports_{normalized}")
    if isinstance(explicit, bool):
        return explicit
    unsupported = context.capabilities.get("unsupported_request_parameters", ())
    if isinstance(unsupported, str):
        unsupported = (unsupported,)
    if not isinstance(unsupported, (list, tuple, set, frozenset)):
        return True
    return normalized not in {
        str(item or "").strip().lower()
        for item in unsupported
        if str(item or "").strip()
    }


def openai_reasoning_effort(context: ShapeContext, level: ThinkingLevel | None) -> str | None:
    if level == ThinkingLevel.OFF:
        # Omitting effort uses the server default, which can enable reasoning.
        if context.capabilities.get("sampling_policy") == "requires_no_reasoning":
            return "none"
        return None
    return level.value if level is not None else None


class ShapeCodecBase:
    """Internal iterator codec shared by single-shot and streaming transports."""

    def prepare_keepalive(self, encoded: EncodedRequest, context: ShapeContext) -> EncodedRequest | None:
        return None

    def _new_decoder(self, context: ShapeContext) -> _ShapeDecoder:
        raise NotImplementedError

    def decode(
        self,
        frames: Iterable[_JSONFrame],
        context: ShapeContext,
    ) -> Iterator[LLMResponseUpdate]:
        yield from decode_response_blocks(self.split(frames, context))

    def split(
        self, frames: Iterable[_JSONFrame], context: ShapeContext,
    ) -> Iterator[ResponseBlockUpdate]:
        decoder = self._new_decoder(context)
        terminal_seen = False
        last_response: ResponseBlockSnapshot | None = None
        for frame in frames:
            for update in decoder.feed(frame):
                if update.delta_kind == LLMResponseDeltaKind.STATE:
                    terminal_seen = True
                last_response = update.response
                yield update
        final = decoder.finish()
        if not terminal_seen or last_response != final:
            yield ResponseBlockUpdate(final, delta_kind=LLMResponseDeltaKind.STATE)
