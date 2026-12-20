"""Broadcast through the renderers in the calling resident generation."""
from collections.abc import Callable, Iterator, Mapping
from contextlib import contextmanager
from contextvars import ContextVar
from dataclasses import replace
from pathlib import Path

from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.emotion.runtime import EMOTION_ALIASES, broadcast_emotion, broadcast_provider
from pal.execution.contracts import CapabilityResult
from pal.execution.native_tool_facet import (
    FacetApprovalPolicy, FacetCallScope, FacetDeliveryHandle, FacetObserver, FacetPublication, FacetToolSession,
)
from pal.plugins_builtin.emotion_contract import TOPIC, RendererPublication
from pal.plugins_builtin.native_service_guard import check_service_root
from pal.plugins_builtin.native_tool_support import FacetRegister, mount_native_tool_provider


PAL_TOOL_FACET_API = 2


def register_service_native_tools(
    register: FacetRegister, runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None], *, enabling: bool = False, send=None,
) -> FacetToolSession:
    check_service_root(runtime_root, "emotion", enabling=enabling)
    current: ContextVar[Mapping[str, RendererPublication]] = ContextVar("emotion_renderers")

    def bind(sources: Mapping[str, FacetPublication]) -> FacetCallScope:
        renderers: dict[str, RendererPublication] = {}
        for name, source in sources.items():
            if not isinstance(source, RendererPublication) or not callable(source.receivers):
                raise ValueError("invalid emotion renderer publication")
            renderers[name] = source

        @contextmanager
        def enter() -> Iterator[None]:
            token = current.set(renderers)
            try:
                yield
            finally:
                current.reset(token)

        return enter

    def broadcast(emotion: str) -> CapabilityResult:
        return broadcast_emotion(emotion, ((name, item.receivers) for name, item in current.get().items()))

    # Display requests cannot be undone or replayed on a lost reply.
    def custody(_result: CapabilityResult) -> FacetDeliveryHandle:
        return FacetDeliveryHandle(commit=lambda: True, abort=lambda: None)

    session = mount_native_tool_provider(
        register, broadcast_provider(send or broadcast), module_id="emotion",
        lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True, actions=EMOTION_ALIASES,
        custody={"show_emotion": custody},
    )
    return session if send else replace(session, observer=FacetObserver(TOPIC, bind))
