"""Compose the former Python LLM control module in mixed-host tests only."""
from __future__ import annotations

from typing import TYPE_CHECKING

from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION, ModuleHandle
from pal.llm.capabilities import LLMIntrospectionProvider, llm_status_payload, render_llm_status
from pal.llm.contracts import LLM_RUNTIME

if TYPE_CHECKING:
    from pal.core.main_context import MainContext
    from pal.llm.runtime import LLMRuntime


def register_with_core(context: MainContext, runtime: LLMRuntime) -> ModuleHandle:
    from tests.legacy_host.llm_commands import command_specs, interaction_specs
    from tests.legacy_host.llm_control import LLMControl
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
