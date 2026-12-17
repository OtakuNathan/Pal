"""Model request hooks and compaction policy, bound once per endpoint generation."""
from __future__ import annotations

from dataclasses import dataclass, replace
from typing import Any, Mapping, TYPE_CHECKING

from pal.llm.context_budget import count_payload, counting_shape
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.ir import LLMRequestIR, WireShape
from pal.llm.model_hooks import ModelHook, ModelHookRegistry
from pal.llm.response_hook_contracts import BoundResponseHooks
from pal.llm.response_hooks import ProviderResponseHookRegistry

if TYPE_CHECKING:
    from pal.llm.native_model_service import NativeBindingPolicy, NativeRoutePolicy
    from pal.llm.native_replay_catalogue import ReplayAssemblyFacts

COMPACTION_STRATEGIES = ("auto", "semantic_checkpoint", "openai_responses")
NATIVE_MODELS = frozenset({
    "gpt-6-astra", "gpt-6-luna", "gpt-6-sol", "gpt-6.1-sol", "gpt-6.1-terra",
    "gpt-6.2-astra", "gpt-6.2-sol",
})


@dataclass(frozen=True)
class ModelAdapter(ModelHook):
    """Export as MODEL_ADAPTER from the existing llm/models directory."""


@dataclass(frozen=True)
class BoundModelAdapter:
    spec: LLMEndpointSpec
    hook: ModelHook
    response_hooks: BoundResponseHooks
    compaction_strategy: str
    response_revision: str = "builtin-v1"
    input_counter: WireShape | None = None
    native_route: NativeRoutePolicy | None = None
    native_replay: ReplayAssemblyFacts | None = None
    native_policy: NativeBindingPolicy | None = None

    @property
    def input_count_field(self) -> str:
        return "totalTokens" if self.input_counter == WireShape.GEMINI_INTERACTIONS else "input_tokens"

    def input_count_payload(self, encoded: Mapping[str, Any]) -> dict[str, Any] | None:
        return count_payload(self.input_counter, encoded)

    @property
    def identity(self) -> str:
        return f"model-adapter.v1:{self.hook.revision}:{self.response_revision}:{self.compaction_strategy}"

    def apply(self, request: LLMRequestIR) -> LLMRequestIR:
        return self.hook.apply(request)

    def compact_payload(self, encoded: Mapping[str, Any]) -> dict[str, Any]:
        if self.compaction_strategy != "openai_responses":
            raise ValueError("endpoint uses semantic checkpoint compaction")
        # The standalone API has a separate schema. In particular, instructions
        # here change preserved-reasoning behavior on newer models.
        # Standalone compact rejects configuration_update items. Omit them
        # only from this operation's copy; the installed window restores the
        # latest effort separately and the original L/R is untouched.
        return {"model": self.spec.model_id, "input": [
            item for item in encoded["input"] if item.get("type") != "configuration_update"]}


def supports_native_compaction(spec: LLMEndpointSpec) -> bool:
    return ((spec.model_id in NATIVE_MODELS or spec.capabilities_blob.get("compaction_strategy") == "openai_responses"
             or bool(spec.capabilities_blob.get("native_model")))
            and spec.wire_shape == "openai_response"
            and spec.transport == "http"
            and spec.base_url.rstrip("/") == "https://api.openai.com/v1"
            and spec.auth_kind == "api_key_ref"
            and not spec.capabilities_blob.get("access_profile"))


def bind_model_adapter(
    spec: LLMEndpointSpec, models: ModelHookRegistry | None = None,
    responses: ProviderResponseHookRegistry | None = None, *, native_only: bool = False,
) -> BoundModelAdapter:
    hook = models.hooks.get(spec.model_id) if models is not None else None
    hook = hook or ModelAdapter(spec.model_id)
    if native_only:
        if models is not None and models.hooks:
            raise ValueError("native model identity refuses Python model hooks")
        # The shape/assembly identity is needed before the erased image
        # descriptor is available. No portable route policy runs here.
        strategy = "semantic_checkpoint"
        counter = None
    else:
        strategy = spec.capabilities_blob.get("compaction_strategy", hook.compaction_strategy)
        if strategy not in COMPACTION_STRATEGIES:
            raise ValueError(f"invalid compaction strategy: {strategy}")
        supported = supports_native_compaction(spec)
        if strategy == "auto":
            strategy = "openai_responses" if supported else "semantic_checkpoint"
        if strategy == "openai_responses" and not supported:
            raise ValueError(f"{spec.endpoint_id}: native compaction requires a verified official OpenAI HTTP Responses model")
        counter = counting_shape(spec)
    registry = responses or ProviderResponseHookRegistry.builtin()
    response_hooks = registry.bind(endpoint_id=spec.endpoint_id, provider_id=spec.provider)
    if (image := spec.native_model) is not None:
        if response_hooks.endpoint is not None or response_hooks.provider is not None and response_hooks.native_assembly is None:
            raise ValueError("explicit native model image conflicts with a Python-only response hook")
        response_hooks = replace(response_hooks, provider=None, endpoint=None, native_assembly=image.assembly,
            native_shapes=frozenset({WireShape(spec.wire_shape)}),
            native_omits_unsigned_reasoning="unsigned_reasoning" in image.features,
            native_private_recovery_replay="private_recovery_replay" in image.features)
    return BoundModelAdapter(spec, hook, response_hooks, str(strategy), registry.revision,
                             input_counter=counter)
