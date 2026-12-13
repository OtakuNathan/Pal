"""Human control contracts with opt-in legacy service exports."""
from typing import TYPE_CHECKING

from pal.control.contracts import (
    ControlAction,
    ControlCommandInvocation,
    ControlCommandSpec,
    ControlInteractionSpec,
    ControlDelivery,
    ControlDeliveryKind,
    ControlEvent,
    InteractionButtonSpec,
    InteractionInputSpec,
    InteractionItemSpec,
    InteractionMessageSpec,
    InteractionResult,
    ControlPlanePort,
    ControlRoute,
)
if TYPE_CHECKING:
    from pal.control.handler import ControlEventHandler
    from pal.control.capabilities import ControlIntrospectionProvider, ControlSnapshot, inspect_control, register_with_core
    from pal.control.routing import derive_control_scope_key, route_from_channel_envelope
    from pal.control.service import ControlPlane

__all__ = [
    "ControlAction",
    "ControlCommandInvocation",
    "ControlCommandSpec",
    "ControlInteractionSpec",
    "ControlDelivery",
    "ControlDeliveryKind",
    "ControlEvent",
    "ControlEventHandler",
    "InteractionButtonSpec",
    "InteractionInputSpec",
    "InteractionItemSpec",
    "InteractionMessageSpec",
    "InteractionResult",
    "ControlIntrospectionProvider",
    "ControlPlane",
    "ControlPlanePort",
    "ControlRoute",
    "ControlSnapshot",
    "derive_control_scope_key",
    "inspect_control",
    "register_with_core",
    "route_from_channel_envelope",
]


def __getattr__(name: str):
    # A plugin importing a DTO must not also load the Python control plane.
    if name == "ControlEventHandler":
        from pal.control.handler import ControlEventHandler
        return ControlEventHandler
    if name == "ControlPlane":
        from pal.control.service import ControlPlane
        return ControlPlane
    if name in {"derive_control_scope_key", "route_from_channel_envelope"}:
        from pal.control.routing import derive_control_scope_key, route_from_channel_envelope
        return {"derive_control_scope_key": derive_control_scope_key,
                "route_from_channel_envelope": route_from_channel_envelope}[name]
    if name in {"ControlIntrospectionProvider", "ControlSnapshot", "inspect_control", "register_with_core"}:
        from pal.control.capabilities import ControlIntrospectionProvider, ControlSnapshot, inspect_control, register_with_core
        return {"ControlIntrospectionProvider": ControlIntrospectionProvider, "ControlSnapshot": ControlSnapshot,
                "inspect_control": inspect_control, "register_with_core": register_with_core}[name]
    raise AttributeError(name)
