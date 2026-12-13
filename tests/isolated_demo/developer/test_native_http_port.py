"""Real libcurl + FF loop transport tests; all traffic stays on loopback."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import shutil
import socket
import ssl
import subprocess
import threading

import pytest


@pytest.fixture
def driver():
    value = os.environ.get("PAL_NATIVE_HTTP_DRIVER")
    if not value:
        pytest.skip("set PAL_NATIVE_HTTP_DRIVER to the native HTTP test executable")
    return Path(value)


@pytest.fixture
def handler():
    release = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        seen = []
        upload_prefix = []

        def log_message(self, *_args):
            pass

        def do_POST(self):
            if self.path == "/upload_cancel":
                # Keep the receiver stalled until the FF cancel has joined.
                self.upload_prefix.append(self.rfile.read(1024))
                release.wait(3)
                self.close_connection = True
                return
            body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
            self.seen.append(self.client_address)
            if self.path not in {"/chat/completions", "/responses", "/v1/messages", "/interactions"}:
                assert self.headers.get_all("X-Arbitrary") == ["one", "two"]
            if self.path in {"/cancel", "/timeout", "/idle_before_head"}:
                release.wait(3)
            if self.path == "/sse":
                data = (b"\xef\xbb\xbfid: abc\r\nevent: custom\nretry: 17\rdata: [DONE]\r\n\r\n"
                        b": heartbeat\ndata: not JSON\ndata: second line\n\n"
                        b"data: uncommitted")
                media_type = "text/event-stream; charset=utf-8"
            elif self.path in {"/idle_progress", "/total_progress", "/idle_stall"}:
                data, media_type = b": heartbeat\n\n" * 10 + b"data: [DONE]\n\n", "text/event-stream"
            elif self.path in {"/large", "/idle_pause"}:
                data, media_type = b"0123456789" * 10000, "application/octet-stream"
            elif self.path == "/chat/completions" and b'"stream":true' in body:
                data, media_type = (b'data: {"model":"test"}\n\ndata: [DONE]\n\n'
                                    b'data: this must not be decoded by the endpoint\n\n',
                                    "text/event-stream")
            else:
                data, media_type = body, "application/octet-stream"
            try:
                self.send_response(418 if self.path == "/error" else 200)
                self.send_header("Content-Type", media_type)
                self.send_header("X-Repeated", "one")
                self.send_header("X-Repeated", "two")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                if self.path == "/cancel_unread":
                    self.wfile.flush()
                    release.wait(3)
                    self.wfile.write(data)
                elif self.path in {"/idle_progress", "/total_progress", "/idle_stall"}:
                    for _ in range(10):
                        self.wfile.write(b": heartbeat\n\n")
                        self.wfile.flush()
                        release.wait(2 if self.path == "/idle_stall" else .12)
                    self.wfile.write(b"data: [DONE]\n\n")
                elif self.path == "/sse":
                    # Split even BOM and CR/LF boundaries. Each flushed piece
                    # can arrive independently; the parser must retain state.
                    for start in range(0, len(data), 3):
                        self.wfile.write(data[start:start+3])
                        self.wfile.flush()
                        release.wait(.002)
                else:
                    self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass

    yield Handler
    release.set()


def run(driver, handler, mode, *, tls=None, ca=None, path=None, socket=None, serve=True):
    """One driver run against a loopback server or, given ``socket``, a server on that socket file."""
    server = thread = None
    if serve:
        server = _SocketServer(socket, handler) if socket else ThreadingHTTPServer(("127.0.0.1", 0), handler)
        if tls:
            server.socket = tls.wrap_socket(server.socket, server_side=True)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
    try:
        url = f"http://pal-model-entry/{path or mode}" if socket else f"{'https' if tls else 'http'}://localhost:{server.server_port}/{path or mode}"
        environment = {**os.environ, "PAL_HTTP_DRIVER_SOCKET": str(socket)} if socket else None
        result = subprocess.run([str(driver), url, mode, *([str(ca)] if ca else [])],
                                capture_output=True, text=True, timeout=8, env=environment)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert result.stdout.strip() == "passed"
    finally:
        if server:
            server.shutdown()
            server.server_close()
            thread.join(2)
    return server


class _SocketServer(ThreadingHTTPServer):
    """The same handler, reached over a socket file; it counts the connections it accepted."""
    address_family = socket.AF_UNIX

    def __init__(self, path, handler):
        self.connections = 0
        super().__init__(str(path), handler)

    def get_request(self):
        self.connections += 1
        return super().get_request()

    def server_bind(self):
        self.socket.bind(self.server_address)
        self.server_name = "pal-model-entry"
        self.server_port = 0


@pytest.mark.parametrize("mode", ["echo", "sse", "reuse"])
def test_socket_file(driver, handler, tmp_path, mode):
    # Every URL of the pool is carried over the file; the URL's host is then only a name.
    server = run(driver, handler, mode, socket=tmp_path / "entry.sock")
    assert server.connections == 1
    assert len(handler.seen) == (2 if mode == "reuse" else 1)


@pytest.mark.parametrize("named", ["relative.sock", "/" + "a" * 107])
def test_a_socket_file_that_cannot_be_dialed_refuses_the_pool(driver, named):
    # Relative, or longer than a socket address: no pool exists to fall back with.
    run(driver, None, "socket_refused", socket=named, serve=False)


@pytest.mark.parametrize("mode", ["echo", "error", "sse", "cancel", "limit", "reuse", "large", "timeout", "idle_progress", "total_progress", "idle_stall", "idle_before_head", "idle_pause", "upload", "upload_empty", "upload_reuse", "upload_cancel"])
def test_loopback(driver, handler, mode):
    run(driver, handler, mode)
    if mode in {"reuse", "upload_reuse"}:
        assert len(handler.seen) == 2 and handler.seen[0] == handler.seen[1]
    if mode == "upload_cancel":
        assert handler.upload_prefix == [bytes(i % 251 for i in range(1024))]


def test_verified_https(driver, handler, tmp_path):
    if not shutil.which("openssl"):
        pytest.skip("openssl needed to generate an ephemeral TLS trust anchor")
    cert, key = tmp_path / "cert.pem", tmp_path / "key.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                    "-keyout", str(key), "-out", str(cert), "-days", "1",
                    "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost"],
                   check=True, capture_output=True)
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(cert, key)
    run(driver, handler, "untrusted", tls=tls)
    run(driver, handler, "tls", tls=tls, ca=cert)
    run(driver, handler, "upload", tls=tls, ca=cert)


@pytest.mark.parametrize("mode,path", [("ordinary", "echo"), ("shutdown", "cancel")])
def test_resident_loop_service(handler, mode, path):
    value = os.environ.get("PAL_NATIVE_HTTP_RESIDENT_DRIVER")
    if not value:
        pytest.skip("set PAL_NATIVE_HTTP_RESIDENT_DRIVER to the resident integration test")
    run(Path(value), handler, mode, path=path)

@pytest.mark.parametrize("mode,path", [("normal", "echo"), ("cancel", "cancel"), ("pre_cancel", "echo"), ("shutdown", "cancel"), ("close_waiter", "cancel"), ("cancel_unread", "cancel_unread")])
def test_bridge_worker(driver, handler, mode, path):
    value = os.environ.get("PAL_NATIVE_HTTP_BRIDGE_DRIVER")
    if not value:
        pytest.skip("set PAL_NATIVE_HTTP_BRIDGE_DRIVER")
    run(Path(value), handler, mode, path=path)

@pytest.fixture
def live_session():
    import sys

    build = os.environ.get("PAL_NATIVE_LIVE_DIR")
    if not build:
        pytest.skip("set PAL_NATIVE_LIVE_DIR to the HTTP-enabled Portal module")
    sys.path.insert(0, build)
    try:
        module = pytest.importorskip("_pal_native_resident")
        session = module.LiveSession(2, 16, False, False)
        if not session.http_enabled():
            pytest.skip("native module has no HTTP service")
        try:
            yield session
        finally:
            import json
            import select
            import time
            session.request_stop()
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                if any(x["type"] == "stopped" for x in json.loads(session.drain_json())):
                    break
                select.select([session.wake_fd()], [], [], .1)
            else:
                pytest.fail("native resident did not stop")
            session.join_json()
    finally:
        sys.path.remove(build)


@pytest.mark.parametrize("mode", ["echo", "sse", "cancel", "idle_progress", "idle_stall"])
def test_portal_compatibility_worker(live_session, handler, mode):
    from pal.foundation.fd_lease import FdCancellationControl, FdLeaseCancelledError
    from pal.foundation.http_contracts import Framing, HttpChunk, HttpHead, HttpRequest, SseEvent, TimeoutMode, HttpTransportError, FailureExtent
    from pal.foundation.native_http import NativeHttpTransport

    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    native = NativeHttpTransport(live_session, direct=True)
    if mode.startswith("idle_") and not native._idle_timeout:
        native.close()
        server.shutdown(); server.server_close(); thread.join(2)
        pytest.skip("native inactivity deadline contract required")
    pool = native.open_pool()
    control = FdCancellationControl()
    worker = None
    try:
        req = HttpRequest("POST", f"http://127.0.0.1:{server.server_port}/{mode}",
                          (("X-Arbitrary", b"one"), ("X-Arbitrary", b"two")),
                          b"\0\xff\x80", Framing.AUTO_SSE, 500 if mode.startswith("idle_") else 3000, 1024,
                          TimeoutMode.NETWORK_INACTIVITY if mode.startswith("idle_") else TimeoutMode.TOTAL)
        if mode == "idle_stall":
            with pytest.raises(HttpTransportError) as error:
                list(pool.exchange(req))
            assert error.value.reason == "timeout" and error.value.extent is FailureExtent.HEADERS_RECEIVED
        elif mode == "cancel":
            results = []

            def consume():
                try:
                    list(pool.exchange(req, cancellation=control))
                except BaseException as exc:
                    results.append(exc)

            worker = threading.Thread(target=consume, daemon=True)
            worker.start()
            threading.Event().wait(.1)
            control.cancel("test")
            worker.join(2)
            assert not worker.is_alive()
            assert len(results) == 1 and isinstance(results[0], FdLeaseCancelledError)
        else:
            head, *body = list(pool.exchange(req, cancellation=control))
            assert isinstance(head, HttpHead) and head.status == 200
            if mode == "echo":
                assert b"".join(x.data for x in body if isinstance(x, HttpChunk)) == req.body
            elif mode == "idle_progress":
                assert [x.data for x in body if isinstance(x, SseEvent)] == ["[DONE]"]
            else:
                assert [x.data for x in body if isinstance(x, SseEvent)] == ["[DONE]", "not JSON\nsecond line"]
    finally:
        native.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
        if worker:
            worker.join(5)

@pytest.mark.parametrize("shape,stream", [
    ("openai_completion", False), ("openai_completion", True),
    ("openai_response", False), ("anthropic_messages", False), ("gemini_interactions", False),
])
def test_real_bound_endpoint_over_curl(live_session, handler, shape, stream):
    from pal.foundation.native_http import NativeHttpTransport
    from pal.llm.transport import DirectEndpointTransport
    from pal.llm.transport_contracts import EncodedTransportRequest
    from pal.llm.ir import WireShape
    from pal.llm.endpoint_spec import LLMEndpointSpec

    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    native = NativeHttpTransport(live_session, direct=True)
    transport = DirectEndpointTransport(credential_resolver=lambda _: "dummy", native_http=native)
    try:
        spec = LLMEndpointSpec(
            endpoint_id="test-test", provider="test", model_id="test",
            display_name="test", wire_shape=shape,
            base_url=f"http://127.0.0.1:{server.server_port}", auth_kind="api_key_ref",
            credential_ref="dummy", context_window=32000, max_output_tokens=4096,
            thinking_levels_blob=("off",), default_thinking_level="off",
            supports_tools=True, supports_streaming=True, supports_vision=False,
            input_modalities_blob=("text",), output_modalities_blob=("text",),
            priority=0, enabled=True, capabilities_blob={}, notes=None)
        endpoint = transport.bind(spec)
        from pal.llm.native_http_codec import BoundProviderHttp
        assert isinstance(endpoint.transport, BoundProviderHttp)
        frames = list(endpoint.frames(EncodedTransportRequest(
            "request", WireShape(shape), 3,
            {"model": "test", "messages": [], "extra_headers": {"X-Arbitrary": "one"}},
            stream,
        )))
        assert len(frames) == 1 and frames[0].payload["model"] == "test"
    finally:
        transport.close()
        native.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_invalid_request_releases_admission_and_pool_stays_usable(live_session, handler):
    import json

    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    pool = live_session.http_open_pool(True, "")
    request = {
        "method": "POST", "url": f"http://127.0.0.1:{server.server_port}/echo",
        "headers": [["X-Arbitrary", "one".encode().hex()], ["X-Arbitrary", "two".encode().hex()]],
        "body": b"offline".hex(), "framing": "bytes", "timeout_ms": 3000,
        "max_response_bytes": 1024, "max_event_bytes": 1024,
    }
    try:
        # Envelope validation fails before admission. A refused wire request
        # settles the staged slot on its first pull; the pool is not poisoned.
        for _ in range(80):
            with pytest.raises(RuntimeError, match="invalid HTTP bound"):
                live_session.http_submit(pool, json.dumps({**request, "timeout_ms": 0}))
            admission = json.loads(live_session.http_submit(pool, json.dumps({**request, "method": ""})))
            assert admission["kind"] == "admitted"
            identity = admission["request"]
            failure = json.loads(live_session.http_next(identity))
            assert failure == {"kind": "failure", "code": 0, "extent": 0, "transport_code": 0}
            assert live_session.http_close(identity)
        assert not handler.seen
        admission = json.loads(live_session.http_submit(pool, json.dumps(request)))
        assert admission["kind"] == "admitted"
        identity = admission["request"]
        try:
            body = bytearray()
            while True:
                observation = json.loads(live_session.http_next(identity))
                if observation["kind"] == "end":
                    break
                if observation["kind"] == "head":
                    assert observation["status"] == 200
                else:
                    assert observation["kind"] == "chunk"
                    body.extend(bytes.fromhex(observation["bytes"]))
            assert body == b"offline" and len(handler.seen) == 1
        finally:
            assert live_session.http_close(identity)
    finally:
        assert live_session.http_retire(pool)
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_typed_portal_http_values_preserve_binary_and_refuse_invalid_envelope(live_session, handler):
    import json
    if not hasattr(live_session, "transport_values_enabled") or not live_session.transport_values_enabled():
        pytest.skip("typed HTTP value ABI required")
    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    pool = live_session.http_open_pool(True, "")
    identity = None
    try:
        wire = ("POST", f"http://127.0.0.1:{server.server_port}/echo",
                (("X-Arbitrary", b"one"), ("X-Arbitrary", b"two")), b"\0\xff\x80", 0, 3000, 1024, 1024)
        with pytest.raises((TypeError, RuntimeError)):
            live_session.http_submit_value(pool, (*wire[:3], "not bytes", *wire[4:]))
        assert not handler.seen
        receipt = json.loads(live_session.http_submit_value(pool, wire))
        assert receipt["kind"] == "admitted"
        identity = receipt["request"]
        first = live_session.http_next_value(identity)
        assert first[0] == 0 and first[1][0] == 200 and first[1][2] == 0
        assert ("x-repeated", b"one") in tuple((name.lower(), value) for name, value in first[1][1])
        chunks = []
        while True:
            tag, payload = live_session.http_next_value(identity)
            if tag == 4:
                break
            assert tag == 1 and isinstance(payload, bytes)
            chunks.append(payload)
        assert b"".join(chunks) == wire[3]
    finally:
        if identity is not None:
            assert live_session.http_close(identity)
        live_session.http_retire(pool)
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_earlier_http_image_refuses_unavailable_idle_contract():
    from pal.foundation.http_contracts import TimeoutMode, Framing, HttpRequest, HttpTransportError, FailureExtent
    from pal.foundation.native_http import NativeHttpTransport

    class EarlierSession:
        def http_enabled(self): return True
        def transport_values_enabled(self): return True
        def http_open_pool(self, direct, ca): return "1"
        def http_retire(self, pool): return True
        def http_submit_value(self, pool, request): pytest.fail("unsupported deadline reached admission")

    transport = NativeHttpTransport(EarlierSession())
    try:
        pool = transport.open_pool()
        req = HttpRequest("GET", "http://127.0.0.1:1/", (), None, Framing.BYTES, 1000, 1024,
                          TimeoutMode.NETWORK_INACTIVITY)
        with pytest.raises(HttpTransportError) as error:
            list(pool.exchange(req))
        assert error.value.extent is FailureExtent.NOT_CONNECTED
    finally:
        transport.close()
