from __future__ import annotations

import asyncio
import socket
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from typing import Any
from unittest.mock import AsyncMock, patch

from pal.channel import EndpointConfig
from pal.channel.native_physical_provider import PhysicalBinding
from pal.channel.native_physical_queue import NativePhysicalQueue
from pal.foundation.sidecar import SidecarRpcError
from websocket_bridge import native_physical
from websocket_bridge.protocol import PEER_END_SENTINEL
from websocket_bridge.runtime import WebSocketBridgeEndpoint


def _free_loopback_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as candidate:
        candidate.bind(("127.0.0.1", 0))
        return int(candidate.getsockname()[1])


def _endpoint(
    runtime_root: Path,
    endpoint_id: str,
    *,
    bind_port: int,
    peer_url: str | None = None,
) -> WebSocketBridgeEndpoint:
    endpoint = WebSocketBridgeEndpoint(
        endpoint=EndpointConfig(
            endpoint_id=endpoint_id,
            channel_kind="websocket_bridge",
            binding_key=f"lan:{endpoint_id}",
        ),
        socket_path=runtime_root / "data" / "channel" / endpoint_id / "channel.sock",
    )
    endpoint.runtime_root = runtime_root
    endpoint.data_root = runtime_root / "data" / "channel" / endpoint_id
    endpoint.binding_metadata = {
        "bind_host": "127.0.0.1",
        "bind_port": bind_port,
        "peer_url": peer_url,
        "reconnect_initial_delay_seconds": 0.05,
        "reconnect_max_delay_seconds": 0.1,
    }
    return endpoint


class TwoPalBridgeTests(unittest.IsolatedAsyncioTestCase):
    async def test_native_notices_require_bound_route_and_distinguish_unknown_sends(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_notice_") as raw:
            root = Path(raw)
            port = _free_loopback_port()
            remote = _endpoint(root, "pal", bind_port=port)
            registration = native_physical.native_registration()
            binding = PhysicalBinding(root, "petra", "websocket_bridge", registration.provider,
                                      registration.version, "test")
            record = SimpleNamespace(
                endpoint_id="petra", channel_kind=binding.kind, binding_key="lan:petra",
                send_policy_blob={}, enabled=True, detached_at=None,
                binding_metadata={"bind_host": "127.0.0.1", "bind_port": 0,
                                  "peer_url": f"ws://127.0.0.1:{port}",
                                  "reconnect_initial_delay_seconds": 0.05,
                                  "reconnect_max_delay_seconds": 0.1},
            )
            with patch.object(native_physical, "read_physical_endpoint", return_value=record):
                provider = native_physical.WebSocketBridgePhysical(binding, lambda *_: False)
            queue = NativePhysicalQueue("petra", lambda: None, task_notice=registration.task_notice)
            self.addCleanup(queue.close)
            await provider.start()
            self.addAsyncCleanup(provider.stop)
            assert registration.task_destination is not None
            scope, target = registration.task_destination(provider)

            async def send(ticket, message, actor=scope, route=target):
                self.assertEqual(queue.submit_task_notice(ticket, actor, route, str(ticket), message), 0)
                self.assertTrue(await queue.render_one(provider.render))
                return queue.take_receipt()

            # No connected peer is a definite refusal, even with a live manager.
            self.assertEqual(await send(1, "offline"), (1, 1, 0))
            await remote.start_async()
            self.addAsyncCleanup(remote.stop_async)
            await self._wait_for_health(remote, connected=True)
            await self._wait_for_health(provider.endpoint, connected=True)
            with patch.object(WebSocketBridgeEndpoint, "send_message", new_callable=AsyncMock) as submit:
                self.assertEqual(await send(2, "wrong actor", actor="other:default"), (2, 1, 0))
                self.assertEqual(await send(3, "wrong session", route='{"session_id":"other"}'), (3, 1, 0))
                self.assertEqual(await send(4, "extra", route='{"session_id":"default","x":1}'), (4, 1, 0))
                submit.assert_not_awaited()
            self.assertEqual(await send(5, " /status"), (5, 1, 0))
            self.assertEqual(await send(6, "hello"), (6, 0, 1))
            received = await self._wait_for_ingress(remote)
            self.assertEqual(received.event.payload["text"], "hello\n\n--pal")
            remote.send_reply(received.response_handle, PEER_END_SENTINEL)
            await self._wait_for_exchange_idle(remote)

            # Unconfirmed effects must never be classified as safe to resend.
            rpc = AsyncMock(side_effect=[SidecarRpcError("timeout", kind="timeout"),
                                        {"message_id": ""}, ConnectionResetError()])
            with patch.object(WebSocketBridgeEndpoint, "_rpc_client", return_value=SimpleNamespace(request=rpc)):
                for ticket in (7, 8, 9):
                    self.assertEqual(await send(ticket, "uncertain"), (ticket, 2, 0))
            self.assertEqual(rpc.await_count, 3)

    async def test_dedicated_channels_tag_identity_and_sentinel_stops_exchange(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_ws_a_") as raw_a, tempfile.TemporaryDirectory(
            prefix="pal_ws_b_"
        ) as raw_b:
            root_a = Path(raw_a)
            root_b = Path(raw_b)
            port_b = _free_loopback_port()
            # On Pal A the endpoint is the remote Petra; on Petra B it is Pal.
            endpoint_b = _endpoint(root_b, "pal", bind_port=port_b)
            endpoint_a = _endpoint(
                root_a,
                "petra",
                bind_port=0,
                peer_url=f"ws://127.0.0.1:{port_b}",
            )
            try:
                await endpoint_b.start_async()
                await self._wait_for_health(endpoint_b, connected=False)
                await endpoint_a.start_async()
                await self._wait_for_health(endpoint_a, connected=True)
                await self._wait_for_health(endpoint_b, connected=True)

                receipt = await endpoint_a.send_message("hello from Pal")
                self.assertEqual(receipt.status, "accepted")

                at_petra = await self._wait_for_ingress(endpoint_b)
                self.assertEqual(at_petra.event.payload["text"], "hello from Pal\n\n--pal")
                endpoint_b.send_reply(at_petra.response_handle, "hello from Petra")

                at_pal = await self._wait_for_ingress(endpoint_a)
                self.assertEqual(at_pal.event.payload["text"], "hello from Petra\n\n--petra")
                endpoint_a.send_reply(at_pal.response_handle, PEER_END_SENTINEL)

                await self._wait_for_exchange_idle(endpoint_a)
                await asyncio.sleep(0.1)
                self.assertEqual(endpoint_b.poll(), [])
            finally:
                await endpoint_a.stop_async()
                await endpoint_b.stop_async()

            self.assertFalse((root_a / "pal.sock").exists())
            self.assertFalse((root_b / "pal.sock").exists())
            self.assertFalse((root_a / "data" / "channel" / "petra" / "channel.sock").exists())
            self.assertFalse((root_b / "data" / "channel" / "pal" / "channel.sock").exists())

    async def _wait_for_health(
        self,
        endpoint: WebSocketBridgeEndpoint,
        *,
        connected: bool,
    ) -> None:
        deadline = asyncio.get_running_loop().time() + 10.0
        last: dict[str, Any] = {}
        while asyncio.get_running_loop().time() < deadline:
            try:
                last = await endpoint._rpc_client(
                    request_timeout_seconds=1.0
                ).request("health")
            except Exception:
                await asyncio.sleep(0.05)
                continue
            if bool(last.get("listener_bound")) and (
                not connected or int(last.get("connected_peers") or 0) == 1
            ):
                return
            await asyncio.sleep(0.05)
        self.fail(f"websocket sidecar did not become ready: {last!r}")

    async def _wait_for_ingress(self, endpoint: WebSocketBridgeEndpoint):
        deadline = asyncio.get_running_loop().time() + 10.0
        while asyncio.get_running_loop().time() < deadline:
            messages = endpoint.poll()
            if messages:
                return messages[0]
            await asyncio.sleep(0.05)
        self.fail(f"endpoint {endpoint.endpoint.endpoint_id} received no peer message")

    async def _wait_for_exchange_idle(self, endpoint: WebSocketBridgeEndpoint) -> None:
        deadline = asyncio.get_running_loop().time() + 10.0
        last: dict[str, Any] = {}
        while asyncio.get_running_loop().time() < deadline:
            last = await endpoint._rpc_client(
                request_timeout_seconds=1.0
            ).request("health")
            if (
                int(last.get("active_message_count") or 0) == 0
                and int(last.get("sentinel_drop_count") or 0) >= 1
            ):
                return
            await asyncio.sleep(0.05)
        self.fail(f"peer exchange did not return to idle: {last!r}")


if __name__ == "__main__":
    unittest.main()
