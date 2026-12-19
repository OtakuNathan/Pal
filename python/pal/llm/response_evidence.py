"""Observe provider identity, usage and response diagnostics before decoding."""
from __future__ import annotations

from dataclasses import dataclass, field
import math
from typing import Any, Mapping

from pal.llm.ir import LLMUsageIR, WireShape
from pal.llm.usage_normalization import merge_usage, usage_from_mapping
from pal.shared.json_values import freeze_json_mapping, thaw_json
from pal.llm.transport_contracts import LLMTransportError


@dataclass(frozen=True, slots=True)
class NativeInputTransformation:
    id: str | None = None
    action: str | None = None
    reason: str | None = None
    type: str | None = None

    def as_fields(self) -> dict[str, str]:
        return {key: value for key, value in (("id", self.id), ("action", self.action),
                ("reason", self.reason), ("type", self.type)) if value is not None}


@dataclass(frozen=True, slots=True)
class NativeProviderEvidence:
    reasoning_context: str | None = None
    input_transformations: tuple[NativeInputTransformation, ...] | None = None
    output_reasoning_ids: tuple[str, ...] | None = None
    prompt_cache_diagnostics: Mapping[str, Any] | None = None
    provider_generation_id: str | None = None
    returned_model: str | None = None
    actual_provider: str | None = None
    service_tier: str | None = None
    usage: LLMUsageIR | None = None

    @classmethod
    def read(cls, value: Any) -> NativeProviderEvidence:
        def invalid() -> LLMTransportError:
            return LLMTransportError("invalid native provider evidence receipt")
        if not isinstance(value, dict) or not set(value) <= {"reasoning_context", "input_transformations",
                "output_reasoning_ids", "prompt_cache_diagnostics", "provider_generation_id", "returned_model",
                "actual_provider", "service_tier", "usage"}:
            raise invalid()
        context = value.get("reasoning_context")
        transformations = value.get("input_transformations")
        ids = value.get("output_reasoning_ids")
        diagnostics = value.get("prompt_cache_diagnostics")
        if "reasoning_context" in value and (not isinstance(context, str) or not context.strip()):
            raise invalid()
        if "input_transformations" in value and (not isinstance(transformations, list) or any(
                not isinstance(item, dict) or not set(item) <= {"id", "action", "reason", "type"}
                or not all(isinstance(field, str) for field in item.values()) for item in transformations)):
            raise invalid()
        if "output_reasoning_ids" in value and (not isinstance(ids, list) or not all(isinstance(item, str) for item in ids)):
            raise invalid()
        if "prompt_cache_diagnostics" in value and (not isinstance(diagnostics, dict) or not set(diagnostics) <= {
                "type", "reason", "comparison_response_id", "comparison_reusable_tokens", "cache_missed_tokens"}
                or any(key in diagnostics and (type(diagnostics[key]) is not int or diagnostics[key] < 0)
                       for key in ("comparison_reusable_tokens", "cache_missed_tokens"))):
            raise invalid()
        identity = (value.get("provider_generation_id"), value.get("returned_model"),
                    value.get("actual_provider"), value.get("service_tier"))
        if any(item is not None and (not isinstance(item, str) or not item.strip()) for item in identity):
            raise invalid()
        usage = cls._read_usage(value["usage"]) if "usage" in value else None
        return cls(context, None if transformations is None else tuple(NativeInputTransformation(**item) for item in transformations),
                   None if ids is None else tuple(ids), None if diagnostics is None else freeze_json_mapping(diagnostics),
                   *identity, usage)

    @staticmethod
    def _read_usage(value: Any) -> LLMUsageIR:
        counts = ("input_tokens", "uncached_input_tokens", "cached_input_tokens", "cache_write_input_tokens", "output_tokens", "reasoning_tokens")
        flags = ("reasoning_tokens_reported", "reported", "final")
        fields = {"input_tokens", "output_tokens", "cached_input_tokens", "cache_write_input_tokens", "reasoning_tokens", "cost"}
        if (not isinstance(value, dict) or set(value) != set(counts) | set(flags) | {"cost", "usage_anomaly", "reported_fields",
                    "raw_counters", "raw_input_tokens", "input_accounting"}
                or any(type(value[key]) is not int or value[key] < 0 for key in counts)
                or any(type(value[key]) is not bool for key in flags)
                or type(value["cost"]) not in (int, float) or not math.isfinite(value["cost"]) or value["cost"] < 0
                or not isinstance(value["usage_anomaly"], str) or value["input_accounting"] not in ("inclusive_cache", "exclusive_cache")
                or not isinstance(value["reported_fields"], list) or not all(isinstance(key, str) and key in fields for key in value["reported_fields"])
                or type(value["raw_input_tokens"]) is not int or value["raw_input_tokens"] < 0
                or not isinstance(value["raw_counters"], list) or any(not isinstance(item, list) or len(item) != 2
                    or not isinstance(item[0], str) or type(item[1]) not in (int, float) or not math.isfinite(item[1]) for item in value["raw_counters"])):
            raise LLMTransportError("invalid native provider usage receipt")
        return LLMUsageIR(**value)


@dataclass
class WireResponseEvidence:
    wire_shape: WireShape
    usage: LLMUsageIR = field(default_factory=LLMUsageIR)
    provider_generation_id: str = ""
    returned_model: str = ""
    actual_provider: str = ""
    service_tier: str = ""
    reasoning_context: str = ""
    prompt_cache_diagnostics: dict[str, Any] = field(default_factory=dict)
    # None is unreported, not evidence that all reasoning was retained.
    input_transformations: list[dict[str, str]] | None = None
    output_reasoning_ids: tuple[str, ...] = ()
    last_sequence: int = -1
    last_provider_sequence: int = -1
    _anthropic_usage_tier_reported: bool = False

    def observe_native(self, facts: NativeProviderEvidence) -> None:
        if (self.wire_shape not in {WireShape.OPENAI_RESPONSE, WireShape.OPENAI_COMPLETION, WireShape.ANTHROPIC_MESSAGES, WireShape.GEMINI_INTERACTIONS}
                or self.wire_shape is not WireShape.OPENAI_RESPONSE and (facts.reasoning_context is not None
                    or facts.input_transformations is not None or facts.output_reasoning_ids is not None)):
            raise LLMTransportError("native provider evidence has incorrect wire shape")
        if facts.usage is not None:
            accounting = "exclusive_cache" if self.wire_shape is WireShape.ANTHROPIC_MESSAGES else "inclusive_cache"
            if facts.usage.input_accounting != accounting:
                raise LLMTransportError("native provider usage has incorrect accounting convention")
        if facts.reasoning_context is not None:
            self.reasoning_context = facts.reasoning_context
        if facts.input_transformations is not None:
            self.input_transformations = [item.as_fields() for item in facts.input_transformations]
        if facts.output_reasoning_ids is not None:
            self.output_reasoning_ids = facts.output_reasoning_ids
        if facts.prompt_cache_diagnostics is not None:
            self.prompt_cache_diagnostics = thaw_json(facts.prompt_cache_diagnostics)
        if facts.provider_generation_id is not None:
            self.provider_generation_id = facts.provider_generation_id
        if facts.returned_model is not None:
            self.returned_model = facts.returned_model
        if facts.actual_provider is not None:
            self.actual_provider = facts.actual_provider
        if facts.service_tier is not None:
            self.service_tier = facts.service_tier
        if facts.usage is not None:
            self.usage = facts.usage

    def observe(self, frame: Any) -> None:
        if frame.sequence <= self.last_sequence:
            return
        self.last_sequence = frame.sequence
        payload = frame.payload
        gemini = self.wire_shape == WireShape.GEMINI_INTERACTIONS
        event = str(payload.get("event_type" if gemini else "type") or "")
        provider_sequence = payload.get("sequence_number")
        if isinstance(provider_sequence, int):
            if provider_sequence <= self.last_provider_sequence:
                return
            self.last_provider_sequence = provider_sequence
        nested = payload.get("response", payload.get("message"))
        if gemini:
            nested = payload.get("interaction")
        objects = [nested, payload] if isinstance(nested, Mapping) else [payload]
        final = event in {"response.completed", "response.failed", "response.incomplete", "message_delta", "message_stop"}
        final = final or (gemini and (event == "interaction.completed" or "steps" in payload))
        choices = payload.get("choices")
        complete_chat = isinstance(choices, (list, tuple)) and (
            not choices or any(isinstance(c, Mapping) and ("message" in c or c.get("finish_reason")) for c in choices)
        )
        final = final or (self.wire_shape == WireShape.ANTHROPIC_MESSAGES and event == "message" and "content" in payload)
        final = final or bool(not event and ("output" in payload or "content" in payload or complete_chat))
        for source in objects:
            if self.wire_shape == WireShape.OPENAI_RESPONSE:
                reasoning = source.get("reasoning")
                mode = reasoning.get("context") if isinstance(reasoning, Mapping) else None
                if isinstance(mode, str) and mode.strip():
                    self.reasoning_context = mode.strip()
                transformations = source.get("input_transformations")
                # A created/in-progress response may already report removals.
                # Preserve positive evidence, but an initial empty array is
                # not a terminal assertion that no items were removed.
                if isinstance(transformations, (list, tuple)) and (final or transformations):
                    self.input_transformations = [
                        {key: item[key] for key in ("id", "action", "reason", "type")
                         if isinstance(item.get(key), str)}
                        for item in transformations if isinstance(item, Mapping)
                    ]
                output = source.get("output")
                if final and isinstance(output, (list, tuple)):
                    self.output_reasoning_ids = tuple(
                        item["id"] for item in output if isinstance(item, Mapping)
                        and item.get("type") == "reasoning" and isinstance(item.get("id"), str)
                    )
            diagnostics = source.get("prompt_cache_diagnostics")
            if isinstance(diagnostics, Mapping):
                # Best-effort request diagnostics, never a per-marker receipt.
                self.prompt_cache_diagnostics = {k: thaw_json(diagnostics[k]) for k in
                    ("type", "reason", "comparison_response_id") if k in diagnostics}
                if self.wire_shape is WireShape.OPENAI_RESPONSE:
                    for key in ("comparison_reusable_tokens", "cache_missed_tokens"):
                        count = diagnostics.get(key)
                        if type(count) is int and 0 <= count <= 2**64 - 1:
                            self.prompt_cache_diagnostics[key] = count
            identity_object = source is nested or any(k in source for k in ("output", "content", "choices", "steps"))
            if identity_object:
                for wire_key, attr in (("id", "provider_generation_id"), ("model", "returned_model"),
                                       ("provider", "actual_provider"), ("service_tier", "service_tier")):
                    if wire_key == "service_tier" and self._anthropic_usage_tier_reported:
                        continue
                    value = source.get(wire_key)
                    if isinstance(value, str) and value.strip():
                        setattr(self, attr, value.strip())
            usage = source.get("usage")
            if isinstance(usage, Mapping):
                if self.wire_shape == WireShape.ANTHROPIC_MESSAGES:
                    tier = usage.get("service_tier")
                    if isinstance(tier, str) and tier.strip():
                        self.service_tier = tier.strip()
                        self._anthropic_usage_tier_reported = True
                accounting = "exclusive_cache" if self.wire_shape == WireShape.ANTHROPIC_MESSAGES else "inclusive_cache"
                self.usage = merge_usage(self.usage, usage_from_mapping(
                    usage, input_accounting=accounting, final=final,
                ))
