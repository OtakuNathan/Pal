"""Stable renderer contribution type shared across plugin reload scopes."""
from collections.abc import Callable
from dataclasses import dataclass
from typing import TYPE_CHECKING

from pal.execution.native_tool_facet import FacetPublication

if TYPE_CHECKING:
    from pal.emotion import EmotionReceiver


TOPIC = "emotion.renderers.v1"


@dataclass(frozen=True, eq=False)
class RendererPublication(FacetPublication):
    receivers: Callable[[], list["EmotionReceiver"]]


def publish_renderer(receivers: Callable[[], list["EmotionReceiver"]]) -> RendererPublication:
    """Publish a live receiver lookup owned by the contributing service."""
    return RendererPublication(TOPIC, "", receivers)
