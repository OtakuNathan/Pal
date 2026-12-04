from __future__ import annotations

import asyncio
import os
import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import patch

from pal.foundation import PalV2Database
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.endpoint_spec import endpoint_spec_fingerprint
from pal.llm.contracts import collect_generation
from pal.llm.ir import (
    GenerationPolicyIR,
    LLMMessageIR,
    LLMRequestIR,
    LLMUsageIR,
    MessageRole,
    TextPartIR,
    WireShape,
)
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.shapes.base import _JSONFrame as JSONFrame
from pal.llm.transport import (
    DirectEndpointTransport,
    EncodedTransportRequest,
    LLMEndpointSpecStaleError,
    LLMProviderStartedError,
    LLMStreamCancelledError,
    LLMStreamControl,
)
from pal.bunshin.ipc import cleanup_manager_endpoint, start_manager_server
from pal.bunshin.llm_transport import ManagerProxyTransport
from pal.bunshin.manager import BunshinManager, BunshinRunState
from pal.bunshin.manager_main import _open_runtime_database
from pal.bunshin.llm_output_budget import with_role_output_budget
from pal.bunshin.runner_components.runtime_build import build_role_llm
from pal.bunshin.runner_components.llm_settings import _resolve_bunshin_max_output_tokens
from pal.core.runtime_config import RuntimeConfig
from pal.shared import BunshinInvocationPack
from pal.wizard.runtime import ALL_MODELS


class _CapturingTransport:
    def __init__(self, *, block: bool = False) -> None:
        self.requests: list[EncodedTransportRequest] = []
        self.block = block
        self.started = threading.Event()
        self.cancelled = threading.Event()

    def frames(self, _endpoint, request):
        self.requests.append(request)
        control = request.stream_control
        if control is not None:
            control.touch_network()
        self.started.set()
        if self.block:
            while control is not None and not control.cancelled:
                self.cancelled.wait(0.01)
            self.cancelled.set()
            if control is not None:
                control.raise_if_cancelled()
            return
        yield JSONFrame(
            0,
            {
                "choices": [
                    {"delta": {"content": "ok"}, "finish_reason": None}
                ]
            },
        )
        yield JSONFrame(
            1,
            {
                "choices": [{"delta": {}, "finish_reason": "stop"}],
                "usage": {"prompt_tokens": 7, "completion_tokens": 2},
            },
        )

    def close(self) -> None:
        return None


class _FailingAfterStartTransport:
    def frames(self, _endpoint, request):
        if request.stream_control is not None:
            request.stream_control.touch_network()
        raise RuntimeError("provider connection failed after acceptance")
        yield  # pragma: no cover - keep this method an iterator

    def close(self) -> None:
        return None


def _register_endpoint() -> object:
    endpoint = LLMEndpointRepository().upsert(
        endpoint_id="openai-proxy-model",
        provider="openai",
        model_id="proxy-model",
        display_name="Proxy",
        wire_shape="openai_completion",
        base_url="http://provider.invalid/v1",
        auth_kind="local_provider_auth",
        credential_ref="",
        context_window=8192,
        max_output_tokens=512,
        thinking_levels_blob=["off"],
        default_thinking_level="off",
        supports_tools=True,
        supports_streaming=True,
        supports_vision=False,
        input_modalities_blob=["text"],
        output_modalities_blob=["text"],
        priority=0,
        enabled=True,
        capabilities_blob={},
        notes="test",
    )
    RuntimeSettingRepository().set_active_llm_endpoint_id(endpoint.endpoint_id)
    return endpoint


def _manager(root: Path) -> tuple[PalV2Database, BunshinManager]:
    # Runtime app tests can evict the reloadable Bunshin package before
    # this fixture runs. Use one current Manager/contract generation.
    from pal.bunshin.manager import BunshinManager

    database = PalV2Database(db_path=root / "pal.sqlite3")
    database.initialize(ALL_MODELS)
    return database, BunshinManager(root)


def _params(endpoint, *, request_id: str = "request-1") -> dict:
    return {
        "run_id": "run-1",
        "request_id": request_id,
        "endpoint_id": endpoint.endpoint_id,
        "endpoint_spec_fingerprint": endpoint_spec_fingerprint(endpoint),
        "wire_shape": endpoint.wire_shape,
        "operation": "generate",
        "timeout_seconds": 30,
        "stream": True,
        "payload": {"model": endpoint.model_id, "max_tokens": 64},
        "extra_body": {},
    }


class BunshinLLMTransportTests(unittest.TestCase):
    def test_proxy_routes_native_count_and_compact_without_generation(self) -> None:
        class NativeCapture:
            def __init__(self):
                self.requests = []

            def frames(self, _endpoint, request):
                self.requests.append(request)
                if request.operation == "input_tokens":
                    yield JSONFrame(0, {"object": "response.input_tokens", "input_tokens": 40})
                elif request.operation == "compact":
                    yield JSONFrame(0, {"id": "cmp_fixture", "output": [
                        {"type": "compaction", "encrypted_content": "opaque"}],
                        "usage": {"input_tokens": 40, "output_tokens": 10}})
                else:
                    raise AssertionError("auxiliary request became a generation")

        async def scenario(root):
            database, manager = _manager(root)
            endpoint = LLMEndpointRepository().upsert(
                endpoint_id="openai-gpt-6.2-astra", provider="openai", model_id="gpt-6.2-astra",
                wire_shape="openai_response", transport="http", base_url="https://api.openai.com/v1",
                auth_kind="api_key_ref", credential_ref="fixture", context_window=1_000_000,
                max_output_tokens=4096, thinking_levels_blob=["low"], default_thinking_level="low",
                enabled=True, capabilities_blob={})
            manager.runs["run-1"] = BunshinRunState(
                "bunshin", "run-1", BunshinInvocationPack(invocation_id="bunshin",
                    metadata={"preferred_endpoint_id": endpoint.endpoint_id}))
            capture = NativeCapture()
            manager.llm_proxy.transport = capture
            server, _ = await start_manager_server(root, manager._handle_client)
            proxy = ManagerProxyTransport(root, "run-1", request_timeout_seconds=5)
            invoker = ShapeEndpointInvoker(transport=proxy)
            try:
                body = {"model": endpoint.model_id, "input": [{"role": "user", "content": "task"}]}
                counted = await asyncio.to_thread(invoker.invoke_operation, endpoint, body,
                                                  operation="input_tokens")
                compacted = await asyncio.to_thread(invoker.invoke_operation, endpoint, body,
                                                    operation="compact")
                self.assertEqual(counted["input_tokens"], 40)
                self.assertEqual(compacted["output"][0]["type"], "compaction")
                self.assertEqual([r.operation for r in capture.requests], ["input_tokens", "compact"])
                self.assertTrue(all(not r.stream for r in capture.requests))
                self.assertTrue(all("store" not in r.payload for r in capture.requests))
                self.assertEqual(manager.llm_proxy.health()["llm_usage_unreported_count"], 0)
                self.assertTrue(manager.llm_proxy.requests[capture.requests[1].request_id].usage_received)
                usage = manager.llm_proxy.usage.snapshot()
                self.assertEqual(usage["successful_request_count"], 0)
                self.assertEqual(usage["input_tokens"], 40)
                # A legacy or mislabelled auxiliary request is rejected before
                # the provider, never reinterpreted as generate.
                params = {**_params(endpoint), "payload": body, "stream": False}
                missing = dict(params)
                missing.pop("operation")
                for invalid in (missing, params, {**params, "operation": "unknown"},
                                {**params, "operation": "input_tokens", "stream": True},
                                {**params, "operation": "compact", "extra_body": {"input": []}}):
                    with self.assertRaises(RuntimeError):
                        await anext(manager.llm_transport_stream_frames(invalid))
                self.assertEqual(len(capture.requests), 2)
                # Version mismatch must fail before the provider, not fall
                # through to the legacy generate-only RPC.
                with self.assertRaisesRegex(RuntimeError, "not streamable"):
                    await asyncio.to_thread(lambda: list(proxy._client.stream_sync(
                        "llm_transport_stream", {**params, "operation": "input_tokens"})))
                self.assertEqual(len(capture.requests), 2)
                from pal.bunshin.llm_admission import authorize_role_request
                _, generation = authorize_role_request(
                    {"preferred_endpoint_id": endpoint.endpoint_id},
                    {**params, "payload": {**body, "max_output_tokens": 64, "store": True},
                     "extra_body": {"store": True}})
                self.assertFalse(generation.payload["store"])
                self.assertNotIn("store", generation.extra_body)
                from dataclasses import replace
                from pal.llm.endpoint_spec import LLMEndpointSpec
                from pal.bunshin.llm_admission import _validate_auxiliary_operation
                gemini = replace(LLMEndpointSpec.from_value(endpoint),
                    endpoint_id="google-gemini-4-hydrogen", provider="google",
                    model_id="gemini-4-hydrogen", wire_shape="gemini_interactions",
                    base_url="https://generativelanguage.googleapis.com/v1beta")
                nested = {"model": "models/gemini-4-hydrogen", "contents": []}
                _validate_auxiliary_operation(gemini, "input_tokens", {"generateContentRequest": nested}, {})
                with self.assertRaises(RuntimeError):
                    _validate_auxiliary_operation(gemini, "input_tokens", {
                        "generateContentRequest": {**nested, "model": "models/another"}}, {})
                with self.assertRaises(RuntimeError):
                    _validate_auxiliary_operation(gemini, "compact", body, {})
            finally:
                proxy.close()
                server.close()
                await server.wait_closed()
                await cleanup_manager_endpoint(root)
                database.close()

        with tempfile.TemporaryDirectory() as directory:
            asyncio.run(scenario(Path(directory)))

    def test_retried_role_cannot_settle_the_previous_attempts_request(self) -> None:
        async def scenario(root: Path) -> None:
            database, manager = _manager(root)
            self.addCleanup(database.close)
            endpoint = _register_endpoint()
            pack = BunshinInvocationPack(invocation_id="session")
            state = BunshinRunState("session", "run-1", pack, assignment_id="assignment", attempt_id="first")
            manager.runs["run-1"] = state
            manager.llm_proxy.transport = _CapturingTransport()
            params = _params(endpoint)
            with patch.object(manager.role_gateway, "authorize", return_value={
                "assignment": {"session_id": "session"}, "attempt_id": "first",
            }):
                authorized = await manager._authorize_worker_broker_params(params)
                frames = [item async for item in manager.llm_transport_stream_frames(authorized)]
                self.assertTrue(frames)
                manager._unregister_broker_run("run-1", True)
                manager.runs["run-1"] = BunshinRunState("session", "run-1", pack, assignment_id="assignment", attempt_id="second")
                with self.assertRaises(PermissionError):
                    await manager._authorize_worker_broker_params(params)
                with self.assertRaises(PermissionError):
                    await anext(manager.llm_transport_stream_frames(authorized))
            with self.assertRaisesRegex(KeyError, "unknown LLM transport request receipt"):
                await manager.llm_usage_receipt(params)
            self.assertFalse(manager.llm_proxy.requests[params["request_id"]].usage_received)

        with tempfile.TemporaryDirectory() as directory:
            asyncio.run(scenario(Path(directory)))

    def test_refresh_drains_admitted_stream_and_preserves_the_next_transport(self) -> None:
        async def scenario(root: Path) -> None:
            database, manager = _manager(root)
            self.addCleanup(database.close)
            endpoint = _register_endpoint()
            manager.runs["run-1"] = BunshinRunState("session", "run-1", BunshinInvocationPack(invocation_id="session"))
            old, new = _CapturingTransport(), _CapturingTransport()
            manager.llm_proxy.transport = old
            stream = manager.llm_transport_stream_frames(_params(endpoint, request_id="old"))
            async for item in stream:
                if "frame" in item:
                    break
            with patch.object(old, "close", wraps=old.close) as close:
                retiring = asyncio.create_task(manager.refresh_llm_endpoints())
                try:
                    await asyncio.sleep(0)
                    self.assertIsNone(manager.llm_proxy.transport)
                    manager.llm_proxy.transport = new
                    frames = [item async for item in manager.llm_transport_stream_frames(_params(endpoint, request_id="new"))]
                    self.assertTrue(any("frame" in item for item in frames))
                    close.assert_not_called()
                finally:
                    await stream.aclose()
                    self.assertTrue((await asyncio.wait_for(retiring, 5))["refreshed"])
                close.assert_called_once_with()
            self.assertIs(manager.llm_proxy.transport, new)

        with tempfile.TemporaryDirectory() as directory:
            asyncio.run(scenario(Path(directory)))

    def test_role_budgets_do_not_rebuild_the_configured_endpoint_composition(self) -> None:
        async def scenario():
            with tempfile.TemporaryDirectory() as directory:
                database, manager = _manager(Path(directory))
                configured = _register_endpoint()
                capture = _CapturingTransport()

                class Port:
                    def frames(self, request):
                        yield from capture.frames(None, request)

                    def activate_endpoint(self, endpoint_id):
                        pass

                    def close(self):
                        pass

                direct = DirectEndpointTransport(lambda ep: None, sdk_transport=Port())
                manager.llm_proxy.transport = direct
                bound = direct.bind(configured)
                try:
                    for budget in (128, 256):
                        run_id = f"run-{budget}"
                        manager.runs[run_id] = BunshinRunState(
                            bunshin_id="bunshin", run_id=run_id,
                            pack=BunshinInvocationPack(invocation_id="bunshin", metadata={
                                "preferred_endpoint_id": configured.endpoint_id,
                                "max_output_tokens": budget,
                            }),
                        )
                        params = _params(with_role_output_budget(configured, budget), request_id=run_id)
                        params["run_id"] = run_id
                        params["payload"]["max_tokens"] = budget
                        events = [event async for event in manager.llm_transport_stream_frames(params)]
                        self.assertTrue(events)
                        self.assertIs(direct.bind(configured), bound)
                    self.assertEqual([req.payload["max_tokens"] for req in capture.requests], [128, 256])
                finally:
                    direct.close()
                    database.close()

        asyncio.run(scenario())

    def test_role_output_override_reaches_provider_without_changing_global_budget(self) -> None:
        async def scenario() -> None:
            with tempfile.TemporaryDirectory(prefix="pal-bunshin-output-override-") as tmp:
                root = Path(tmp)
                database, manager = _manager(root)
                _register_endpoint()
                endpoint = LLMEndpointRepository().upsert(
                    endpoint_id="openai-proxy-model", provider="openai", model_id="proxy-model", context_window=1_000_000,
                    max_output_tokens=12_288,
                )
                pack = BunshinInvocationPack(
                    invocation_id="bunshin-1",
                    metadata={"preferred_endpoint_id": endpoint.endpoint_id, "max_output_tokens": 65_535},
                )
                manager.runs["run-1"] = BunshinRunState(
                    bunshin_id="bunshin-1", run_id="run-1", pack=pack,
                )
                capture = _CapturingTransport()
                manager.llm_proxy.transport = capture
                server, _ = await start_manager_server(root, manager._handle_client)
                runtime = build_role_llm(
                    llm_authority="manager_proxy", runtime_root=root, run_id="run-1",
                    llm_repository=LLMEndpointRepository(), settings=RuntimeSettingRepository(),
                    config=RuntimeConfig.load(root), max_output_tokens_override=65_535,
                )
                request = LLMRequestIR(
                    messages=(LLMMessageIR(MessageRole.USER, (TextPartIR("small task"),)),),
                    tools=(),
                    policy=GenerationPolicyIR(max_output_tokens=65_535),
                    metadata={"preferred_endpoint_id": endpoint.endpoint_id},
                    logical_scope_id="bunshin:output-override",
                )
                try:
                    self.assertEqual(_resolve_bunshin_max_output_tokens(runtime, pack), 65_535)
                    await collect_generation(runtime.generate(request))
                    self.assertEqual(capture.requests[-1].payload["max_tokens"], 65_535)
                    runtime.refresh_llm_endpoints()
                    await collect_generation(runtime.generate(request))
                    self.assertEqual(capture.requests[-1].payload["max_tokens"], 65_535)
                    self.assertEqual(LLMEndpointRepository().get(endpoint.endpoint_id).max_output_tokens, 12_288)

                    # A role without a bound override still uses the resident limit.
                    manager.runs["run-2"] = BunshinRunState(
                        bunshin_id="bunshin-2", run_id="run-2",
                        pack=BunshinInvocationPack(invocation_id="bunshin-2"),
                    )
                    default_runtime = build_role_llm(
                        llm_authority="manager_proxy", runtime_root=root, run_id="run-2",
                        llm_repository=LLMEndpointRepository(), settings=RuntimeSettingRepository(),
                        config=RuntimeConfig.load(root),
                    )
                    try:
                        await collect_generation(default_runtime.generate(request))
                        self.assertEqual(capture.requests[-1].payload["max_tokens"], 12_288)
                    finally:
                        default_runtime.close()

                    # Worker-supplied payloads cannot exceed the Manager-bound budget.
                    scoped = with_role_output_budget(endpoint, 65_535)
                    proxy = ManagerProxyTransport(root, "run-1", request_timeout_seconds=2)
                    before = len(capture.requests)
                    with self.assertRaisesRegex(RuntimeError, "exceeds endpoint output authority"):
                        await asyncio.to_thread(lambda: list(proxy.frames(scoped, EncodedTransportRequest(
                            request_id="over-budget", wire_shape=WireShape.OPENAI_COMPLETION,
                            timeout_seconds=30, stream=True,
                            payload={"model": endpoint.model_id, "max_tokens": 65_536},
                        ))))
                    self.assertEqual(len(capture.requests), before)
                finally:
                    runtime.close()
                    server.close()
                    await server.wait_closed()
                    await cleanup_manager_endpoint(root)
                    database.close()

        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOXED": "0"}, clear=False):
            asyncio.run(scenario())

    def test_role_output_override_respects_context_window_and_smaller_budget(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal-bunshin-output-context-") as tmp:
            database, _manager_instance = _manager(Path(tmp))
            try:
                endpoint = _register_endpoint()
                self.assertEqual(with_role_output_budget(endpoint, 65_535).max_output_tokens, 8192)
                self.assertEqual(with_role_output_budget(endpoint, 256).max_output_tokens, 256)
                self.assertEqual(endpoint.max_output_tokens, 512)
            finally:
                database.close()

    def test_manager_owner_worker_preserves_frame_backpressure(self) -> None:
        class _BackpressureTransport:
            def __init__(self) -> None:
                self.produced = 0
                self.closed = threading.Event()

            def frames(self, _endpoint, request):
                request.stream_control.touch_network()
                try:
                    for sequence in range(100):
                        self.produced += 1
                        yield JSONFrame(sequence, {"sequence": sequence})
                finally:
                    self.closed.set()

        async def scenario() -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-backpressure-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            manager.runs["run-1"] = BunshinRunState(
                bunshin_id="bunshin-1",
                run_id="run-1",
                pack=BunshinInvocationPack(invocation_id="bunshin-1"),
            )
            transport = _BackpressureTransport()
            manager.llm_proxy.transport = transport  # type: ignore[assignment]
            stream = manager.llm_transport_stream_frames(
                _params(endpoint, request_id="backpressure")
            )

            item = await anext(stream)
            while "frame" not in item:
                item = await anext(stream)
            await asyncio.sleep(0.1)
            self.assertEqual(transport.produced, 1)

            await stream.aclose()
            self.assertTrue(await asyncio.to_thread(transport.closed.wait, 1.0))
            database.close()

        asyncio.run(scenario())

    def test_manager_consumes_and_closes_each_transport_on_one_owner_thread(self) -> None:
        class _ThreadRecordingTransport:
            def __init__(self) -> None:
                self.frame_thread_ids: list[int] = []
                self.close_thread_ids: list[int] = []

            def frames(self, _endpoint, request):
                request.stream_control.touch_network()
                try:
                    for sequence in range(3):
                        self.frame_thread_ids.append(threading.get_ident())
                        yield JSONFrame(sequence, {"sequence": sequence})
                finally:
                    self.close_thread_ids.append(threading.get_ident())

        async def scenario() -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-owner-thread-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            manager.runs["run-1"] = BunshinRunState(
                bunshin_id="bunshin-1",
                run_id="run-1",
                pack=BunshinInvocationPack(invocation_id="bunshin-1"),
            )
            transport = _ThreadRecordingTransport()
            manager.llm_proxy.transport = transport  # type: ignore[assignment]
            event_loop_thread = threading.get_ident()

            frames = [
                item
                async for item in manager.llm_transport_stream_frames(
                    _params(endpoint, request_id="stable-owner")
                )
            ]

            self.assertEqual(len([item for item in frames if "frame" in item]), 3)
            self.assertEqual(len(set(transport.frame_thread_ids)), 1)
            self.assertEqual(transport.close_thread_ids, transport.frame_thread_ids[:1])
            self.assertNotEqual(transport.frame_thread_ids[0], event_loop_thread)
            database.close()

        asyncio.run(scenario())

    def test_manager_process_bootstrap_binds_endpoint_database_read_only(self) -> None:
        root = Path(tempfile.mkdtemp(prefix="pal-bunshin-manager-database-"))
        writable = PalV2Database(db_path=root / "pal.sqlite3")
        writable.initialize((LLMEndpointModel, PalRuntimeSettingModel))
        RuntimeSettingRepository().set_active_llm_endpoint_id("glm-test")
        writable.close()

        manager_database = _open_runtime_database(root)
        try:
            self.assertEqual(
                RuntimeSettingRepository().get_active_llm_endpoint_id(),
                "glm-test",
            )
            self.assertTrue(manager_database.read_only)
        finally:
            manager_database.close()

    def test_direct_and_proxy_transports_receive_identical_provider_payloads(self) -> None:
        async def scenario() -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-transport-parity-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            manager.runs["run-1"] = BunshinRunState(
                bunshin_id="bunshin-1",
                run_id="run-1",
                pack=BunshinInvocationPack(invocation_id="bunshin-1"),
            )
            direct_capture = _CapturingTransport()
            proxy_capture = _CapturingTransport()
            manager.llm_proxy.transport = proxy_capture  # type: ignore[assignment]
            server, _ = await start_manager_server(root, manager._handle_client)
            request = LLMRequestIR(
                messages=(
                    LLMMessageIR(
                        MessageRole.USER,
                        (TextPartIR("same request"),),
                    ),
                ),
                tools=(),
                policy=GenerationPolicyIR(max_output_tokens=64),
                logical_scope_id="bunshin:parity",
            )
            try:
                direct = ShapeEndpointInvoker(transport=direct_capture)
                proxy = ShapeEndpointInvoker(
                    transport=ManagerProxyTransport(
                        root,
                        "run-1",
                        request_timeout_seconds=2,
                    )
                )
                direct_updates = await asyncio.to_thread(
                    lambda: list(direct.invoke_updates(endpoint, request))
                )
                proxy_updates = await asyncio.to_thread(
                    lambda: list(proxy.invoke_updates(endpoint, request))
                )

                self.assertEqual(
                    direct_capture.requests[0].payload,
                    proxy_capture.requests[0].payload,
                )
                self.assertEqual(
                    direct_capture.requests[0].extra_body,
                    proxy_capture.requests[0].extra_body,
                )
                direct_response = direct_updates[-1].response
                proxy_response = proxy_updates[-1].response
                self.assertEqual(direct_response.text, proxy_response.text)
                self.assertEqual(
                    direct_response.finish_reason,
                    proxy_response.finish_reason,
                )
                self.assertEqual(direct_response.usage, proxy_response.usage)
            finally:
                server.close()
                await server.wait_closed()
                await cleanup_manager_endpoint(root)
                database.close()

        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOXED": "0"}, clear=False):
            asyncio.run(scenario())

    def test_raw_proxy_stream_and_usage_receipt_are_end_to_end(self) -> None:
        async def scenario() -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-raw-transport-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            manager.runs["run-1"] = BunshinRunState(
                bunshin_id="bunshin-1",
                run_id="run-1",
                pack=BunshinInvocationPack(
                    invocation_id="bunshin-1",
                    metadata={"preferred_endpoint_id": endpoint.endpoint_id},
                ),
            )
            capture = _CapturingTransport()
            manager.llm_proxy.transport = capture  # type: ignore[assignment]
            server, _ = await start_manager_server(root, manager._handle_client)
            try:
                proxy = ManagerProxyTransport(root, "run-1", request_timeout_seconds=2)
                request = EncodedTransportRequest(
                    request_id="request-1",
                    wire_shape=WireShape.OPENAI_COMPLETION,
                    timeout_seconds=30,
                    payload={"model": endpoint.model_id, "max_tokens": 64},
                    stream=True,
                )
                frames = await asyncio.to_thread(
                    lambda: list(proxy.frames(endpoint, request))
                )
                self.assertEqual([frame.sequence for frame in frames], [0, 1])
                self.assertEqual(len(capture.requests), 1)

                await asyncio.to_thread(
                    proxy.report_usage,
                    endpoint,
                    request_id="request-1",
                    usage=LLMUsageIR(
                        input_tokens=7,
                        output_tokens=2,
                        reported=True,
                    ),
                    provider_response_count=1,
                )
                record = manager.llm_proxy.requests["request-1"]
                self.assertTrue(record.transport_terminal)
                self.assertTrue(record.usage_received)
                duplicate = await manager.llm_usage_receipt(
                    {
                        "run_id": "run-1",
                        "request_id": "request-1",
                        "endpoint_id": endpoint.endpoint_id,
                        "model_id": endpoint.model_id,
                        "provider": endpoint.provider,
                        "provider_response_count": 1,
                        "usage": dict(
                            LLMUsageIR(
                                input_tokens=7,
                                output_tokens=2,
                                reported=True,
                            ).__dict__
                        ),
                    }
                )
                self.assertTrue(duplicate["duplicate"])
                self.assertEqual(
                    manager.llm_proxy.usage.snapshot()["successful_request_count"],
                    1,
                )
                with self.assertRaisesRegex(ValueError, "changed its payload"):
                    await manager.llm_usage_receipt(
                        {
                            "run_id": "run-1",
                            "request_id": "request-1",
                            "endpoint_id": endpoint.endpoint_id,
                            "model_id": endpoint.model_id,
                            "provider": endpoint.provider,
                            "provider_response_count": 1,
                            "usage": dict(
                                LLMUsageIR(
                                    input_tokens=7,
                                    output_tokens=3,
                                    reported=True,
                                ).__dict__
                            ),
                        }
                    )
            finally:
                server.close()
                await server.wait_closed()
                await cleanup_manager_endpoint(root)
                database.close()

        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOXED": "0"}, clear=False):
            asyncio.run(scenario())

    def test_failed_and_cancelled_receipts_settle_cost_once(self) -> None:
        async def scenario(status: str) -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-attempt-receipt-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            manager.runs["run-1"] = BunshinRunState(
                bunshin_id="bunshin-1", run_id="run-1",
                pack=BunshinInvocationPack(invocation_id="bunshin-1",
                    metadata={"preferred_endpoint_id": endpoint.endpoint_id}),
            )
            manager.llm_proxy.transport = _CapturingTransport()
            server, _ = await start_manager_server(root, manager._handle_client)
            try:
                from pal.llm.attempts import LLMAttemptResult
                from pal.llm.usage_normalization import usage_from_mapping
                proxy = ManagerProxyTransport(root, "run-1", request_timeout_seconds=2)
                request = EncodedTransportRequest(
                    request_id="failed-receipt", wire_shape=WireShape.OPENAI_COMPLETION,
                    timeout_seconds=30, payload={"model": endpoint.model_id}, stream=True,
                )
                await asyncio.to_thread(lambda: list(proxy.frames(endpoint, request)))
                attempt = LLMAttemptResult(
                    attempt_id=request.request_id, endpoint_id=endpoint.endpoint_id,
                    model_id=endpoint.model_id, provider=endpoint.provider, status=status,
                    usage=usage_from_mapping({"prompt_tokens": 7, "cost": 0.125}),
                    provider_generation_id="failed-generation", actual_provider="fixture",
                )
                await asyncio.to_thread(proxy.report_attempt, endpoint, attempt)
                await asyncio.to_thread(proxy.report_attempt, endpoint, attempt)
                snapshot = manager.llm_proxy.usage.snapshot()
                self.assertEqual(snapshot["cost"], 0.125)
                self.assertTrue(snapshot["cost_complete"])
                self.assertEqual(snapshot["cache_partition_unknown_attempt_count"], 1)
                self.assertEqual(snapshot["failed_attempt_count"], 1)
                self.assertEqual(snapshot["successful_request_count"], 0)
                self.assertTrue(manager.llm_proxy.requests[request.request_id].usage_received)
            finally:
                server.close()
                await server.wait_closed()
                await cleanup_manager_endpoint(root)
                database.close()

        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOXED": "0"}, clear=False):
            for status in ("failed", "cancelled"):
                with self.subTest(status=status):
                    asyncio.run(scenario(status))

    def test_stale_endpoint_is_rejected_before_provider_invocation(self) -> None:
        async def scenario(changed_field: str) -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-stale-endpoint-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            if changed_field == "transport":
                endpoint.wire_shape = "openai_response"
                endpoint.save()
            manager.runs["run-1"] = BunshinRunState(
                bunshin_id="bunshin-1",
                run_id="run-1",
                pack=BunshinInvocationPack(
                    invocation_id="bunshin-1",
                    metadata={"preferred_endpoint_id": endpoint.endpoint_id},
                ),
            )
            capture = _CapturingTransport()
            manager.llm_proxy.transport = capture  # type: ignore[assignment]
            server, _ = await start_manager_server(root, manager._handle_client)
            try:
                old_endpoint = LLMEndpointModel(**dict(endpoint.__data__))
                LLMEndpointRepository().upsert(
                    **{
                        **{
                            key: value
                            for key, value in old_endpoint.__data__.items()
                            if key not in {"created_at", "updated_at"}
                        },
                        changed_field: "websocket" if changed_field == "transport" else "http://changed.invalid/v1",
                    }
                )
                proxy = ManagerProxyTransport(root, "run-1", request_timeout_seconds=2)
                with self.assertRaises(LLMEndpointSpecStaleError):
                    await asyncio.to_thread(
                        lambda: list(
                            proxy.frames(
                                old_endpoint,
                                EncodedTransportRequest(
                                    request_id="stale-request",
                                    wire_shape=WireShape(old_endpoint.wire_shape),
                                    timeout_seconds=30,
                                    payload={"model": "proxy-model", "max_tokens": 64},
                                    stream=True,
                                ),
                            )
                        )
                    )
                self.assertEqual(capture.requests, [])
            finally:
                server.close()
                await server.wait_closed()
                await cleanup_manager_endpoint(root)
                database.close()

        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOXED": "0"}, clear=False):
            for changed_field in ("base_url", "transport"):
                with self.subTest(changed_field=changed_field):
                    asyncio.run(scenario(changed_field))

    def test_duplicate_transport_request_id_never_reinvokes_provider(self) -> None:
        async def scenario() -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-request-replay-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            manager.runs["run-1"] = BunshinRunState(
                bunshin_id="bunshin-1",
                run_id="run-1",
                pack=BunshinInvocationPack(invocation_id="bunshin-1"),
            )
            capture = _CapturingTransport()
            manager.llm_proxy.transport = capture  # type: ignore[assignment]

            first = [
                item
                async for item in manager.llm_transport_stream_frames(
                    _params(endpoint, request_id="same-id")
                )
            ]
            self.assertTrue(first)
            with self.assertRaisesRegex(RuntimeError, "already used"):
                _ = [
                    item
                    async for item in manager.llm_transport_stream_frames(
                        _params(endpoint, request_id="same-id")
                    )
                ]
            self.assertEqual(len(capture.requests), 1)
            database.close()

        asyncio.run(scenario())

    def test_manager_rejects_encoded_authority_bypasses_before_provider(self) -> None:
        async def scenario() -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-transport-authority-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            state = BunshinRunState(
                bunshin_id="bunshin-1",
                run_id="run-1",
                pack=BunshinInvocationPack(invocation_id="bunshin-1"),
            )
            manager.runs["run-1"] = state
            capture = _CapturingTransport()
            manager.llm_proxy.transport = capture  # type: ignore[assignment]

            changed_model = _params(endpoint, request_id="changed-model")
            changed_model["payload"] = {
                "model": "different-model",
                "max_tokens": 64,
            }
            excessive_output = _params(endpoint, request_id="excessive-output")
            excessive_output["payload"] = {
                "model": endpoint.model_id,
                "max_tokens": 513,
            }
            extra_body_override = _params(endpoint, request_id="extra-override")
            extra_body_override["extra_body"] = {"model": "different-model"}
            nested_extra_body = _params(endpoint, request_id="nested-extra")
            nested_extra_body["payload"] = {
                "model": endpoint.model_id,
                "max_tokens": 64,
                "extra_body": {"max_tokens": 999},
            }

            for params in (
                changed_model,
                excessive_output,
                extra_body_override,
                nested_extra_body,
            ):
                with self.assertRaises(RuntimeError):
                    _ = [
                        item
                        async for item in manager.llm_transport_stream_frames(params)
                    ]

            state.status = "completed"
            with self.assertRaisesRegex(RuntimeError, "terminal"):
                _ = [
                    item
                    async for item in manager.llm_transport_stream_frames(
                        _params(endpoint, request_id="terminal-run")
                    )
                ]
            self.assertEqual(capture.requests, [])
            database.close()

        asyncio.run(scenario())

    def test_consumer_cancel_closes_proxy_and_manager_provider_lease(self) -> None:
        async def scenario() -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-proxy-cancel-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            manager.runs["run-1"] = BunshinRunState(
                bunshin_id="bunshin-1",
                run_id="run-1",
                pack=BunshinInvocationPack(invocation_id="bunshin-1"),
            )
            capture = _CapturingTransport(block=True)
            manager.llm_proxy.transport = capture  # type: ignore[assignment]
            server, _ = await start_manager_server(root, manager._handle_client)
            try:
                proxy = ManagerProxyTransport(root, "run-1", request_timeout_seconds=2)
                control = LLMStreamControl()
                iterator = proxy.frames(
                    endpoint,
                    EncodedTransportRequest(
                        request_id="cancel-request",
                        wire_shape=WireShape.OPENAI_COMPLETION,
                        timeout_seconds=30,
                        payload={"model": endpoint.model_id, "max_tokens": 64},
                        stream=True,
                        stream_control=control,
                    ),
                )
                pending = asyncio.create_task(asyncio.to_thread(next, iterator))
                self.assertTrue(
                    await asyncio.to_thread(capture.started.wait, 1.0)
                )
                for _ in range(100):
                    if control.provider_started:
                        break
                    await asyncio.sleep(0.01)
                self.assertTrue(control.provider_started)
                control.cancel("test_cancel")
                with self.assertRaises(Exception):
                    await asyncio.wait_for(pending, timeout=2)
                self.assertTrue(
                    await asyncio.to_thread(capture.cancelled.wait, 1.0)
                )
            finally:
                server.close()
                await server.wait_closed()
                await cleanup_manager_endpoint(root)
                database.close()

        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOXED": "0"}, clear=False):
            asyncio.run(scenario())

    def test_pre_cancelled_proxy_request_never_reaches_manager(self) -> None:
        async def scenario() -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-pre-cancel-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            manager.runs["run-1"] = BunshinRunState(
                bunshin_id="bunshin-1",
                run_id="run-1",
                pack=BunshinInvocationPack(invocation_id="bunshin-1"),
            )
            capture = _CapturingTransport()
            manager.llm_proxy.transport = capture  # type: ignore[assignment]
            server, _ = await start_manager_server(root, manager._handle_client)
            try:
                proxy = ManagerProxyTransport(root, "run-1", request_timeout_seconds=2)
                control = LLMStreamControl()
                control.cancel("test_pre_cancel")
                request = EncodedTransportRequest(
                    request_id="pre-cancelled-request",
                    wire_shape=WireShape.OPENAI_COMPLETION,
                    timeout_seconds=30,
                    payload={"model": endpoint.model_id, "max_tokens": 64},
                    stream=True,
                    stream_control=control,
                )
                with self.assertRaises(LLMStreamCancelledError):
                    await asyncio.to_thread(
                        lambda: list(proxy.frames(endpoint, request))
                    )
                self.assertEqual(capture.requests, [])
                self.assertNotIn(
                    "pre-cancelled-request",
                    manager.llm_proxy.requests,
                )
            finally:
                server.close()
                await server.wait_closed()
                await cleanup_manager_endpoint(root)
                database.close()

        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOXED": "0"}, clear=False):
            asyncio.run(scenario())

    def test_failure_after_remote_provider_start_is_never_retryable_without_control(self) -> None:
        async def scenario() -> None:
            root = Path(tempfile.mkdtemp(prefix="pal-bunshin-provider-start-"))
            database, manager = _manager(root)
            endpoint = _register_endpoint()
            manager.runs["run-1"] = BunshinRunState(
                bunshin_id="bunshin-1",
                run_id="run-1",
                pack=BunshinInvocationPack(invocation_id="bunshin-1"),
            )
            manager.llm_proxy.transport = _FailingAfterStartTransport()  # type: ignore[assignment]
            server, _ = await start_manager_server(root, manager._handle_client)
            try:
                proxy = ManagerProxyTransport(root, "run-1", request_timeout_seconds=2)
                request = EncodedTransportRequest(
                    request_id="provider-started-request",
                    wire_shape=WireShape.OPENAI_COMPLETION,
                    timeout_seconds=30,
                    payload={"model": endpoint.model_id, "max_tokens": 64},
                    stream=False,
                )
                with self.assertRaises(LLMProviderStartedError):
                    await asyncio.to_thread(
                        lambda: list(proxy.frames(endpoint, request))
                    )
            finally:
                server.close()
                await server.wait_closed()
                await cleanup_manager_endpoint(root)
                database.close()

        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOXED": "0"}, clear=False):
            asyncio.run(scenario())


if __name__ == "__main__":
    unittest.main()
