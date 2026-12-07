from __future__ import annotations

from collections import Counter

from pal.execution.tool_facade import ToolGuidance
from pal.execution.tool_semantics import INDIRECT_LOCAL_READ

from dataclasses import dataclass
from typing import TYPE_CHECKING, Any

from pal.control.presentation import markdown_status_block, markdown_status_field
from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION, ModuleHandle
from pal.llm.models import LLMEndpointModel
from pal.llm.contracts import LLM_RUNTIME
from pal.llm.runtime import LLMRuntime, LLMModelCatalogueSnapshot
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.native_model_service import NativeEndpointPresentation
from pal.shared import (
    INTROSPECTION_NAMESPACE,
    IntrospectionCall,
    IntrospectionResult,
    RuntimeStatus,
    capability_action,
    capability_node,
)
from pal.shared.result_rendering import render_titled_structured_for_llm
from pal.shared.inspection import inspection_snapshot

if TYPE_CHECKING:
    from pal.core.main_context import MainContext
    from pal.memory.contracts import MemoryServicePort
    from pal.shared.ports import ServiceRef


@dataclass(frozen=True)
class LLMModelListItem:
    model_id: str
    endpoint_id: str
    display_name: str | None
    provider: str
    wire_shape: str
    priority: int
    supports_vision: bool | None = None
    supports_tools: bool | None = None
    context_window: int | None = None
    transport: str = "http"


@dataclass(frozen=True)
class LLMModelSnapshot:
    model_id: str
    endpoint_id: str
    display_name: str | None
    provider: str
    wire_shape: str
    context_window: int | None
    max_output_tokens: int | None
    thinking_levels: tuple[str, ...]
    default_thinking_level: str
    supports_tools: bool
    supports_streaming: bool
    supports_vision: bool
    priority: int
    enabled: bool
    transport: str = "http"


@dataclass(frozen=True)
class LLMActiveModelSnapshot:
    has_active_model: bool
    active_endpoint_id: str | None
    model_id: str | None
    endpoint_id: str | None
    display_name: str | None
    provider: str | None
    wire_shape: str | None
    context_window: int | None
    max_output_tokens: int | None
    thinking_levels: tuple[str, ...]
    default_thinking_level: str | None
    supports_tools: bool | None
    supports_streaming: bool | None
    supports_vision: bool | None
    priority: int | None
    enabled: bool | None
    transport: str | None = None


@dataclass(frozen=True)
class LLMThinkLevelSnapshot:
    endpoint_id: str | None
    persisted_think_level: str | None
    effective_think_level: str | None
    available_levels: tuple[str, ...]


@capability_node(
    namespace=INTROSPECTION_NAMESPACE,
    scope="module",
    kind="module",
    source="builtin:llm",
    target_kind="module",
)
@dataclass
class LLMIntrospectionProvider:
    runtime: LLMRuntime
    module_id: str = "llm"
    memory: ServiceRef[MemoryServicePort] | None = None

    def _thinking_snapshot(self) -> dict[str, Any]:
        status = self.runtime.thinking_status()
        memory = self.memory.optional if self.memory is not None else None
        if memory is not None and status.get("endpoint_id"):
            from pal.memory.effort_pin import history_effort_pin, pinned_think_levels
            facts = self.runtime.metadata().to_payload()
            pin = history_effort_pin(memory, facts)
            if pin is not None:
                root = pinned_think_levels(memory, facts, {}).get(status["endpoint_id"])
                return {**status, "requested": status.get("current"), "applied": pin["effective"],
                        "root_effort": root, "pending": status.get("current") != pin["effective"]}
        return status

    def iter_endpoints(self) -> list[LLMEndpointModel | LLMEndpointSpec | NativeEndpointPresentation]:
        return list(self.runtime.catalogue_snapshot().endpoints)

    @capability_action(
        namespace=INTROSPECTION_NAMESPACE,
        scope="module",
        action_name="inspect",
        guidance=ToolGuidance(
            search_domain="llm",
            search_domain_description="Inspect model endpoints, active settings, token usage and cost.",
            search_intents=('view current model and endpoint', 'list available model connections',
                            'inspect endpoint model capabilities and limits', 'check active model token usage',
                            '查看当前模型和所有端点'),
            search_objects=('model', 'models', 'endpoint', 'endpoints', 'connection', 'connections',
                            'token', 'tokens', 'usage', 'cost', 'cache', 'level', 'levels'),
            search_terms=('list', 'status', 'state', 'current', 'active', 'selected', 'show', 'get',
                          'check', 'info', 'information', 'metadata', 'thinking', 'reasoning', 'effort',
                          'details', 'capabilities', 'context', 'window', 'limit', 'limits', 'health'),
            purpose="Inspect the LLM runtime and all loaded enabled endpoints, their capabilities, limits, current thinking and process usage in one call. The selected endpoint is labelled (active).",
            use_when="Checking the current model, listing endpoints, or diagnosing model capabilities and token/cost/cache accounting. Takes no arguments and always returns the same snapshot. Statistics cover the resident process, not the current turn or account balance.",
            do_not_use_when="Switching endpoints or changing thinking settings; selection is user-controlled through /model. This passive snapshot does not probe endpoint connectivity.",
            failure_next_steps="An empty endpoint list means none are loaded and enabled, not that configuration files are absent. Missing selection or usage is reported explicitly; unavailable accounting is not a zero-cost measurement. Use the official LLM CLI for configuration inspection and repairs.",
        ),
        execution=INDIRECT_LOCAL_READ,
        aliases=("inspect_llm",),
    )
    def inspect(self, call: IntrospectionCall) -> IntrospectionResult:
        _ = call
        catalogue = self.runtime.catalogue_snapshot()
        endpoints = catalogue.endpoints
        active_id = catalogue.effective
        payload = inspection_snapshot({
            "configured_active_endpoint_id": catalogue.selected,
            "effective_primary_endpoint_id": active_id,
            "endpoint_count": len(endpoints),
            "endpoints": [
                {**_model_snapshot(endpoint).__dict__,
                 "label": endpoint.endpoint_id + (" (active)" if endpoint.endpoint_id == active_id else "")}
                for endpoint in endpoints
            ],
        }, sections={
            "thinking": lambda: {
                key: value for key, value in self._thinking_snapshot().items()
                if key in {"available", "current", "requested", "applied", "root_effort", "pending"}
            },
            "usage": lambda: llm_status_payload(self, catalogue=catalogue)["usage"],
        })
        usage = payload["usage"]
        if usage.get("status") == "unavailable":
            for endpoint in payload["endpoints"]:
                endpoint["usage"] = {"scope": "resident_process", "status": "unavailable",
                                     "reason": "usage_source_unavailable"}
        else:
            by_endpoint = {row["endpoint_id"]: row for row in usage.get("by_endpoint", ())}
            for endpoint in payload["endpoints"]:
                row = by_endpoint.get(endpoint["endpoint_id"])
                endpoint["usage"] = _usage_summary(row) if row is not None else {
                    "scope": "resident_process", "status": "not_recorded", "reason": "no_recorded_usage",
                }
            payload["usage"] = _usage_summary(usage)
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="llm runtime snapshot",
            structured=payload,
            llm_text=render_titled_structured_for_llm("LLM runtime", payload),
        )

    def list_endpoints(self, call: IntrospectionCall) -> IntrospectionResult:
        _ = call
        payload = [
            {
                **LLMModelListItem(
                model_id=endpoint.model_id,
                endpoint_id=endpoint.endpoint_id,
                display_name=getattr(endpoint, "display_name", None),
                provider=endpoint.provider,
                wire_shape=str(getattr(endpoint, "wire_shape", "") or ""),
                transport=getattr(endpoint, "transport", "http"),
                priority=int(getattr(endpoint, "priority", 0) or 0),
                supports_vision=getattr(endpoint, "supports_vision", None),
                supports_tools=getattr(endpoint, "supports_tools", None),
                context_window=getattr(endpoint, "context_window", None),
                ).__dict__,
                "name": endpoint.endpoint_id,
            }
            for endpoint in self.iter_endpoints()
        ]
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="llm models",
            structured={"items": payload},
            llm_text=render_titled_structured_for_llm("LLM models", {"items": payload}),
        )

    def active(self, call: IntrospectionCall) -> IntrospectionResult:
        _ = call
        catalogue = self.runtime.catalogue_snapshot()
        snapshot = inspect_llm(self, catalogue=catalogue)
        payload = inspection_snapshot({**snapshot.__dict__,
            "configured_active_endpoint_id": catalogue.selected,
            "effective_primary_endpoint_id": snapshot.endpoint_id,
        }, sections={
            "thinking": lambda: self.runtime.thinking_status(),
            "usage": lambda: {key: value for key, value in llm_status_payload(self, catalogue=catalogue)["usage"].items() if key != "by_endpoint"},
        })
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="llm active model",
            structured=payload,
            llm_text=render_titled_structured_for_llm("LLM runtime", payload),
        )

    def show_model(self, call: IntrospectionCall) -> IntrospectionResult:
        endpoint_id = str(call.args.get("name") or "").strip()
        if not endpoint_id:
            return IntrospectionResult(
                status=RuntimeStatus.INVALID,
                text="name is required",
                llm_text="name is required",
            )
        catalogue = self.runtime.catalogue_snapshot()
        endpoint = catalogue.endpoint(endpoint_id)
        if endpoint is None:
            return IntrospectionResult(
                status=RuntimeStatus.NOT_FOUND,
                text="llm endpoint not found",
                structured={"endpoint_id": endpoint_id},
                llm_text="llm endpoint not found",
            )
        snapshot = _model_snapshot(endpoint)
        def endpoint_usage():
            rows = llm_status_payload(self, catalogue=catalogue)["usage"].get("by_endpoint", ())
            return next(({"scope": "resident_process", **row} for row in rows if row.get("endpoint_id") == endpoint_id),
                        {"scope": "resident_process", "status": "not_recorded", "reason": "no_recorded_usage"})
        payload = inspection_snapshot({**snapshot.__dict__,
            "configured_active": endpoint_id == catalogue.selected,
            "active": endpoint_id == catalogue.effective}, sections={"usage": endpoint_usage})
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="llm model metadata",
            structured=payload,
            llm_text=render_titled_structured_for_llm("LLM endpoint", payload),
        )

    def think_level(self, call: IntrospectionCall) -> IntrospectionResult:
        _ = call
        status = self._thinking_snapshot()
        endpoint_id = str(status.get("endpoint_id") or "").strip() or None
        snapshot = LLMThinkLevelSnapshot(
            endpoint_id=endpoint_id,
            persisted_think_level=(
                self.runtime.settings_repository.get_think_level(endpoint_id)
                if endpoint_id is not None
                else None
            ),
            effective_think_level=str(status.get("applied", status.get("current")) or "").strip() or None,
            available_levels=tuple(
                str(choice.get("id") or "")
                for choice in status.get("choices") or []
                if str(choice.get("id") or "").strip()
            ),
        )
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="llm think level",
            structured=snapshot.__dict__,
            llm_text=render_titled_structured_for_llm("LLM think level", snapshot.__dict__),
        )

    def usage(self, call: IntrospectionCall) -> IntrospectionResult:
        payload = llm_status_payload(self)
        endpoint_id = call.args.get("endpoint_id")
        usage = payload["usage"]
        if endpoint_id is not None:
            usage = next((row for row in usage.get("by_endpoint", ())
                          if row.get("endpoint_id") == endpoint_id), None)
            if usage is None:
                return IntrospectionResult(status=RuntimeStatus.NOT_FOUND,
                    text="No usage recorded for this endpoint in the current process.",
                    llm_text="No usage recorded for this endpoint in the current process. Check its ID with inspect_llm; this is not a zero-cost measurement.",
                    structured={"endpoint_id": endpoint_id, "scope": "resident_process", "reason": "no_recorded_usage"})
            usage = {"scope": "resident_process", **usage}
        if call.args.get("view", "summary") == "summary":
            keys = ("scope", "endpoint_id", "model_id", "request_count", "failed_request_count",
                    "input_tokens", "cached_input_tokens", "cache_write_input_tokens", "output_tokens",
                    "cost", "cost_complete", "cost_unknown_attempt_count", "usage_reporting_rate",
                    "reported", "token_cache_ratio", "cache_partition_unknown_attempt_count", "usage_anomaly")
            usage = {key: usage[key] for key in keys if key in usage}
            usage.setdefault("cost_complete", False)
            payload = {"active_endpoint_id": payload["active_model"].get("active_endpoint_id"), "usage": usage}
        else:
            payload = {**payload, "usage": usage}
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="llm usage status",
            structured=payload,
            llm_text=render_titled_structured_for_llm("LLM usage status", payload),
        )

    def handle_status_control_action(self, action: Any) -> dict[str, Any]:
        _ = action
        payload = llm_status_payload(self)
        return {
            "message": render_llm_status(payload),
            "usage": payload["usage"],
            "active_model": payload["active_model"],
        }



def _usage_summary(usage: dict[str, Any]) -> dict[str, Any]:
    """Project process accounting without request internals or cache policy state."""
    keys = (
        "scope", "started_at", "request_count", "successful_request_count", "failed_request_count",
        "input_tokens", "cached_input_tokens", "cache_write_input_tokens", "output_tokens", "reasoning_tokens",
        "cost", "cost_complete", "cost_unknown_attempt_count", "usage_reporting_rate", "reported",
        "token_cache_ratio", "cache_partition_unknown_attempt_count", "usage_anomaly",
    )
    result = {key: usage[key] for key in keys if key in usage}
    result.setdefault("scope", "resident_process")
    result.setdefault("cost_complete", False)
    return result


def _model_snapshot(endpoint: LLMEndpointModel | LLMEndpointSpec | NativeEndpointPresentation) -> LLMModelSnapshot:
    return LLMModelSnapshot(
        model_id=endpoint.model_id,
        endpoint_id=endpoint.endpoint_id,
        display_name=getattr(endpoint, "display_name", None),
        provider=endpoint.provider,
        wire_shape=str(getattr(endpoint, "wire_shape", "") or ""),
        transport=getattr(endpoint, "transport", "http"),
        context_window=getattr(endpoint, "context_window", None),
        max_output_tokens=getattr(endpoint, "max_output_tokens", None),
        thinking_levels=tuple(str(item) for item in (getattr(endpoint, "thinking_levels_blob", None) or ())),
        default_thinking_level=str(getattr(endpoint, "default_thinking_level", "") or "off"),
        supports_tools=bool(getattr(endpoint, "supports_tools", False)),
        supports_streaming=bool(getattr(endpoint, "supports_streaming", False)),
        supports_vision=bool(getattr(endpoint, "supports_vision", False)),
        priority=int(getattr(endpoint, "priority", 0) or 0),
        enabled=bool(getattr(endpoint, "enabled", True)),
    )


def inspect_llm(provider: LLMIntrospectionProvider, *, catalogue: LLMModelCatalogueSnapshot | None = None) -> LLMActiveModelSnapshot:
    if catalogue is None:
        catalogue = provider.runtime.catalogue_snapshot()
    active = catalogue.endpoint(catalogue.effective)
    if active is None:
        return LLMActiveModelSnapshot(
            has_active_model=False,
            active_endpoint_id=catalogue.selected,
            model_id=None,
            endpoint_id=None,
            display_name=None,
            provider=None,
            wire_shape=None,
            context_window=None,
            max_output_tokens=None,
            thinking_levels=(),
            default_thinking_level=None,
            supports_tools=None,
            supports_streaming=None,
            supports_vision=None,
            priority=None,
            enabled=None,
        )
    snapshot = _model_snapshot(active)
    return LLMActiveModelSnapshot(
        has_active_model=True,
        active_endpoint_id=active.endpoint_id,
        model_id=active.model_id,
        endpoint_id=snapshot.endpoint_id,
        display_name=snapshot.display_name,
        provider=active.provider,
        wire_shape=snapshot.wire_shape,
        transport=snapshot.transport,
        context_window=snapshot.context_window,
        max_output_tokens=snapshot.max_output_tokens,
        thinking_levels=snapshot.thinking_levels,
        default_thinking_level=snapshot.default_thinking_level,
        supports_tools=snapshot.supports_tools,
        supports_streaming=snapshot.supports_streaming,
        supports_vision=snapshot.supports_vision,
        priority=snapshot.priority,
        enabled=snapshot.enabled,
    )


def llm_status_payload(provider: LLMIntrospectionProvider, *, catalogue: LLMModelCatalogueSnapshot | None = None) -> dict[str, Any]:
    active = inspect_llm(provider, catalogue=catalogue).__dict__
    snapshot = getattr(provider.runtime, "usage_snapshot", None)
    usage = snapshot() if callable(snapshot) else {
        "scope": "resident_process",
        "request_count": 0,
        "successful_request_count": 0,
        "failed_request_count": 0,
        "provider_request_count": 0,
        "provider_response_count": 0,
        "failed_attempt_count": 0,
        "usage_reported_request_count": 0,
        "usage_reporting_rate": 0.0,
        "reasoning_usage_reported_request_count": 0,
        "reasoning_usage_reporting_rate": 0.0,
        "input_tokens": 0,
        "uncached_input_tokens": 0,
        "cached_input_tokens": 0,
        "cache_write_input_tokens": 0,
        "output_tokens": 0,
        "reasoning_tokens": 0,
        "latest_input_tokens": 0,
        "latest_output_tokens": 0,
        "latest_reasoning_tokens": 0,
        "latest_reasoning_tokens_reported": False,
        "latest_usage_reported": False,
        "latest_provider_response_count": 0,
        "cost": 0.0,
        "reported": False,
        "cache_hit_rate": 0.0,
        "by_endpoint": [],
    }
    return {"active_model": active, "usage": dict(usage)}


def render_llm_status(payload: dict[str, Any]) -> str:
    active = dict(payload.get("active_model") or {})
    usage = dict(payload.get("usage") or {})
    endpoint_id = str(active.get("endpoint_id") or active.get("active_endpoint_id") or "-")
    model_id = str(active.get("model_id") or "-")
    token_cache_ratio = max(0.0, float(usage.get("token_cache_ratio") or usage.get("cache_hit_rate") or 0.0))
    request_hit_rate = max(0.0, float(usage.get("request_cache_hit_rate") or 0.0))
    cache_write_ratio = max(0.0, float(usage.get("cache_write_ratio") or 0.0))
    cache_policy = dict(usage.get("prompt_cache_policy") or {})
    breakpoint_counts = Counter(cache_policy.get("breakpoints") or ())
    breakpoint_summary = ", ".join(
        label if count == 1 else f"{label} ×{count}"
        for label, count in breakpoint_counts.items()
    ) or "-"
    reporting_rate = max(0.0, float(usage.get("usage_reporting_rate") or 0.0))
    reasoning_reporting_rate = max(
        0.0,
        float(usage.get("reasoning_usage_reporting_rate") or 0.0),
    )
    endpoint_rows = [
        dict(item)
        for item in list(usage.get("by_endpoint") or [])
        if isinstance(item, dict)
    ]
    active_usage = next(
        (
            item
            for item in endpoint_rows
            if str(item.get("endpoint_id") or "") == endpoint_id
        ),
        {},
    )
    context_window = max(0, int(active.get("context_window") or 0))
    latest_input = max(0, int(active_usage.get("latest_input_tokens") or 0))
    latest_output = max(0, int(active_usage.get("latest_output_tokens") or 0))
    latest_context = latest_input + latest_output
    latest_reported = bool(active_usage.get("latest_usage_reported"))
    latest_provider_responses = max(
        0,
        int(active_usage.get("latest_provider_response_count") or 0),
    )
    if (
        context_window > 0
        and latest_reported
        and latest_provider_responses == 1
    ):
        context_summary = (
            f"{latest_context:,} / {context_window:,} tokens "
            f"({latest_context / context_window:.1%})"
        )
        context_input, context_output = f"{latest_input:,}", f"{latest_output:,}"
    elif context_window > 0 and latest_provider_responses > 1:
        context_summary = (
            f"unavailable / {context_window:,} tokens "
            f"({latest_provider_responses} provider responses were combined)"
        )
        context_input = context_output = "combined"
    else:
        context_summary = (
            f"unavailable / {context_window:,} tokens" if context_window > 0
            else "unavailable (context window not configured)"
        )
        context_input = context_output = "unavailable"
    reasoning_tokens = max(0, int(usage.get("reasoning_tokens") or 0))
    successful_requests = max(
        0,
        int(usage.get("successful_request_count") or 0),
    )
    if successful_requests <= 0 or reasoning_reporting_rate <= 0:
        reasoning_summary = "reasoning unavailable"
    elif reasoning_reporting_rate < 1.0:
        reasoning_summary = (
            f"{reasoning_tokens:,} reasoning "
            f"({reasoning_reporting_rate:.1%} breakdown coverage)"
        )
    else:
        reasoning_summary = f"{reasoning_tokens:,} reasoning"
    cost = f"${float(usage.get('cost') or 0.0):.6f}"
    cost_row = (
        markdown_status_field("Provider-reported cost", cost)
        if usage.get("cost_complete") else markdown_status_field(
            "Known cost subtotal",
            f"{cost}; {int(usage.get('cost_unknown_attempt_count') or 0)} attempts with unknown cost",
        )
    )
    blocks = [
        markdown_status_block(
            "🤖 LLM status",
            markdown_status_field("Active", f"{endpoint_id} ({model_id})"),
            markdown_status_field("Statistics scope", f"resident process since {usage.get('started_at') or '-'}"),
        ),
        markdown_status_block(
            "🧠 Context",
            markdown_status_field("Last request context", context_summary),
            f"{markdown_status_field('Input', context_input)} · {markdown_status_field('Output', context_output)}",
        ),
        markdown_status_block(
            "📡 Requests",
            markdown_status_field(
                "Logical requests",
                f"{successful_requests} successful, {int(usage.get('failed_request_count') or 0)} failed",
            ),
            markdown_status_field(
                "Provider attempts",
                f"{int(usage.get('provider_request_count') or 0)} total, "
                f"{int(usage.get('provider_response_count') or 0)} completed, "
                f"{int(usage.get('failed_attempt_count') or 0)} failed",
            ),
        ),
        markdown_status_block(
            "💾 Prompt cache",
            markdown_status_field("Prompt cache token ratio", f"{token_cache_ratio:.1%}"),
            markdown_status_field("Prompt cache request hit rate", f"{request_hit_rate:.1%}"),
            markdown_status_field("Prompt cache write ratio", f"{cache_write_ratio:.1%}"),
            markdown_status_field(
                "Input tokens",
                f"{int(usage.get('input_tokens') or 0):,} total; "
                f"{int(usage.get('uncached_input_tokens') or 0):,} uncached, "
                f"{int(usage.get('cached_input_tokens') or 0):,} cache reads, "
                f"{int(usage.get('cache_write_input_tokens') or 0):,} cache writes",
            ),
        ),
        markdown_status_block(
            "Cache policy",
            markdown_status_field("Policy", cache_policy.get("dialect") or "none"),
            markdown_status_field("Decision", cache_policy.get("decision") or "not_planned"),
            markdown_status_field("Breakpoints", breakpoint_summary),
        ),
        markdown_status_block(
            "🗣️ Output",
            markdown_status_field("Output tokens", f"{int(usage.get('output_tokens') or 0):,} total; {reasoning_summary}"),
        ),
        markdown_status_block(
            "💰 Billing",
            cost_row,
            markdown_status_field("Cache partition unknown", f"{int(usage.get('cache_partition_unknown_attempt_count') or 0)} attempts"),
            markdown_status_field("Usage reporting coverage", f"{reporting_rate:.1%}"),
        ),
    ]
    keepalive = usage.get("keepalive") or {}
    if keepalive.get("provider_request_count"):
        blocks.append(markdown_status_block(
            "Cache keep-alive (separate from normal cache ratio)",
            markdown_status_field("Attempts", int(keepalive.get("provider_request_count") or 0)),
            markdown_status_field("Cache reads", f"{int(keepalive.get('cached_input_tokens') or 0):,}"),
            markdown_status_field("Known cost", f"${float(keepalive.get('cost') or 0.0):.6f}"),
            markdown_status_field("Estimated total", f"${float(keepalive.get('estimated_cost') or 0.0):.6f}"),
        ))
    if endpoint_rows:
        rows = []
        for item in endpoint_rows:
            endpoint_cache_rate = max(0.0, float(item.get("cache_hit_rate") or 0.0))
            rows.append(markdown_status_field(
                f"{item.get('endpoint_id') or 'unknown'} ({item.get('model_id') or '-'})",
                f"{int(item.get('successful_request_count') or 0)} successful, "
                f"{int(item.get('failed_request_count') or 0)} failed; "
                f"{int(item.get('input_tokens') or 0):,} input, "
                f"{endpoint_cache_rate:.1%} cache hit",
            ))
        blocks.append(markdown_status_block("🔌 By endpoint", *rows))
    return "\n\n".join(blocks)


def register_with_core(context: MainContext, runtime: LLMRuntime) -> ModuleHandle:
    from pal.llm.commands import command_specs, interaction_specs
    from pal.llm.control import LLMControl
    from pal.llm.settings_contracts import LLM_SETTINGS

    from pal.memory.contracts import MEMORY

    provider = LLMIntrospectionProvider(runtime=runtime, memory=context.port_registry.observe(MEMORY))
    control = LLMControl(context, runtime, lambda: render_llm_status(llm_status_payload(provider)))
    handle = ModuleHandle(
        module_id="llm",
        tier=MODULE_TIER_CORE_FOUNDATION,
        detachable=False,
        introspection_provider=provider,
        control_action_handlers=control.handlers(),
        control_status_provider=control.status,
        control_commands=command_specs(),
        control_interactions=interaction_specs(),
        ports={"llm": runtime, "settings": runtime.settings_repository},
        port_contracts=(LLM_RUNTIME, LLM_SETTINGS),
        shutdown_sync=runtime.close,
    )
    context.register_module(handle)
    return handle
