"""Project native observations on the owning endpoint loop."""
from __future__ import annotations

from typing import TYPE_CHECKING

from pal.shared.agent_io import ResponseHandle
from pal.shared.native_observations import Event, subscribe_core_events

if TYPE_CHECKING:
    from pathlib import Path
    from pal.channel.channel_endpoint_queue_base import ChannelEndpointQueueBase


class TurnObserver:
    def __init__(self, root: Path, endpoint: ChannelEndpointQueueBase):
        self.endpoint = endpoint
        self._typing: dict[str, ResponseHandle] = {}
        self._subscription = subscribe_core_events(root, self._observe, state_handler=endpoint.on_runtime_state)

    def _status(self, key: str, handle: ResponseHandle, kind: str) -> None:
        self.endpoint.send_status(handle, kind, {"turn_id": key, "typing_owner": f"turn:{key}"})

    def _stop(self, key: str) -> None:
        if key in self._typing:
            self._status(key, self._typing[key], "working_stop")
            del self._typing[key]

    def _start(self, turn: Event) -> None:
        key = turn.get("turn_id")
        if not key:
            return
        if turn.get("endpoint_id") != self.endpoint.endpoint.endpoint_id:
            self._stop(key)
            return
        handle = ResponseHandle(turn["endpoint_id"], dict(turn.get("reply_target") or {}))
        if self._typing.get(key) != handle:
            self._stop(key)
            self._status(key, handle, "typing_start")
            self._typing[key] = handle

    def _observe(self, topic: str, event: Event) -> None:
        if topic == "runtime.snapshot":
            self.endpoint.on_runtime_state(event)
            active = {turn["turn_id"] for turn in event["turns"]}
            for key in self._typing.keys() - active:
                self._stop(key)
            for turn in event["turns"]:
                self._start(turn)
            return
        if topic == "turn.start":
            self._start(event)
        elif topic == "turn.end":
            self._stop(event["turn_id"])
        self.endpoint.on_core_event(topic, event)

    def close(self) -> None:
        self._subscription.close()
        for key in tuple(self._typing):
            self._stop(key)
