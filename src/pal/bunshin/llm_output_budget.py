from __future__ import annotations

from typing import Any

from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.models import LLMEndpointModel
from pal.bunshin.numeric_values import _optional_positive_int


def with_role_output_budget(endpoint: LLMEndpointModel | LLMEndpointSpec, value: Any) -> LLMEndpointModel | LLMEndpointSpec:
    """Project the bound role's budget without changing the resident endpoint."""
    budget = _optional_positive_int(value)
    if budget is None:
        return endpoint
    payload = LLMEndpointSpec.from_value(endpoint).to_payload()
    context_window = payload.get("context_window")
    payload["max_output_tokens"] = min(budget, context_window) if context_window else budget
    spec = LLMEndpointSpec.from_value(payload)
    return spec if isinstance(endpoint, LLMEndpointSpec) else LLMEndpointModel(**spec.to_payload())
