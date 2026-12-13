from __future__ import annotations

from tests.legacy_host.capabilities import CoreIntrospectionProvider
from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION, ModuleHandle
from pal.core.native_backend import NativeDrainError
from pal.shared import EventKind
from tests.legacy_host.native_host import NativeCoreHost


def register_native_with_core(core: NativeCoreHost) -> ModuleHandle:
    """Mount the real native host, without registering a Python user-turn handler."""
    from pal.control.runtime_contracts import CORE_CONTROL
    from tests.legacy_host.commands import command_specs, interaction_specs
    from pal.core.control_action_registry import ControlActionSpec
    from tests.legacy_host.control_handler import CoreControlActionHandler
    from tests.legacy_host.prompt import MinimalOperatingRulesPromptFragmentProvider
    from pal.execution.tool_facade import LifecycleAccess

    supported = {"status", "log", "interrupt", "compact", "reset", "btw"}
    actions = {
        "show_status": ControlActionSpec(core._handle_show_status_async, allow_during_maintenance=True),
        "start_btw": ControlActionSpec(core._handle_start_btw_async),
        "show_log": ControlActionSpec(core._handle_show_log_async),
        "set_log": ControlActionSpec(core._handle_set_log_async),
        "interrupt_turn": ControlActionSpec(core._handle_interrupt_turn_async, lifecycle_access=LifecycleAccess.OWNER_MANAGED),
        "compact_memory": ControlActionSpec(core._handle_compact_memory_async),
        "open_reset_confirm": ControlActionSpec(core._handle_open_reset_confirm_async),
        "cancel_reset_confirm": ControlActionSpec(core._handle_cancel_reset_confirm_async),
        "reset_memory": ControlActionSpec(core._handle_reset_memory_async, lifecycle_access=LifecycleAccess.OWNER_MANAGED),
        "route_reply": ControlActionSpec(core._handle_route_reply_async, allow_during_maintenance=True),
        "invoke_capability": ControlActionSpec(core._handle_invoke_capability_async, lifecycle_access=LifecycleAccess.OWNER_MANAGED),
    }
    prompt_provider = MinimalOperatingRulesPromptFragmentProvider()
    async def shutdown_native() -> None:
        report = await core.close_async()
        if not report["clean"]:
            raise NativeDrainError(f"native resident shutdown retained unresolved work: {report}")
    handle = ModuleHandle(
        module_id="core", tier=MODULE_TIER_CORE_FOUNDATION, detachable=False,
        introspection_provider=CoreIntrospectionProvider(core), prompt_fragment_providers=[prompt_provider],
        control_action_handlers=actions,
        control_commands=tuple(spec for spec in command_specs() if spec.name in supported),
        control_interactions=interaction_specs(),
        ports={"core": core, "control": core.control_runtime}, port_contracts=(CORE_CONTROL,),
        shutdown_async=shutdown_native,
    )
    core.context.register_module(handle)
    core.context.prompt_fragment_registry.register(prompt_provider)
    core.context.event_handler_registry.register(EventKind.CONTROL_ACTION, CoreControlActionHandler(core=core), owner=handle)
    return handle
