"""Native physical channel contribution for the installed WebSocket bridge package.

The provider owns the bridge sidecar subprocess and its provider-private Unix
socket. The Resident owns turn execution, slash routing and reply routing.
"""
from __future__ import annotations

import json
from typing import Any

from pal.channel.contracts import ChannelDeliveryError, EndpointConfig
from pal.channel.native_endpoint_adapter import NativeEndpointAdapter
from pal.channel.native_endpoint_record import read_physical_endpoint
from pal.channel.native_physical_provider import (
    IngressOffer,
    PhysicalBinding,
    PhysicalRegistration,
)
from pal.channel.native_physical_queue import NativeFrame
from pal.foundation.sidecar import SidecarRpcError
from pal.shared.agent_io import ChannelEnvelope, ResponseHandle

from .sidecar import is_deliverable_inbound
from .runtime import ENDPOINT_TYPE, PROVIDER_ID, WebSocketBridgeEndpoint

_VERSION = "0.2.0"
_MAX_TEXT = 1024 * 1024


def _rejected(reason: str) -> ChannelDeliveryError:
    return ChannelDeliveryError(
        "Native WebSocket bridge presentation refused.",
        permanent=True,
        reason=reason,
    )


class WebSocketBridgePhysical(NativeEndpointAdapter):
    """Physical-only adapter for WebSocketBridgeEndpoint."""

    def __init__(self, binding: PhysicalBinding, offer: IngressOffer) -> None:
        if (
            binding.provider != PROVIDER_ID
            or binding.kind != ENDPOINT_TYPE
            or binding.version != _VERSION
        ):
            raise ValueError("WebSocket bridge physical declaration differs")
        record = read_physical_endpoint(binding)
        data_root = binding.runtime_root / "data" / "channel" / record.endpoint_id
        endpoint = WebSocketBridgeEndpoint(
            endpoint=EndpointConfig(
                endpoint_id=record.endpoint_id,
                channel_kind=record.channel_kind,
                binding_key=record.binding_key,
                send_policy=dict(record.send_policy_blob or {}),
            ),
            socket_path=data_root / "channel.sock",
        )
        endpoint.runtime_root = binding.runtime_root
        endpoint.data_root = data_root
        endpoint.binding_metadata = dict(record.binding_metadata or {})
        endpoint.enabled = bool(record.enabled)
        endpoint.attached = record.detached_at is None
        endpoint.paired = True
        self._bridge = endpoint
        super().__init__(binding, endpoint, offer, self._project, self._present)

    def _project(self, envelope: ChannelEnvelope) -> tuple[str, str]:
        text = str(envelope.event.payload.get("text") or "")
        if "\0" in text or len(text.encode("utf-8")) > _MAX_TEXT or not is_deliverable_inbound(text):
            raise _rejected("websocket_bridge_invalid_input")
        session_id = str(envelope.response_handle.reply_target.get("session_id") or "default")
        actor = f"{self.binding.endpoint}:{session_id}"
        return actor, text

    async def start(self) -> None:
        await super().start()
        process = self._bridge._process
        if (
            self._bridge.server is None
            or process is None
            or process.poll() is not None
            or self._bridge._startup_error
            or not self._bridge._manager_endpoint().socket_path.exists()
        ):
            raise _rejected(self._bridge._startup_error or "websocket_bridge_startup_failed")

    def _live_session(self, handle: ResponseHandle) -> Any:
        return self._bridge._require_session(handle)

    async def _deliver(self, session: Any, wire_frames: list[dict[str, Any]]) -> None:
        if not wire_frames:
            return
        before_unacked = len(self._bridge._unacknowledged_frames)
        self._bridge._enqueue_frames(session, tuple(wire_frames))
        await session.outbound.join()
        if session.closed or len(self._bridge._unacknowledged_frames) > before_unacked:
            raise ChannelDeliveryError(
                "WebSocket bridge delivery failed.",
                permanent=False,
                reason="websocket_bridge_delivery_failed",
            )

    async def _present(
        self,
        handle: ResponseHandle,
        frames: tuple[NativeFrame, ...],
        kind: str,
    ) -> None:
        if kind == "task_notice":
            if (
                len(frames) != 1
                or len(frames[0]) != 4
                or frames[0][0] != "task_notice"
                or not frames[0][2]
                or not frames[0][3]
            ):
                raise _rejected("websocket_bridge_task_notice_invalid")
            try:
                result = await self._bridge._rpc_client().request(
                    "send_message", {"message": str(frames[0][3])}
                )
            except (SidecarRpcError, OSError) as exc:
                raise ChannelDeliveryError(
                    "WebSocket bridge send failed.",
                    permanent=False,
                    reason="websocket_send_failed",
                ) from exc
            if not isinstance(result, dict) or not isinstance(result.get("message_id"), str) or not result["message_id"]:
                raise ChannelDeliveryError(
                    "WebSocket bridge send failed.",
                    permanent=False,
                    reason="websocket_send_failed",
                )
            return
        if kind not in ("preview", "terminal"):
            raise _rejected("native_presentation_kind")

        session = self._live_session(handle)
        request_id = str(handle.reply_target.get("request_id") or "")
        wire_frames: list[dict[str, Any]] = []
        terminated = False

        for frame in frames:
            if len(frame) == 2 and frame[0] == "text":
                if frame[1]:
                    wire_frames.append(
                        {"type": "text_delta", "request_id": request_id, "text": frame[1]}
                    )
            elif frame == ("message_end",):
                wire_frames.append(
                    {
                        "type": "llm_done",
                        "request_id": request_id,
                        "finish_reason": "tool_calls",
                    }
                )
            elif kind == "terminal" and len(frame) == 3 and frame[0] == "failure":
                wire_frames.append(
                    {
                        "type": "llm_error",
                        "request_id": request_id,
                        "error_text": frame[2],
                    }
                )
                wire_frames.append(
                    {
                        "type": "done",
                        "request_id": request_id,
                        "finish_reason": "error",
                    }
                )
                terminated = True
            elif kind == "terminal" and len(frame) == 3 and frame[0] == "complete":
                wire_frames.append(
                    {
                        "type": "done",
                        "request_id": request_id,
                        "finish_reason": frame[2] or "stop",
                    }
                )
                terminated = True
            else:
                raise _rejected("native_presentation_frame")

        if kind == "terminal" and not terminated:
            wire_frames.append(
                {"type": "done", "request_id": request_id, "finish_reason": "stop"}
            )

        await self._deliver(session, wire_frames)


def _task_destination(provider: WebSocketBridgePhysical) -> tuple[str, str]:
    endpoint_id = provider.binding.endpoint
    return f"{endpoint_id}:default", json.dumps({"session_id": "default"}, separators=(",", ":"))


def native_registration() -> PhysicalRegistration:
    return PhysicalRegistration(
        PROVIDER_ID,
        _VERSION,
        (ENDPOINT_TYPE,),
        WebSocketBridgePhysical,
        lifecycle_seconds=15.0,
        task_notice=True,
        task_destination=_task_destination,
    )


__all__ = ["WebSocketBridgePhysical", "native_registration"]
