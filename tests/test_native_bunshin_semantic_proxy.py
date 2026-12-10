"""The Manager-side semantic broker uses the native provider service."""
import asyncio
from dataclasses import replace
from types import SimpleNamespace

import pytest

from pal.bunshin.manager_replay_ledger import ReplayLedger
from pal.bunshin.semantic_identity import NativeSemanticIdentityPolicy, PORTABLE_IDENTITY_POLICY, PortableSemanticIdentityPolicy
from pal.bunshin.semantic_metadata import NativeSemanticMetadataPolicy, PORTABLE_METADATA_POLICY, PortableSemanticMetadataPolicy
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.endpoint_spec import endpoint_spec_fingerprint
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR, WireShape
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeModelHost
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
from pal.llm.serde import request_to_payload, response_from_payload
from pal.llm.shapes import codec_for_shape
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_vision_projection import LocalImageProvider


@pytest.mark.parametrize("join_refusal", [False, True])
def test_semantic_broker_native_generation_receipts_and_scope(native_module, monkeypatch, tmp_path, join_refusal):
    import pal.bunshin.llm_admission as admission
    from pal.bunshin.llm_admission import authorize_role_semantic_request
    from pal.bunshin.llm_proxy import LLMProxyError
    from pal.bunshin.llm_semantic_proxy import NativeSemanticBroker

    fixture = LocalImageProvider(WireShape.OPENAI_RESPONSE)
    host = NativeModelHost(native_module)
    EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(SecretRef("fixture"), "synthetic-key")
    monkeypatch.delenv("fixture", raising=False)
    spec = endpoint("route", "vision", transport="http", base_url=fixture.url, credential_ref="fixture", supports_streaming=True)
    monkeypatch.setattr(admission, "LLMEndpointRepository", lambda: SimpleNamespace(get=lambda name: spec))
    monkeypatch.setattr(admission, "RuntimeSettingRepository", lambda: SimpleNamespace(get_active_llm_endpoint_id=lambda: "route"))

    def forbidden(*_, **__):
        pytest.fail("semantic broker cannot invoke portable credentials, transport or codec")

    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    broker = None
    base = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="u"),), (),
                         GenerationPolicyIR(128), metadata={"bunshin_run_id": "worker", "turn_id": "pal:resident"})

    def command(request, identity, attempt="attempt"):
        return authorize_role_semantic_request({"preferred_endpoint_id": "route"}, {
            "run_id": "role", "request_id": identity, "endpoint_id": "route", "operation": "generate",
            "wire_shape": "openai_response", "endpoint_spec_fingerprint": endpoint_spec_fingerprint(spec),
            "request": request_to_payload(request), "timeout_seconds": 4, "stream": False,
        }, run_id="role", attempt_id=attempt)

    try:
        host.configure_secrets(tmp_path)
        from pal.llm.native_usage import NativeUsageLedger
        broker = NativeSemanticBroker(invoker, usage=NativeUsageLedger(host, scope="bunshin_manager_transport"),
                                      replay_ledger=ReplayLedger.native(native_module), metadata_policy=NativeSemanticMetadataPolicy(native_module), identity_policy=NativeSemanticIdentityPolicy(native_module))
        monkeypatch.setattr("pal.bunshin.manager_replay_proofs._portable_digest", forbidden)
        monkeypatch.setattr(invoker.transport, "frames", forbidden)
        monkeypatch.setattr(type(codec_for_shape(WireShape.OPENAI_RESPONSE)), "encode", forbidden)

        async def run(command, *, retain_live=False):
            if not retain_live:
                return [event async for event in broker.stream(command)]
            import contextlib
            async with contextlib.aclosing(broker.stream(command)) as stream:
                first_event = await anext(stream)
                broker.retain_scopes(set())
                assert broker.health()["llm_semantic_active_count"] == 1
                assert broker.health()["llm_semantic_request_count"] == 1
                with pytest.raises(LLMProxyError, match="already used"):
                    await anext(broker.stream(command))
                return [first_event, *[event async for event in stream]]

        if join_refusal:
            joined = broker.replay_ledger.join

            def refuse_after_join(identity):
                joined(identity)
                raise LLMProxyError("fixture receipt observation refused", kind="local_state")

            monkeypatch.setattr(broker.replay_ledger, "join", refuse_after_join)
            with pytest.raises(LLMProxyError, match="fixture receipt observation refused") as failure:
                asyncio.run(run(command(base, "first"), retain_live=True))
            assert failure.value.provider_started
            assert failure.value.kind == "local_state" and len(fixture.requests) == 1
            assert broker.health()["llm_semantic_active_count"] == 0
            return

        first = asyncio.run(run(command(base, "first"), retain_live=True))
        assert broker.health()["llm_semantic_active_count"] == 0
        assert first[0] == {"event": "provider_started"}
        assert first[-1]["delta_kind"] == "state"
        assert first[-1]["sequence"] == 0
        response = response_from_payload(first[-1]["response"])
        assert response.text == "ok" and response.message.replay is not None
        request = replace(base, messages=(*base.messages, response.message,
            LLMMessageIR(MessageRole.USER, (TextPartIR("next"),), message_id="u2")))
        second = asyncio.run(run(command(request, "second")))
        assert second[-1]["response"]["message"]["parts"] == first[-1]["response"]["message"]["parts"]
        assert len(fixture.requests) == 2
        assert fixture.headers[-1]["Authorization"] == "Bearer synthetic-key"
        with pytest.raises(LLMProxyError, match="no Manager-owned receipt"):
            asyncio.run(run(command(request, "cross-scope", attempt="different")))
        forged = replace(response.message, parts=(TextPartIR("forged"),))
        with pytest.raises(LLMProxyError, match="no Manager-owned receipt"):
            asyncio.run(run(command(replace(request, messages=(*base.messages, forged)), "forged")))
        with pytest.raises(LLMProxyError, match="already used"):
            asyncio.run(run(command(base, "first")))
        assert len(fixture.requests) == 2
        # Only Manager-selected restart authority can seed a new attempt.
        restored = command(request, "restored", attempt="different")
        broker.seed_scope(restored.request.logical_scope_id, (response.message,))
        assert asyncio.run(run(restored))[-1]["response"]["message"]["parts"] == first[-1]["response"]["message"]["parts"]
        broker.retain_scopes({restored.request.logical_scope_id})
        assert broker.health()["llm_semantic_replay_proof_count"] == 2  # restored proof and new accepted reply
        assert not broker.has_seeded_scope(command(base, "unused").request.logical_scope_id)
        assert len(fixture.requests) == 3
        usage = broker.usage.snapshot()
        assert usage["successful_request_count"] == 3
        assert usage["provider_response_count"] == 3
    finally:
        if broker is not None:
            broker.close()
        else:
            invoker.close()
        fixture.close()


def test_semantic_role_gateway_rejects_raw_wire_and_wrong_attempt(native_module, monkeypatch, tmp_path):
    from pal.bunshin.llm_semantic_proxy import NativeSemanticBroker
    from pal.bunshin.ipc import (BunshinRoleGatewayClient, LLM_SEMANTIC_STREAM_METHOD,
        LLM_TRANSPORT_STREAM_METHOD, start_role_gateway_server, cleanup_role_gateway_endpoint)
    from pal.bunshin.manager import BunshinRunState
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
    from pal.shared import BunshinInvocationPack
    from tests.test_bunshin_llm_transport import _manager

    fixture = LocalImageProvider(WireShape.OPENAI_RESPONSE)
    database, manager = _manager(tmp_path)
    host = NativeModelHost(native_module)
    EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(SecretRef("fixture"), "synthetic-key")
    monkeypatch.delenv("fixture", raising=False)

    def forbidden(*_, **__):
        pytest.fail("role gateway cannot use Python provider transport or credentials")

    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    model = endpoint("openai-vision", "vision", transport="http", base_url=fixture.url, credential_ref="fixture", supports_streaming=False)
    configured = LLMEndpointRepository().upsert(**LLMEndpointSpec.from_value(model).to_payload())
    RuntimeSettingRepository().set_active_llm_endpoint_id(configured.endpoint_id)
    manager.runs["run"] = BunshinRunState("session", "run",
        BunshinInvocationPack(invocation_id="session", metadata={"preferred_endpoint_id": configured.endpoint_id}),
        assignment_id="assignment", attempt_id="attempt")

    def authorize(token):
        if token != "synthetic-role-token":
            raise PermissionError("invalid assignment token")
        return {"assignment": {"session_id": "session"}, "attempt_id": "attempt"}

    monkeypatch.setattr(manager.role_gateway, "authorize", authorize)
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("fixture"),)),), (), GenerationPolicyIR(128))
    params = {"run_id": "run", "request_id": "semantic", "endpoint_id": configured.endpoint_id,
              "endpoint_spec_fingerprint": endpoint_spec_fingerprint(configured), "wire_shape": "openai_response",
              "operation": "generate", "stream": False, "timeout_seconds": 5, "request": request_to_payload(request)}

    async def run():
        host.configure_secrets(tmp_path)
        manager.native_semantic_broker = NativeSemanticBroker(invoker, usage=manager.llm_proxy.usage, replay_ledger=ReplayLedger.portable(), metadata_policy=PORTABLE_METADATA_POLICY, identity_policy=PORTABLE_IDENTITY_POLICY)
        server, _ = await start_role_gateway_server(tmp_path, manager._handle_role_client)
        client = BunshinRoleGatewayClient(tmp_path, "synthetic-role-token", request_timeout_seconds=5)
        denied = BunshinRoleGatewayClient(tmp_path, "invalid-token", request_timeout_seconds=5)

        def stream(client, method, payload):
            return list(client.stream_sync(method, payload))

        try:
            with pytest.raises(RuntimeError):
                await asyncio.to_thread(stream, denied, LLM_SEMANTIC_STREAM_METHOD, params)
            with pytest.raises(RuntimeError, match="encoded provider wire"):
                await asyncio.to_thread(stream, client, LLM_TRANSPORT_STREAM_METHOD, params)
            assert not fixture.requests
            events = await asyncio.to_thread(stream, client, LLM_SEMANTIC_STREAM_METHOD, params)
            assert events[0] == {"event": "provider_started"}
            assert response_from_payload(events[-1]["response"]).text == "ok"
            assert len(fixture.requests) == 1
            from pal.bunshin.llm_semantic_client import ManagerSemanticInvoker
            from pal.bunshin.ipc import ROLE_GATEWAY_TOKEN_ENV, BUNSHIN_NATIVE_MODEL_RPC_ENV
            from pal.bunshin.runner_components.runtime_build import build_role_llm
            from pal.llm.contracts import collect_generation
            from pal.core.runtime_config import RuntimeConfig
            monkeypatch.setenv(ROLE_GATEWAY_TOKEN_ENV, "synthetic-role-token")
            monkeypatch.setenv(BUNSHIN_NATIVE_MODEL_RPC_ENV, "1")
            monkeypatch.setattr(type(codec_for_shape(WireShape.OPENAI_RESPONSE)), "encode", forbidden)
            from pal.bunshin.native_role_model_data import NativeRoleModelData
            from pal.llm.native_usage import NativeUsageLedger
            data = NativeRoleModelData(native_module, database.db_path)
            runtime = build_role_llm(llm_authority="manager_proxy", runtime_root=tmp_path, run_id="run",
                llm_repository=data.endpoint_repository, settings=data.settings_repository,
                config=RuntimeConfig(runtime_root=tmp_path), role_model_capture=data.capture(), native_role_model=data)
            assert runtime is not None and isinstance(runtime.endpoint_invoker, ManagerSemanticInvoker)
            assert isinstance(runtime.usage_ledger, NativeUsageLedger)
            try:
                assert runtime.prepare_generation_plan(request) is None
                result = await collect_generation(runtime.generate(request))
                assert result.response.text == "ok"
                observed = runtime.usage_ledger.snapshot()
                assert observed["successful_request_count"] == 1
                assert observed["provider_response_count"] == 1
            finally:
                runtime.close()
            assert len(fixture.requests) == 2
            manager.runs["run"].attempt_id = "other"
            with pytest.raises(RuntimeError, match="current broker attempt"):
                await asyncio.to_thread(stream, client, LLM_SEMANTIC_STREAM_METHOD, {**params, "request_id": "other"})
            assert len(fixture.requests) == 2
            assert manager.llm_proxy.usage.snapshot()["successful_request_count"] == 2
        finally:
            server.close()
            await server.wait_closed()
            await cleanup_role_gateway_endpoint(tmp_path)
            await manager.native_semantic_broker.aclose()
            manager.native_semantic_broker = None

    try:
        asyncio.run(run())
    finally:
        invoker.close()
        database.close()
        fixture.close()


def test_semantic_broker_native_count_and_compact(native_module, monkeypatch, tmp_path):
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    import json
    import threading
    import pal.bunshin.llm_admission as admission
    from pal.bunshin.llm_admission import authorize_role_semantic_request
    from pal.bunshin.llm_proxy import LLMProxyError
    from pal.bunshin.llm_semantic_proxy import NativeSemanticBroker

    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append((self.path, self.headers["Authorization"], json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            result = ({"input_tokens": 31} if self.path.endswith("/input_tokens") else
                      {"output": [{"type": "compaction", "encrypted_content": "fictional"}],
                       "usage": {"input_tokens": 31, "output_tokens": 5}})
            body = json.dumps(result).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    store.set_secret(SecretRef("fixture"), "synthetic-key")
    monkeypatch.delenv("fixture", raising=False)
    spec = endpoint("route", "gpt-6.2-sol", transport="http", base_url="https://api.openai.com/v1",
                    credential_ref="fixture", supports_streaming=False)
    monkeypatch.setattr(admission, "LLMEndpointRepository", lambda: SimpleNamespace(get=lambda name: spec))

    def forbidden(*_, **__):
        pytest.fail("semantic auxiliary cannot use Python provider codec, credentials or transport")

    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    broker = None
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("fixture"),)),), (), GenerationPolicyIR(128))
    common = {"run_id": "run", "endpoint_id": "route", "endpoint_spec_fingerprint": endpoint_spec_fingerprint(spec),
              "wire_shape": "openai_response", "stream": False, "timeout_seconds": 5, "request": request_to_payload(request)}

    def command(request_id, operation, **options):
        return authorize_role_semantic_request({"preferred_endpoint_id": "route"},
            {**common, "request_id": request_id, "operation": operation, **options}, run_id="run", attempt_id="attempt")

    async def call(command):
        return [event async for event in broker.stream(command)]

    try:
        host.configure_secrets(tmp_path)
        prepare = host.prepare_endpoint_plan
        monkeypatch.setattr(host, "prepare_endpoint_plan",
            lambda config: prepare(replace(config, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
        monkeypatch.setattr(invoker.transport, "frames", forbidden)
        monkeypatch.setattr(type(codec_for_shape(WireShape.OPENAI_RESPONSE)), "encode", forbidden)
        broker = NativeSemanticBroker(invoker, replay_ledger=ReplayLedger.portable(), metadata_policy=PORTABLE_METADATA_POLICY, identity_policy=PORTABLE_IDENTITY_POLICY)
        count = asyncio.run(call(command("count", "input_tokens")))
        assert count[-1] == {"event": "semantic_count", "input_tokens": 31}
        compact = asyncio.run(call(command("compact", "compact", compact_target=1024)))
        assert compact[-1]["event"] == "semantic_compact"
        assert compact[-1]["output"] == [{"type": "compaction", "encrypted_content": "fictional"}]
        assert [row[:2] for row in seen] == [("/v1/responses/input_tokens", "Bearer synthetic-key"),
                                              ("/v1/responses/compact", "Bearer synthetic-key")]
    finally:
        if broker is not None:
            broker.close()
        else:
            invoker.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("owned_retry", [False, True])
def test_semantic_worker_streams_typed_tool_receipts(native_module, monkeypatch, tmp_path, owned_retry):
    from pal.bunshin.llm_semantic_proxy import NativeSemanticBroker
    import json
    import threading
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from pal.bunshin.ipc import ROLE_GATEWAY_TOKEN_ENV, start_role_gateway_server, cleanup_role_gateway_endpoint
    from pal.bunshin.llm_semantic_client import ManagerSemanticInvoker
    from pal.bunshin.manager import BunshinRunState
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
    from pal.llm.ir import LLMFinishReason, LLMResponseDeltaKind
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.contracts import collect_generation
    from pal.core.runtime_config import RuntimeConfig
    from pal.shared import BunshinInvocationPack
    from pal.shared.tool_protocol import ToolDefinitionIR
    from tests.test_bunshin_llm_transport import _manager

    requests = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            if (owned_retry and len(requests) == 1) or len(requests) > (2 if owned_retry else 1):
                body = json.dumps({"error": {"code": "rate_limit_fixture", "type": "rate_limit_error",
                                             "message": "private fixture diagnostic"}}).encode()
                self.send_response(429)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            frames = [{"id": "fixture", "model": "vision", "choices": [{"index": 0, "delta": {
                        "role": "assistant", "content": "checking", "tool_calls": [{"index": 0, "id": "fixture-call",
                        "type": "function", "function": {"name": "echo", "arguments": "{\"value\":1}"}}]}}]},
                      {"choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}]},
                      {"choices": [], "usage": {"prompt_tokens": 10, "completion_tokens": 3}}]
            body = ("".join("data: " + json.dumps(frame) + "\n\n" for frame in frames) + "data: [DONE]\n\n").encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    provider = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=provider.serve_forever, daemon=True)
    thread.start()
    database, manager = _manager(tmp_path)
    host = NativeModelHost(native_module)
    EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(SecretRef("fixture"), "synthetic-key")
    monkeypatch.delenv("fixture", raising=False)
    spec = endpoint("openai-vision", "vision", transport="http", wire_shape="openai_completion",
                    base_url=f"http://127.0.0.1:{provider.server_port}/v1", credential_ref="fixture", supports_streaming=True)
    configured = LLMEndpointRepository().upsert(**LLMEndpointSpec.from_value(spec).to_payload())
    RuntimeSettingRepository().set_active_llm_endpoint_id(configured.endpoint_id)
    manager.runs["run"] = BunshinRunState("session", "run", BunshinInvocationPack(invocation_id="session",
        metadata={"preferred_endpoint_id": configured.endpoint_id}), assignment_id="assignment", attempt_id="attempt")
    monkeypatch.setattr(manager.role_gateway, "authorize", lambda token: {"assignment": {"session_id": "session"}, "attempt_id": "attempt"})
    monkeypatch.setenv(ROLE_GATEWAY_TOKEN_ENV, "synthetic-token")
    host.configure_secrets(tmp_path)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: pytest.fail("portable key resolution")),
        native_model_host=host, native_model_auto=True, native_model_required=owned_retry,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("question"),)),),
        (ToolDefinitionIR("echo", "fixture", {"type": "object"}),), GenerationPolicyIR(128))
    from pal.bunshin.semantic_receipts import bind_native_semantic_receipt_factory, bind_native_semantic_auxiliary_factory
    worker = ManagerSemanticInvoker(tmp_path, "run", receipt_guard_factory=bind_native_semantic_receipt_factory(native_module),
        auxiliary_guard_factory=bind_native_semantic_auxiliary_factory(native_module))
    submissions = []
    attempts = []

    async def run():
        native_runtime = (LLMRuntime(EndpointResolver(endpoints=(configured,)), RuntimeSettingRepository(),
            endpoint_invoker=invoker, config=RuntimeConfig(runtime_root=tmp_path), usage_ledger=manager.llm_proxy.usage)
            if owned_retry else None)
        manager.native_semantic_broker = NativeSemanticBroker(invoker, usage=manager.llm_proxy.usage, runtime=native_runtime, replay_ledger=ReplayLedger.portable(), metadata_policy=PORTABLE_METADATA_POLICY, identity_policy=PORTABLE_IDENTITY_POLICY)
        server, _ = await start_role_gateway_server(tmp_path, manager._handle_role_client)
        try:
            worker.configure_attempt_sink(attempts.append)
            updates = await asyncio.to_thread(lambda: list(worker.invoke_updates(configured, request,
                timeout_seconds=4, submission_sink=submissions.append)))
            assert any(update.delta_kind is LLMResponseDeltaKind.TEXT and update.text_delta == "checking" for update in updates)
            assert any(update.delta_kind is LLMResponseDeltaKind.TOOL_CALL and update.tool_call.call_id == "fixture-call" for update in updates)
            terminal = updates[-1]
            assert terminal.delta_kind is LLMResponseDeltaKind.STATE
            assert terminal.response.finish_reason is LLMFinishReason.TOOL_CALLS
            assert terminal.response.tool_calls[0].arguments == {"value": 1}
            assert len(submissions) == 1
            assert len(attempts) == (2 if owned_retry else 1)
            assert len(requests) == (2 if owned_retry else 1)
            assert manager.llm_proxy.usage.snapshot()["provider_response_count"] == 1
            if owned_retry:
                assert requests[0] == requests[1]
                assert [attempt.status for attempt in attempts] == ["failed", "success"]
                assert attempts[1].attempt_id == attempts[0].attempt_id + "-retry-1"
                assert submissions[0].request_id == attempts[1].attempt_id
                assert manager.llm_proxy.usage.snapshot()["failed_attempt_count"] == 1
                # The semantic role may not repeat the Manager's exhausted
                # logical request, even though the final rejection is 429.
                worker_runtime = LLMRuntime(EndpointResolver(endpoints=(configured,)), RuntimeSettingRepository(),
                    endpoint_invoker=worker, config=RuntimeConfig(runtime_root=tmp_path))
                result = await collect_generation(worker_runtime.generate(request))
                assert result.response.finish_reason is LLMFinishReason.ERROR
                assert len(requests) == 5  # two for the first, three for the exhausted second
                assert manager.llm_proxy.usage.snapshot()["failed_attempt_count"] == 4
                assert worker_runtime.usage_ledger.snapshot()["failed_attempt_count"] == 3
                worker_runtime.close()
            else:
                from pal.llm.transport_contracts import LLMHTTPTransportError, LLMStreamControl
                control = LLMStreamControl()
                with pytest.raises(LLMHTTPTransportError) as failure:
                    await asyncio.to_thread(lambda: list(worker.invoke_updates(configured, request,
                        timeout_seconds=4, stream_control=control)))
                assert failure.value.status == 429
                assert failure.value.payload == {"error": {"code": "rate_limit_fixture", "type": "rate_limit_error"}}
                assert not control.provider_started
                assert "private fixture diagnostic" not in str(failure.value)
        finally:
            worker.close()
            server.close()
            await server.wait_closed()
            await cleanup_role_gateway_endpoint(tmp_path)
            await manager.native_semantic_broker.aclose()
            manager.native_semantic_broker = None

    try:
        asyncio.run(run())
    finally:
        invoker.close()
        database.close()
        provider.shutdown()
        provider.server_close()
        thread.join(2)


def test_semantic_worker_complete_compact_transaction_and_successor(native_module, monkeypatch, tmp_path):
    from pal.bunshin.llm_semantic_proxy import NativeSemanticBroker
    import json
    import threading
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from pal.bunshin.ipc import ROLE_GATEWAY_TOKEN_ENV, start_role_gateway_server, cleanup_role_gateway_endpoint
    from pal.bunshin.llm_semantic_client import ManagerSemanticInvoker
    from pal.bunshin.manager import BunshinRunState
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.ir import PromptRegionIR
    from pal.llm.compaction import validate_native_window
    from pal.shared import BunshinInvocationPack
    from tests.test_bunshin_llm_transport import _manager

    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            if self.path.endswith("/input_tokens"):
                result = {"object": "response.input_tokens", "input_tokens": 31}
            elif self.path.endswith("/compact"):
                result = {"output": [{"type": "compaction", "encrypted_content": "fictional"}],
                          "usage": {"input_tokens": 31, "output_tokens": 5}}
            else:
                result = {"id": "reply", "model": "gpt-6.2-sol", "status": "completed",
                          "output": [{"type": "message", "role": "assistant", "id": "answer", "status": "completed",
                                      "content": [{"type": "output_text", "text": "ok"}]}],
                          "usage": {"input_tokens": 31, "output_tokens": 1}}
            body = json.dumps(result).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    provider = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=provider.serve_forever, daemon=True)
    thread.start()
    database, manager = _manager(tmp_path)
    host = NativeModelHost(native_module)
    EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(SecretRef("fixture"), "synthetic-key")
    monkeypatch.delenv("fixture", raising=False)
    model = endpoint("openai-gpt-6.2-sol", "gpt-6.2-sol", transport="http", base_url="https://api.openai.com/v1",
                     credential_ref="fixture", supports_streaming=False)
    configured = LLMEndpointRepository().upsert(**LLMEndpointSpec.from_value(model).to_payload())
    RuntimeSettingRepository().set_active_llm_endpoint_id(configured.endpoint_id)
    manager.runs["run"] = BunshinRunState("session", "run", BunshinInvocationPack(invocation_id="session",
        metadata={"preferred_endpoint_id": configured.endpoint_id}), assignment_id="assignment", attempt_id="attempt")
    monkeypatch.setattr(manager.role_gateway, "authorize", lambda token: {"assignment": {"session_id": "session"}, "attempt_id": "attempt"})
    monkeypatch.setenv(ROLE_GATEWAY_TOKEN_ENV, "synthetic-token")

    def forbidden(*_, **__):
        pytest.fail("native compact transaction may not encode provider wire in Python")

    host.configure_secrets(tmp_path)
    prepare = host.prepare_endpoint_plan
    monkeypatch.setattr(host, "prepare_endpoint_plan", lambda config: prepare(replace(config, base_url=f"http://127.0.0.1:{provider.server_port}/v1")))
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host, direct=True))
    native_runtime = LLMRuntime(EndpointResolver(repository=LLMEndpointRepository()), RuntimeSettingRepository(),
        endpoint_invoker=invoker, config=RuntimeConfig(runtime_root=tmp_path), usage_ledger=manager.llm_proxy.usage)
    from pal.bunshin.semantic_receipts import bind_native_semantic_receipt_factory, bind_native_semantic_auxiliary_factory
    worker = ManagerSemanticInvoker(tmp_path, "run", receipt_guard_factory=bind_native_semantic_receipt_factory(native_module),
        auxiliary_guard_factory=bind_native_semantic_auxiliary_factory(native_module))
    worker_runtime = LLMRuntime(EndpointResolver(repository=LLMEndpointRepository()), RuntimeSettingRepository(),
        endpoint_invoker=worker, config=RuntimeConfig(runtime_root=tmp_path))
    stable = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("stable"),), message_id="system", prompt_region=PromptRegionIR.STABLE_SYSTEM)
    source = LLMRequestIR((stable, LLMMessageIR(MessageRole.USER, (TextPartIR("old input"),),
        message_id="old", prompt_region=PromptRegionIR.SETTLED_HISTORY)), (), GenerationPolicyIR(128))
    successor = replace(source, messages=(stable, LLMMessageIR(MessageRole.USER, (TextPartIR("next"),),
        message_id="next", prompt_region=PromptRegionIR.ACTIVE_INPUT)))

    async def run():
        manager.native_semantic_broker = NativeSemanticBroker(invoker, usage=manager.llm_proxy.usage, runtime=native_runtime, replay_ledger=ReplayLedger.portable(), metadata_policy=PORTABLE_METADATA_POLICY, identity_policy=PORTABLE_IDENTITY_POLICY)
        server, _ = await start_role_gateway_server(tmp_path, manager._handle_role_client)
        monkeypatch.setattr(type(codec_for_shape(WireShape.OPENAI_RESPONSE)), "encode", forbidden)
        monkeypatch.setattr(invoker.transport, "frames", forbidden)
        try:
            replay, count, usage = await worker_runtime.acompact_native(source, next_request=successor)
            validate_native_window(replay)
            assert count == 31
            assert usage["input_tokens"] == 31
            assert sum(path.endswith("/compact") for path, _ in seen) == 1
            assert sum(path.endswith("/input_tokens") for path, _ in seen) >= 2
            seed = LLMMessageIR(MessageRole.ASSISTANT, (), message_id="continuity:installed", semantic_kind="conversation_continuity",
                prompt_region=PromptRegionIR.SETTLED_HISTORY, replay=replay)
            request = replace(successor, messages=(stable, seed, successor.messages[-1]))
            response = await asyncio.to_thread(lambda: worker.invoke(configured, request, timeout_seconds=4)[0])
            assert response.text == "ok"
            assert "fictional" in json.dumps(seen[-1][1])
        finally:
            worker_runtime.close()
            server.close()
            await server.wait_closed()
            await cleanup_role_gateway_endpoint(tmp_path)
            await manager.native_semantic_broker.aclose()
            manager.native_semantic_broker = None

    try:
        asyncio.run(run())
    finally:
        invoker.close()
        database.close()
        provider.shutdown()
        provider.server_close()
        thread.join(2)


@pytest.mark.parametrize("mode", ["continue", "escalate", "budget", "disabled"])
def test_role_native_owner_admits_and_recovers_one_semantic_rpc(native_module, monkeypatch, tmp_path, mode):
    import json
    import threading
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from pal.bunshin.ipc import ROLE_GATEWAY_TOKEN_ENV, start_role_gateway_server, cleanup_role_gateway_endpoint
    from pal.bunshin.native_role_model_data import NativeRoleModelData
    from pal.bunshin.runner_components.runtime_build import build_role_llm
    from pal.bunshin.manager import BunshinManager, BunshinRunState
    from pal.foundation import PalV2Database
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.contracts import LLMPreflightRequest, collect_generation
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
    from pal.llm.ir import LLMFinishReason
    from pal.shared import BunshinInvocationPack
    from tests.test_bunshin_llm_transport import ALL_MODELS
    from tests.test_native_output_recovery import response_for

    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            value = response_for(WireShape.OPENAI_RESPONSE, "first" if len(seen) == 1 else " second", len(seen) == 1, len(seen))
            body = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    provider = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=provider.serve_forever, daemon=True)
    thread.start()
    database = PalV2Database(tmp_path / "pal.sqlite3")
    database.initialize(ALL_MODELS)
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    monkeypatch.setenv("PAL_NATIVE_ROLE_RECOVERY_KEY", "synthetic")
    caps = {"prompt_cache": {"enabled": False}, "max_output_recovery": {
        "enabled": mode != "disabled", "upper_limit": 512, "max_continuations": 1,
    }}
    configured = LLMEndpointRepository().upsert(**LLMEndpointSpec.from_value(endpoint(
        "openai-vision", "vision", transport="http", base_url=f"http://127.0.0.1:{provider.server_port}/v1",
        credential_ref="PAL_NATIVE_ROLE_RECOVERY_KEY", supports_streaming=False, context_window=2048 if mode == "budget" else 100000,
        max_output_tokens=128, capabilities_blob=caps)).to_payload())
    RuntimeSettingRepository().set_active_llm_endpoint_id(configured.endpoint_id)
    def forbidden_metadata(*_, **__):
        pytest.fail("selected semantic metadata must not use the portable oracle")

    monkeypatch.setattr(PortableSemanticMetadataPolicy, "bind", forbidden_metadata)
    monkeypatch.setattr(PortableSemanticMetadataPolicy, "prepare", forbidden_metadata)
    monkeypatch.setattr(PortableSemanticIdentityPolicy, "fingerprint", forbidden_metadata)
    monkeypatch.setattr(PortableSemanticIdentityPolicy, "scope", forbidden_metadata)
    from pal.bunshin.semantic_request_policy import PortableSemanticRequestPolicy
    for method in ("envelope", "options", "auxiliary", "body", "successor", "timeout"):
        monkeypatch.setattr(PortableSemanticRequestPolicy, method, forbidden_metadata)
    manager = BunshinManager(tmp_path, native_model_service=True)
    broker = manager.native_semantic_broker
    assert broker is not None and broker.runtime is not None
    manager.runs["run"] = BunshinRunState("session", "run", BunshinInvocationPack(invocation_id="session",
        metadata={"preferred_endpoint_id": configured.endpoint_id, "max_output_tokens": 256}),
        assignment_id="assignment", attempt_id="attempt")
    monkeypatch.setattr(manager.role_gateway, "authorize", lambda token: {"assignment": {"session_id": "session"}, "attempt_id": "attempt"})
    monkeypatch.setenv(ROLE_GATEWAY_TOKEN_ENV, "synthetic-token")

    def forbidden(*_, **__):
        pytest.fail("semantic worker cannot compile, count, recover, or invoke a portable provider")

    invoker = broker.invoker
    data = NativeRoleModelData(native_module, database.db_path)
    worker_runtime = build_role_llm(llm_authority="manager_proxy", runtime_root=tmp_path,
        run_id="run", llm_repository=data.endpoint_repository, settings=data.settings_repository,
        config=RuntimeConfig(runtime_root=tmp_path), max_output_tokens_override=256,
        role_model_capture=data.capture(), native_role_model=data)
    assert worker_runtime is not None
    monkeypatch.setattr(worker_runtime, "_compile_generation_policy", forbidden)
    monkeypatch.setattr(worker_runtime, "_budget_program", forbidden)
    monkeypatch.setattr(worker_runtime, "_recover_length_program", forbidden)
    monkeypatch.setattr(type(codec_for_shape(WireShape.OPENAI_RESPONSE)), "encode", forbidden)
    monkeypatch.setattr(invoker.transport, "frames", forbidden)
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("question" * (4000 if mode == "budget" else 1)),)),),
        (), GenerationPolicyIR(128 if mode == "escalate" else 256),
        metadata={"max_output_recovery_enabled": True} if mode != "disabled" else {})

    async def run():
        server, _ = await start_role_gateway_server(tmp_path, manager._handle_role_client)
        try:
            advice = await worker_runtime.preflight(LLMPreflightRequest(request))
            assert advice.status == ("compact_required" if mode == "budget" else "ready")
            assert advice.reserved_output_tokens == (128 if mode == "escalate" else 256)
            assert seen == []
            result = await collect_generation(worker_runtime.generate(request))
            if mode == "budget":
                assert result.finish_reason is LLMFinishReason.COMPACT_REQUIRED
                assert result.target_input_budget > 0 and result.reserved_output_tokens == 256
                assert seen == []
                assert worker_runtime.usage_ledger.snapshot()["successful_request_count"] == 0
                return
            assert result.response.finish_reason is (LLMFinishReason.LENGTH if mode == "disabled" else LLMFinishReason.STOP)
            assert result.text == ("first" if mode == "disabled" else " second" if mode == "escalate" else "first second")
            count = 1 if mode == "disabled" else 2
            assert len(seen) == count and len(result.response.attempt_ids) == count
            assert seen[0]["max_output_tokens"] == (128 if mode == "escalate" else 256)
            assert all(wire["max_output_tokens"] <= 256 for wire in seen)
            if mode == "continue":
                assert "Output limit reached" in json.dumps(seen[1])
            for ledger in (manager.llm_proxy.usage, worker_runtime.usage_ledger):
                snapshot = ledger.snapshot()
                assert snapshot["provider_response_count"] == count
                assert snapshot["successful_request_count"] == 1
                assert snapshot["input_tokens"] == (11 if count == 1 else 23)
        finally:
            worker_runtime.close()
            server.close()
            await server.wait_closed()
            await cleanup_role_gateway_endpoint(tmp_path)
            await manager.native_semantic_broker.aclose()
            manager.native_semantic_broker = None

    try:
        asyncio.run(run())
    finally:
        invoker.close()
        database.close()
        provider.shutdown()
        provider.server_close()
        thread.join(2)


@pytest.mark.parametrize("fail_after_close", [False, True])
def test_selected_manager_shares_native_usage_owner_and_keeps_final_status(native_module, monkeypatch, tmp_path, fail_after_close):
    """The actual cold composition does not build the portable accounting owner."""
    from pal.bunshin.manager import BunshinManager
    from pal.foundation import PalV2Database
    from pal.llm.attempts import LLMAttemptResult
    from pal.llm.ir import LLMUsageIR
    from pal.llm.native_usage import NativeUsageLedger
    from pal.llm.usage import LLMUsageLedger
    from pal.bunshin.manager_replay_ledger import _PortableOwner
    from tests.test_bunshin_llm_transport import ALL_MODELS

    db = PalV2Database(tmp_path / "pal.sqlite3")
    db.initialize(ALL_MODELS)
    EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(SecretRef("fixture"), "synthetic-key")
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)

    def forbidden(*args, **kwargs):
        pytest.fail("selected Manager constructed the portable usage owner")

    monkeypatch.setattr(LLMUsageLedger, "__init__", forbidden)
    monkeypatch.setattr(_PortableOwner, "__init__", forbidden)
    manager = None
    try:
        manager = BunshinManager(tmp_path, native_model_service=True)
        broker = manager.native_semantic_broker
        assert broker is not None and broker.runtime is not None
        ledger = broker.usage
        assert isinstance(ledger, NativeUsageLedger)
        assert ledger is manager.llm_proxy.usage is broker.runtime.usage_ledger
        assert ledger.belongs_to(broker.invoker.native_model_host)
        broker.replay_ledger.seed("fixture-scope", ("observed",))
        assert broker.health()["llm_semantic_replay_proof_count"] == 1
        # Feed an already observed detached usage fact, not a provider request.
        identity = dict(endpoint_id="e", model_id="m", provider="fixture")
        usage = LLMUsageIR(input_tokens=8, output_tokens=2, reported=True)
        attempt = LLMAttemptResult("physical", **identity, status="success", usage=usage)
        assert broker._record_attempt(attempt)
        assert not broker._record_attempt(attempt)
        ledger.record_success(**identity, usage=usage, provider_response_count=1, usage_accounted=True)
        before = manager.health()["llm_usage"]
        assert before["provider_response_count"] == 1
        assert before["successful_request_count"] == 1
        assert before["scope"] == "bunshin_manager_transport"
        if fail_after_close:
            original_close = broker.runtime.close

            def close_with_one_failure():
                original_close()
                monkeypatch.setattr(broker.runtime, "close", original_close)
                raise RuntimeError("fixture transport cleanup refused")

            monkeypatch.setattr(broker.runtime, "close", close_with_one_failure)

        async def drain():
            if fail_after_close:
                with pytest.raises(RuntimeError, match="fixture transport cleanup refused"):
                    await manager.close_all()
                assert manager.native_semantic_broker is broker
                with pytest.raises(RuntimeError, match="no joined usage snapshot"):
                    broker.terminal_usage_snapshot()
            await manager.close_all()

        asyncio.run(drain())
        assert manager.native_semantic_broker is None
        # Status remains available during IPC drain, with no second live ledger.
        assert manager.health()["llm_usage"] == before
        manager.health()["llm_usage"]["by_endpoint"].clear()
        assert manager.health()["llm_usage"] == before
        assert broker.terminal_usage_snapshot() == before
        assert broker.replay_ledger.stats() == (0, 0, 0)
        broker.close()
    finally:
        if manager is not None and manager.native_semantic_broker is not None:
            asyncio.run(manager.close_all())
        db.close()


def test_selected_manager_uses_native_model_data_on_configured_database(native_module, monkeypatch, tmp_path):
    from pal.bunshin.manager import BunshinManager
    from pal.bunshin.native_role_settings import NativeRoleSettingsSnapshot
    from pal.bunshin.native_role_endpoint_view import NativeRoleEndpointResolver
    from pal.llm.runtime import EndpointResolver
    from pal.bunshin.llm_proxy import LLMProxyError
    from pal.foundation import PalV2Database
    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.compaction import native_origin
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository, RuntimeSettingSnapshot
    from pal.llm.native_settings import NativeSettingsError
    from tests.test_bunshin_llm_transport import ALL_MODELS
    from tests.test_native_endpoint_catalog import fixture_endpoint
    import sqlite3

    db = PalV2Database(tmp_path / "configured.sqlite3")
    db.initialize(ALL_MODELS)
    repository = LLMEndpointRepository()
    source = RuntimeSettingRepository()
    first = fixture_endpoint(repository, "fixture-first", max_output_tokens=256)
    first_payload = LLMEndpointSpec.from_value(first).to_payload()
    first = repository.upsert(**{**first_payload, "capabilities_blob": {
        **first_payload["capabilities_blob"], "replay_endpoint_aliases": {"historical": native_origin(first)},
    }})
    second = fixture_endpoint(repository, "fixture-second", max_output_tokens=256)
    disabled = fixture_endpoint(repository, "fixture-disabled", enabled=False)
    source.set_active_llm_endpoint_id(first.endpoint_id)
    source.set_think_level(first.endpoint_id, "off")
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("ordinary fixture"),)),), (), GenerationPolicyIR(32))

    def params(item, **changes):
        return {"run_id": "fixture", "request_id": "observe", "endpoint_id": item.endpoint_id,
                "wire_shape": str(item.wire_shape), "endpoint_spec_fingerprint": endpoint_spec_fingerprint(item),
                "operation": "generate", "stream": False, "timeout_seconds": 4,
                "request": request_to_payload(request), **changes}

    def forbidden(*args, **kwargs):
        pytest.fail("selected Manager used portable model data")

    EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(SecretRef("fixture"), "synthetic-key")
    monkeypatch.setattr("pal.core.native_backend.load_native_extension", lambda: native_module)
    manager = None
    try:
        with monkeypatch.context() as patch:
            for name in ("list_enabled", "list_all", "get"):
                patch.setattr(LLMEndpointRepository, name, forbidden)
            patch.setattr(RuntimeSettingRepository, "get", forbidden)
            patch.setattr(RuntimeSettingSnapshot, "__post_init__", forbidden)
            patch.setattr("pal.bunshin.llm_output_budget._optional_positive_int", forbidden)
            patch.setattr("pal.llm.replay_compatibility.historical_endpoint_id", forbidden)
            patch.setattr("pal.llm.replay_compatibility.native_origin", forbidden)
            patch.setattr("pal.llm.runtime.compatible_replay_bindings", forbidden)
            for name in ("lookup", "output_limit", "output_budget"):
                patch.setattr(EndpointResolver, name, forbidden)
            manager = BunshinManager(tmp_path, runtime_db_path=db.db_path, native_model_service=True)
            broker = manager.native_semantic_broker
            assert broker is not None and broker.runtime is not None
            settings = broker.local_settings
            assert isinstance(settings, NativeRoleSettingsSnapshot)
            assert settings is broker.runtime.settings_repository
            assert isinstance(broker.runtime.endpoint_resolver, NativeRoleEndpointResolver)
            host = broker.invoker.native_model_host
            assert broker.runtime.route_identity is host.route_identity
            assert broker.runtime.metadata().route_origin == native_origin(first)
            assert broker.invoker._binding(first).context.route_origin == native_origin(first)
            assert broker.runtime.resolve_max_output_tokens() == 256
            assert broker.runtime.resolve_output_budget(requested=1024) == 256
            assert broker.runtime.resolve_output_budget(preferred_endpoint_id="unknown") == RuntimeConfig.defaults().fallback_max_output_tokens
            assert {item.endpoint_id for item in broker.runtime.endpoint_resolver.endpoints} == {first.endpoint_id, second.endpoint_id}
            assert settings.get_active_llm_endpoint_id() == first.endpoint_id
            settings.set_think_level(first.endpoint_id, "invalid")
            with monkeypatch.context() as effort_patch:
                effort_patch.setattr(settings, "get_think_level", forbidden)
                effort_patch.setattr(settings, "set_think_level", forbidden)
                assert broker.runtime._effective_thinking_level(broker.runtime.active_endpoint()) == "off"
                assert broker.runtime.thinking_levels_snapshot() == {first.endpoint_id: "off", second.endpoint_id: "off"}
            assert settings.get_think_level(first.endpoint_id) == "off"

            def observe(meta, item, **changes):
                return broker.authorize(meta, params(item, **changes), run_id="fixture", attempt_id="attempt")

            projected = LLMEndpointSpec.from_value({**LLMEndpointSpec.from_value(first).to_payload(),
                                                   "max_output_tokens": 32})
            admitted = observe({"max_output_tokens": 32}, projected)
            assert admitted.endpoint.max_output_tokens == 32
            assert admitted.configured_endpoint.max_output_tokens == 256
            with pytest.raises(LLMProxyError, match="specification changed"):
                observe({"max_output_tokens": 32}, first)
            assert observe({}, first).configured_endpoint.endpoint_id == first.endpoint_id
            with pytest.raises(LLMProxyError, match="semantic token counting"):
                observe({}, first, operation="input_tokens", stream=False)
            with pytest.raises(LLMProxyError, match="standalone compact"):
                observe({}, first, operation="compact", stream=False, compact_target=128)
            assert observe({"preferred_endpoint_id": "historical"}, first).configured_endpoint.endpoint_id == first.endpoint_id
            with pytest.raises(PermissionError, match="does not allow"):
                observe({"preferred_endpoint_id": first.endpoint_id}, second)
            with pytest.raises(LLMProxyError, match="unavailable"):
                observe({"preferred_endpoint_id": disabled.endpoint_id}, disabled)
            with pytest.raises(LLMProxyError, match="wire shape changed"):
                observe({}, first, wire_shape="openai_completion")
            with pytest.raises(LLMProxyError, match="specification changed"):
                observe({}, first, endpoint_spec_fingerprint="stale")
            # Update only the private fixture database to exercise a fresh
            # model observation rather than reselecting from the local cache.
            with sqlite3.connect(db.db_path) as writer:
                writer.execute("UPDATE pal_runtime_settings SET setting_value=? WHERE setting_key='active_llm_endpoint_id'", (second.endpoint_id,))
            with pytest.raises(LLMProxyError, match="active LLM endpoint changed"):
                observe({}, first)
            assert observe({}, second).configured_endpoint.endpoint_id == second.endpoint_id
            settings.set_think_level(first.endpoint_id, "local-only")
            assert settings.get_think_level(first.endpoint_id) == "local-only"
            asyncio.run(manager.close_all())
            with pytest.raises(NativeSettingsError):
                settings.get_active_llm_endpoint_id()
        assert source.get_think_level(first.endpoint_id) == "off"
        assert source.get_active_llm_endpoint_id() == second.endpoint_id
    finally:
        if manager is not None and manager.native_semantic_broker is not None:
            asyncio.run(manager.close_all())
        db.close()
