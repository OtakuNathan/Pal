"""Portable LLM service adapter for the isolated text contract."""
from __future__ import annotations

from dataclasses import replace
import json

from pal.llm.contracts import LLMPreflightRequest, LLMService, collect_generation
from pal.llm.conversions import request_ir_from_prompt
from pal.llm.ir import LLMRequestIR, TextPartIR, ThinkingLevel
from pal.shared.isolated_text import IsolatedTextRequest, TextCompletion, TextEndpoint, TextMeasurement


class PortableTextModel:
    def __init__(self, llm: LLMService):
        self._llm = llm

    def capture(self, preferred: str | None = None) -> TextEndpoint:
        facts = self._llm.metadata(preferred_endpoint_id=preferred)
        return TextEndpoint(facts.endpoint_id or preferred or "", facts.max_output_tokens,
                            tuple(facts.thinking_levels), json.dumps(facts.to_payload(), sort_keys=True, ensure_ascii=False))

    def _request(self, value: IsolatedTextRequest) -> LLMRequestIR:
        if self.capture(value.endpoint.endpoint_id) != value.endpoint:
            raise RuntimeError("isolated text endpoint configuration changed during the run")
        request = request_ir_from_prompt(
            messages=[{"role": "system", "content": value.system}, {"role": "user", "content": value.user}],
            max_output_tokens=value.policy.max_output_tokens, temperature=0.0, tools=[], metadata={
                "purpose": value.purpose,
                "preferred_endpoint_id": value.endpoint.endpoint_id,
                "endpoint_fallback_policy": "strict_preferred",
                "timeout_seconds": value.policy.timeout_seconds,
                "stream_wall_timeout_seconds": value.policy.timeout_seconds,
                "max_output_recovery_enabled": False,
            })
        level = ThinkingLevel(value.policy.thinking_level) if value.policy.thinking_level is not None else None
        return replace(request, policy=replace(request.policy, thinking_level=level), logical_scope_id=value.scope)

    async def measure(self, request: IsolatedTextRequest) -> TextMeasurement:
        advice = await self._llm.preflight(LLMPreflightRequest(self._request(request)))
        if str(advice.status) != "ready":
            return TextMeasurement(False, None)
        estimate = advice.breakdown.get("estimated_input_tokens")
        return TextMeasurement(True, int(estimate) if estimate is not None else None)

    async def generate(self, request: IsolatedTextRequest) -> TextCompletion:
        response = (await collect_generation(self._llm.generate(self._request(request)))).response
        reason = str(response.finish_reason)
        diagnostic = ""
        if reason in {"stop", "end_turn"}:
            text = "".join(part.text for part in response.message.parts if isinstance(part, TextPartIR))
        else:
            text = response.text
            if reason != "length":
                diagnostic = json.dumps(dict(response.message.metadata), ensure_ascii=False, default=str)
        return TextCompletion(text, reason, response.usage.input_tokens, response.usage.output_tokens,
                              response.usage.cost, diagnostic)
