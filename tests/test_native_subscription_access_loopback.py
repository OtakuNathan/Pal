"""Private exact-host TLS fixture for the production native subscription route.

The local fixture maps only the two allowed service authorities to local
ephemeral TLS listeners. It never dials an external host or uses real tokens.
"""
from dataclasses import replace
from datetime import datetime, timedelta, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import select
import socket
import socketserver
import ssl
import threading
import time
from urllib.parse import parse_qs

import pytest
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import NameOID
from websockets.exceptions import ConnectionClosed
from websockets.sync.server import serve

from pal.llm.chatgpt import API_URL, ISSUER, QUOTA_CODE, ChatGPTAuthService, ChatGPTError
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeModelHost
from pal.llm.secret_store import EncryptedFileSecretStore
from pal.llm.shapes.openai_response import OpenAIResponseCodec
from pal.llm.transport import DirectEndpointTransport
from pal.shared.json_values import thaw_json
from tests.test_chatgpt_subscription import REF, endpoint, seed
from tests.test_chatgpt_websocket import _completed
from tests.test_native_subscription_socket import authored_request
from tests.test_native_live_bridge import native_module  # noqa: F401


def tls_fixture(root):
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    identity = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "isolated native subscription fixture")])
    now = datetime.now(timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(identity).issuer_name(identity).public_key(key.public_key())
            .serial_number(x509.random_serial_number()).not_valid_before(now - timedelta(days=1))
            .not_valid_after(now + timedelta(days=1))
            .add_extension(x509.BasicConstraints(ca=True, path_length=None), critical=True)
            .add_extension(x509.SubjectAlternativeName([x509.DNSName("api.openai.com"),
                                                        x509.DNSName("auth.openai.com")]), critical=False)
            .sign(key, hashes.SHA256()))
    pem = root / "fixture-ca.pem"
    private = root / "fixture-key.pem"
    pem.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    private.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                          serialization.NoEncryption()))
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(str(pem), str(private))
    return ctx, pem


class ClosedFixture:
    def __init__(self, root):
        ctx, self.ca = tls_fixture(root)
        self.auth = []
        self.connections = []
        self.messages = []
        self.authorities = []
        self.quota_next = False
        self.before_quota = None
        fixture = self

        class Auth(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_POST(self):
                body = self.rfile.read(int(self.headers["Content-Length"])).decode()
                fixture.auth.append((self.path, parse_qs(body)))
                data = json.dumps({"access_token": "isolated-rotated-access",
                                   "refresh_token": "isolated-rotated-refresh", "expires_in": 3600}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("X-Request-Id", "req_fixture")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        self.auth_server = ThreadingHTTPServer(("127.0.0.1", 0), Auth)
        self.auth_server.socket = ctx.wrap_socket(self.auth_server.socket, server_side=True)

        def websocket_handler(ws):
            identity = len(fixture.connections) + 1
            fixture.connections.append((identity, ws.request.path, ws.request.headers["Authorization"]))
            try:
                while True:
                    body = json.loads(ws.recv(timeout=7))
                    fixture.messages.append((identity, body))
                    if fixture.quota_next:
                        fixture.quota_next = False
                        if fixture.before_quota is not None:
                            fixture.before_quota()
                        ws.send(json.dumps({"type": "error", "error": {"code": QUOTA_CODE, "param": "model"}}))
                    else:
                        result = _completed()
                        result["response"]["id"] = f"fixture-{len(fixture.messages)}"
                        result["response"]["model"] = body["model"]
                        ws.send(json.dumps(result))
            except ConnectionClosed:
                pass

        self.ws_server = serve(websocket_handler, "127.0.0.1", 0, ssl=ctx, close_timeout=.3)
        targets = {"api.openai.com:443": self.ws_server.socket.getsockname()[1],
                   "auth.openai.com:443": self.auth_server.server_port}

        class LocalTunnel(socketserver.StreamRequestHandler):
            def handle(self):
                first = self.rfile.readline(4096).decode("ascii", "replace").split()
                if len(first) != 3 or first[0] != "CONNECT" or first[1] not in targets:
                    self.wfile.write(b"HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n")
                    return
                for _ in range(50):
                    line = self.rfile.readline(4096)
                    if line in {b"\r\n", b"\n", b""}:
                        break
                else:
                    return
                authority = first[1]
                fixture.authorities.append(authority)
                # This fixture has no mechanism to resolve or dial an outside host.
                with socket.create_connection(("127.0.0.1", targets[authority]), timeout=3) as local:
                    local.settimeout(None)
                    self.connection.settimeout(None)
                    self.wfile.write(b"HTTP/1.1 200 Connection Established\r\n\r\n")
                    self.wfile.flush()
                    sides = (self.connection, local)
                    try:
                        while True:
                            readable, _, _ = select.select(sides, (), (), 2)
                            if not readable:
                                continue
                            for source in readable:
                                data = source.recv(16384)
                                if not data:
                                    return
                                destination = local if source is self.connection else self.connection
                                destination.sendall(data)
                    except (ConnectionError, OSError):
                        return

        self.proxy = socketserver.ThreadingTCPServer(("127.0.0.1", 0), LocalTunnel)
        self.proxy.daemon_threads = True
        self.threads = [threading.Thread(target=server.serve_forever, daemon=True)
                        for server in (self.auth_server, self.ws_server, self.proxy)]
        for thread in self.threads:
            thread.start()

    def install(self, patch, host):
        address = f"http://127.0.0.1:{self.proxy.server_address[1]}"
        for key in ("https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY", "http_proxy", "HTTP_PROXY"):
            patch.setenv(key, address)
        for key in ("no_proxy", "NO_PROXY"):
            patch.setenv(key, "")
        prepare = host.prepare_endpoint_plan

        def local_plan(config):
            assert config.base_url == API_URL and not config.headers
            return prepare(replace(config, ca_bundle=str(self.ca), direct=False))

        patch.setattr(host, "prepare_endpoint_plan", local_plan)

    def close(self):
        for server in (self.ws_server, self.auth_server, self.proxy):
            server.shutdown()
        self.auth_server.server_close()
        self.proxy.server_close()
        for thread in self.threads:
            thread.join(2)


def test_production_subscription_native_access_refresh_socket_quota_and_resume(native_module, monkeypatch, tmp_path):
    fixture = ClosedFixture(tmp_path)
    host = NativeModelHost(native_module)
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    seed(store, expiry=time.time() - 10)
    attempts = []
    frame_diagnostics = []

    def forbidden(*_, **__):
        pytest.fail("production native subscription cannot use Python credentials, provider wire or lineage")

    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
                                   native_model_host=host, native_model_auto=True,
                                   native_projection_bridge=NativeProjectionBridge(host, direct=True),
                                   attempt_sink=attempts.append)
    spec = endpoint()
    req = replace(authored_request(), logical_scope_id="scope")
    bound = invoker.transport.bind(spec)
    raw = OpenAIResponseCodec().encode(req, bound.context)
    expected_plan = invoker.prompt_cache.plan(req, bound.context, raw)
    encoded = invoker.prompt_cache.inject(raw, expected_plan)
    expected_wire = {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}
    for field in ("stream", "background", "previous_response_id"):
        expected_wire.pop(field, None)
    expected_wire["type"] = "response.create"
    try:
        host.configure_secrets(tmp_path)
        with monkeypatch.context() as patch:
            fixture.install(patch, host)
            for name in ("access_token", "pause", "resume"):
                patch.setattr(ChatGPTAuthService, name, forbidden)
            patch.setattr(OpenAIResponseCodec, "encode", forbidden)
            patch.setattr(invoker.transport, "frames", forbidden)
            patch.setattr(invoker.lineage, "match", forbidden)
            patch.setattr(invoker.lineage, "remember", forbidden)
            record_attempt = invoker.prompt_cache.record_attempt

            def record_with_frame(*args, **kwargs):
                if "first_frame_seconds" in kwargs and kwargs.get("status") in {"success", "failed"}:
                    frame_diagnostics.append(kwargs["first_frame_seconds"])
                return record_attempt(*args, **kwargs)

            patch.setattr(invoker.prompt_cache, "record_attempt", record_with_frame)
            assert invoker.native_direct_for(spec, req)
            first, _ = invoker.invoke(spec, req, timeout_seconds=4)
            assert first.provider_generation_id == "fixture-1"
            second, _ = invoker.invoke(spec, req, timeout_seconds=4)
            assert second.provider_generation_id == "fixture-2"
            assert fixture.connections == [(1, "/v1/responses", "Bearer isolated-rotated-access")]
            assert len(fixture.auth) == 1
            assert fixture.auth[0] == ("/api/accounts/oauth/token",
                {"grant_type": ["refresh_token"], "client_id": [REF.account],
                 "refresh_token": ["refresh-old"], "resource": [API_URL]})
            persisted = json.loads(store.get_secret(REF))
            assert persisted["refresh_token"] == "isolated-rotated-refresh"
            # An external explicit credential update is seen by the native
            # transaction. It fences the old socket without remounting the shape.
            persisted["access_token"] = "isolated-next-access"
            store.set_secret(REF, json.dumps(persisted))
            third, _ = invoker.invoke(spec, req, timeout_seconds=4)
            assert third.provider_generation_id == "fixture-3"
            assert fixture.connections[-1] == (2, "/v1/responses", "Bearer isolated-next-access")
            fixture.quota_next = True
            with pytest.raises(ChatGPTError) as quota:
                invoker.invoke(spec, req, timeout_seconds=4)
            assert quota.value.code == QUOTA_CODE and quota.value.param == "model" and quota.value.pause_persisted is True
            assert json.loads(store.get_secret(REF))["usage_paused"] is True
            with pytest.raises(ChatGPTError) as paused:
                invoker.invoke(spec, req, timeout_seconds=4)
            assert paused.value.code == QUOTA_CODE and paused.value.pause_persisted is True
            assert len(fixture.messages) == 4
            invoker.resume_subscription(spec)
            assert json.loads(store.get_secret(REF))["usage_paused"] is False
            final, _ = invoker.invoke(spec, req, timeout_seconds=4)
            assert final.provider_generation_id == "fixture-5"
            assert fixture.connections[-1][0] == 3
        assert set(fixture.authorities) == {"auth.openai.com:443", "api.openai.com:443"}
        assert [row[0] for row in fixture.messages] == [1, 1, 2, 2, 3]
        assert all(body == expected_wire for _, body in fixture.messages)
        assert len(attempts) == 6
        assert len(frame_diagnostics) == 6
        assert frame_diagnostics[0] is not None and frame_diagnostics[1] is not None
        assert frame_diagnostics[4] is None  # paused before transport
    finally:
        invoker.close()
        fixture.close()


def test_native_subscription_quota_persistence_failure_is_not_reported_as_paused(native_module, monkeypatch, tmp_path):
    fixture = ClosedFixture(tmp_path)
    host = NativeModelHost(native_module)
    path = tmp_path / "secrets.json"
    store = EncryptedFileSecretStore(path)
    seed(store)
    fixture.quota_next = True
    fixture.before_quota = lambda: path.write_text("{fixture-corrupt")
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: pytest.fail("Python credential lookup")),
                                   native_model_host=host, native_model_auto=True,
                                   native_projection_bridge=NativeProjectionBridge(host, direct=True))
    try:
        host.configure_secrets(tmp_path)
        with monkeypatch.context() as patch:
            fixture.install(patch, host)
            with pytest.raises(ChatGPTError) as caught:
                invoker.invoke(endpoint(), authored_request(), timeout_seconds=4)
            failure = caught.value
            assert failure.code == QUOTA_CODE and failure.pause_persisted is False
            assert "could not be persisted" in failure.user_message
            assert "could not be durably persisted" in failure.diagnostic
            assert failure.to_dict()["pause_persisted"] is False
        assert path.read_text() == "{fixture-corrupt" and len(fixture.messages) == 1
    finally:
        invoker.close()
        fixture.close()


@pytest.mark.parametrize("model", ["gpt-6-luna", "gpt-6.2-astra", "gpt-6.2-sol"])
def test_configured_subscription_model_families_exact_tls_loopback(native_module, monkeypatch, tmp_path, model):
    from pal.llm.ir import ThinkingLevel
    from pal.llm.cache_capabilities import supports_suffix_instructions
    from pal.llm.ir import WireShape

    fixture = ClosedFixture(tmp_path)
    host = NativeModelHost(native_module)
    seed(EncryptedFileSecretStore(tmp_path / "secrets.json"))
    spec = endpoint()
    spec.model_id = model
    spec.thinking_levels_blob = ["low", "medium", "high", "xhigh", "max"]
    spec.default_thinking_level = "high"
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: pytest.fail("Python credential lookup")),
                                   native_model_host=host, native_model_auto=True,
                                   native_projection_bridge=NativeProjectionBridge(host, direct=True))
    req = authored_request()
    req = replace(req, policy=replace(req.policy, thinking_level=ThinkingLevel.HIGH),
                  request_instructions="suffix fixture" if supports_suffix_instructions(WireShape.OPENAI_RESPONSE, model, API_URL) else "")
    bound = invoker.transport.bind(spec)
    raw = OpenAIResponseCodec().encode(req, bound.context)
    expected = invoker.prompt_cache.inject(raw, invoker.prompt_cache.plan(req, bound.context, raw))
    expected_wire = {**thaw_json(expected.payload), **thaw_json(expected.extra_body)}
    for field in ("stream", "background", "previous_response_id"):
        expected_wire.pop(field, None)
    expected_wire["type"] = "response.create"
    try:
        host.configure_secrets(tmp_path)
        with monkeypatch.context() as patch:
            fixture.install(patch, host)
            patch.setattr(OpenAIResponseCodec, "encode", lambda *_: pytest.fail("Python provider codec"))
            assert invoker.native_direct_for(spec, req)
            response, _ = invoker.invoke(spec, req, timeout_seconds=4)
            assert response.provider_generation_id == "fixture-1" and response.returned_model == model
        assert fixture.messages == [(1, expected_wire)]
        assert fixture.auth == []
    finally:
        invoker.close()
        fixture.close()


def test_subscription_resident_async_runtime_uses_native_retained_generation(native_module, monkeypatch, tmp_path):
    import asyncio
    from types import SimpleNamespace
    from pal.llm.contracts import collect_generation
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from tests.test_model_switch import Settings

    fixture = ClosedFixture(tmp_path)
    host = NativeModelHost(native_module)
    seed(EncryptedFileSecretStore(tmp_path / "secrets.json"))

    def forbidden(*_, **__):
        pytest.fail("native resident subscription cannot use portable inference path")

    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
                                   native_model_host=host, native_model_auto=True,
                                   native_projection_bridge=NativeProjectionBridge(host, direct=True))
    spec = endpoint()
    runtime = None
    try:
        host.configure_secrets(tmp_path)
        with monkeypatch.context() as patch:
            fixture.install(patch, host)
            runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings("chatgpt"), endpoint_invoker=invoker,
                                 config=SimpleNamespace(runtime_root=tmp_path))
            patch.setattr(OpenAIResponseCodec, "encode", forbidden)
            patch.setattr(invoker.transport, "frames", forbidden)
            patch.setattr(ChatGPTAuthService, "access_token", forbidden)
            req = replace(authored_request(), logical_scope_id="pal:resident",
                          metadata={"turn_id": "fixture-turn", "llm_round_index": 0})
            assert runtime._native_program_for(req)
            outcome = asyncio.run(collect_generation(runtime.generate(req)))
            assert outcome.text == "OK" and outcome.response.provider_generation_id == "fixture-1"
        assert len(fixture.messages) == 1 and not fixture.auth
    finally:
        if runtime is not None:
            runtime.close()
        else:
            invoker.close()
        fixture.close()
