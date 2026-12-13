"""A real private NativeCoreHost with the opt-in generic WebSocket port."""
from __future__ import annotations

import asyncio
import json
import os
import threading

import pytest
from websockets.sync.server import serve
from websockets.exceptions import ConnectionClosed

from tests.legacy_host.service import compose_runtime
from pal.llm import LLMEndpointRepository, RuntimeSettingRepository
from tests.legacy_runtime_app import PalRuntimeApp
from pal.shared import EndpointConfig, EventKind
from pal.wizard import WizardService
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_runtime_stability import _MemoryEndpoint
from tests.test_chatgpt_websocket import _completed


def test_native_ws_through_runtime(native_module, tmp_path, monkeypatch):
    if not getattr(native_module, "WS_ENABLED", False):
        pytest.skip("WebSocket-enabled native extension required")
    requests = []
    connections = []

    def handler(socket):
        assert socket.request.path == "/v1/responses"
        assert socket.request.headers["Authorization"] == "Bearer local-test-only"
        connections.append(socket.request.path)
        try:
            while True:
                requests.append(json.loads(socket.recv(timeout=30)))
                result = _completed()
                result["response"]["model"] = "local"
                result["response"]["output"][0]["content"][0]["text"] = "native websocket response"
                socket.send(json.dumps(result))
        except ConnectionClosed:
            pass

    with serve(handler, "127.0.0.1", 0, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        monkeypatch.setenv("PAL_NATIVE_WS_PILOT", "1")
        monkeypatch.setenv("PAL_TEST_LOCAL_NATIVE_KEY", "local-test-only")
        monkeypatch.setenv("NO_PROXY", "localhost,127.0.0.1")
        monkeypatch.setenv("no_proxy", "localhost,127.0.0.1")

        async def run():
            wizard = WizardService()
            provisioned = wizard.provision_stub_runtime(tmp_path / "runtime")
            LLMEndpointRepository().upsert(endpoint_id="test-local", provider="test", model_id="local",
                        display_name="Loopback", wire_shape="openai_response", transport="websocket",
                        base_url=f"http://127.0.0.1:{server.socket.getsockname()[1]}/v1",
                        auth_kind="api_key_ref", credential_ref="PAL_TEST_LOCAL_NATIVE_KEY",
                        context_window=200000, max_output_tokens=8192,
                        thinking_levels_blob=["off"], default_thinking_level="off",
                        supports_tools=True, supports_streaming=True, supports_vision=False,
                        input_modalities_blob=["text"], output_modalities_blob=["text"],
                        priority=0, enabled=True, capabilities_blob={})
            RuntimeSettingRepository().set_active_llm_endpoint_id("test-local")
            from tests.legacy_host.native_startup import NativeStartupSelection
            from tests.legacy_host.native_profile import select_native_profile
            root = provisioned.registration.runtime.runtime_root
            profile = select_native_profile(native_module, root, os.environ)
            assert profile.mode == "pilot"
            startup = NativeStartupSelection.bind(root, native_module, profile)
            handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                     database=provisioned.database, native_core=True, _native_startup=startup)
            from pal.foundation.native_websocket import NativeWebSocketTransport
            from pal.llm.websocket_transport import ResponsesWebSocketTransport
            invoker = handle.llm_runtime.endpoint_invoker
            assert invoker is not None
            bound = invoker.transport.bind(LLMEndpointRepository().get("test-local"))
            assert isinstance(bound.transport, ResponsesWebSocketTransport)
            assert isinstance(bound.transport.native_port, NativeWebSocketTransport)
            endpoint = _MemoryEndpoint(endpoint=EndpointConfig(endpoint_id="memory_native_ws",
                                       channel_kind="memory", binding_key="memory://native-ws"))
            handle.channel_runtime.register_endpoint(endpoint)
            app = PalRuntimeApp(handle)
            task = asyncio.create_task(app.run())
            try:
                async with asyncio.timeout(30):
                    while not handle.core.bridge.snapshot()["serving"] or not handle.core._started:
                        if task.done():
                            task.result()
                        await asyncio.sleep(.01)
                    endpoint.accept_raw({"text": "offline native WebSocket test"}, event_kind=EventKind.USER_MESSAGE,
                                        reply_target={"session_id": "native-ws"})
                    while not endpoint.sent_replies:
                        if task.done():
                            task.result()
                        await asyncio.sleep(.01)
                    while handle.core.bridge.snapshot()["phase"] != "idle":
                        await asyncio.sleep(.01)
                assert any("native websocket response" in text for text in endpoint.sent_replies), endpoint.sent_replies
                assert len(requests) == len(connections) == 1 and requests[0]["model"] == "local"
            finally:
                if not task.done():
                    task.cancel()
                try:
                    await task
                except asyncio.CancelledError:
                    pass
            assert app.last_checkpoint_status == "l1_saved"

        try:
            asyncio.run(run())
        finally:
            server.shutdown(); thread.join(2)
