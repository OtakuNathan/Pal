"""Stable renderer contribution type shared across plugin reload scopes."""
import json
from collections.abc import Callable
from dataclasses import dataclass
from typing import TYPE_CHECKING

from pal.shared.facet_publication import FacetService

if TYPE_CHECKING:
    from pal.emotion import EmotionReceiver


TOPIC = "emotion.renderers.v1"


@dataclass(frozen=True, eq=False)
class RendererPublication(FacetService):
    receivers: Callable[[], list["EmotionReceiver"]]

    async def serve(self, _peer: str, payload: bytes) -> bytes:
        from pal.emotion.runtime import broadcast_emotion
        emotion = json.loads(payload)
        if not isinstance(emotion, str) or not emotion or len(emotion) > 1024:
            raise ValueError("Invalid emotion")
        result = broadcast_emotion(emotion, (("renderer", self.receivers),)).structured
        return json.dumps({
            "accepted": result["accepted"],
            "skipped": [item["renderer"] for item in result["skipped"]],
            "failures": [item["renderer"] for item in result["failures"]],
        }).encode()


def publish_renderer(receivers: Callable[[], list["EmotionReceiver"]]) -> RendererPublication:
    """Publish a live receiver lookup owned by the contributing service."""
    return RendererPublication(TOPIC, "", receivers)
