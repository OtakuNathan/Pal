"""Offline generic WebSocket+FF, and the actual Portal worker integration."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import ssl
import subprocess
import threading

import pytest
from websockets.sync.server import serve
from websockets.exceptions import ConnectionClosed


@pytest.fixture
def driver():
    path = os.environ.get("PAL_NATIVE_WS_DRIVER")
    if not path:
        pytest.skip("native WebSocket driver not built")
    return Path(path)


@pytest.mark.parametrize("mode", ["echo", "large", "limit", "timeout", "cancel", "rejected"])
def test_generic_websocket(driver, mode):
    release = threading.Event()
    def handler(socket):
        try:
            assert socket.request.headers["X-Arbitrary"] == "one"
            if mode == "large":
                assert socket.recv(timeout=3) == b"x" * (2 * 1024 * 1024)
                socket.send([b"y" * 1024 * 1024, b"y" * 1024 * 1024])
                return
            assert socket.recv(timeout=3) == "hello"
            if mode in {"timeout", "cancel"}:
                release.wait(3)
                return
            if mode == "limit":
                socket.send("x" * 20)
                return
            assert socket.ping(b"ping").wait(2)
            socket.send(["hello", "世界"])
            assert socket.recv(timeout=3) == b"\0\xff\x80"
            socket.send(b"\0\xff\x80")
            socket.close(1000, "done")
        except ConnectionClosed:
            if mode not in {"cancel", "limit", "timeout"}:
                raise
    def reject(socket, request):
        if mode == "rejected":
            response = socket.respond(401, "offline test refusal")
            response.headers["x-request-id"] = "offline"
            return response
        return None
    with serve(handler, "127.0.0.1", 0, process_request=reject, close_timeout=.5, max_size=4 * 1024 * 1024) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            result = subprocess.run([str(driver), f"ws://127.0.0.1:{server.socket.getsockname()[1]}/test", mode],
                                    capture_output=True, text=True, timeout=8)
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert result.stdout.strip() == "passed"
        finally:
            release.set(); server.shutdown(); thread.join(2)


def test_verified_wss(driver, tmp_path):
    if not shutil.which("openssl"):
        pytest.skip("openssl required to generate a local TLS trust anchor")
    cert, key = tmp_path / "cert.pem", tmp_path / "key.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", str(key),
                    "-out", str(cert), "-days", "1", "-subj", "/CN=localhost",
                    "-addext", "subjectAltName=DNS:localhost"], check=True, capture_output=True)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    def handler(socket):
        assert socket.recv(timeout=3) == "hello"
        socket.send(["hello", "世界"])
        assert socket.recv(timeout=3) == b"\0\xff\x80"
        socket.send(b"\0\xff\x80"); socket.close(1000, "done")
    with serve(handler, "127.0.0.1", 0, ssl=context, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        try:
            url = f"wss://localhost:{server.socket.getsockname()[1]}/test"
            for args in [("untrusted",), ("echo", str(cert))]:
                result = subprocess.run([str(driver), url, *args], capture_output=True, text=True, timeout=8)
                assert result.returncode == 0, (args, result.stdout, result.stderr)
        finally:
            server.shutdown(); thread.join(2)


@pytest.fixture
def live_session():
    import select
    import sys
    import time

    build = os.environ.get("PAL_NATIVE_LIVE_DIR")
    if not build:
        pytest.skip("Portal native module not built")
    sys.path.insert(0, build)
    try:
        module = pytest.importorskip("_pal_native_resident")
        if not getattr(module, "WS_ENABLED", False):
            pytest.skip("WebSocket-enabled native module required")
        session = module.LiveSession(2, 16, False, False)
        try:
            yield session
        finally:
            session.request_stop()
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                if any(x["type"] == "stopped" for x in json.loads(session.drain_json())):
                    break
                select.select([session.wake_fd()], [], [], .1)
            else:
                pytest.fail("native owner did not stop")
            session.join_json()
    finally:
        sys.path.remove(build)


def test_native_ws_portal_lease_reuse_and_continuation(live_session):
    from dataclasses import replace
    from pal.foundation.native_websocket import NativeWebSocketTransport
    from pal.llm.websocket_transport import ResponsesWebSocketTransport
    from pal.llm.response_lineage import ResponsePrefix
    from tests.test_chatgpt_websocket import _request, _completed

    messages = []
    connections = []
    def handler(socket):
        connections.append(socket.request.headers["Authorization"])
        try:
            while True:
                request = json.loads(socket.recv(timeout=3))
                messages.append(request)
                if "previous_response_id" in request:
                    socket.send(json.dumps({"type": "error", "error": {"code": "previous_response_not_found"}}))
                else:
                    # A fragmented JSON message exercises the generic port;
                    # the transport does not know that it is Responses data.
                    data = json.dumps(_completed())
                    socket.send([data[:10], data[10:]])
        except ConnectionClosed:
            pass
    with serve(handler, "127.0.0.1", 0, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        transport = ResponsesWebSocketTransport(native_port=NativeWebSocketTransport(live_session, direct=True))
        try:
            request = _request(base_url=f"http://127.0.0.1:{server.socket.getsockname()[1]}/v1", timeout_seconds=3)
            assert list(transport.frames(request))[-1].payload["type"] == "response.completed"
            history = [*request.payload["input"], {"role": "user", "content": "new tail"}]
            second = replace(request, response_prefix=ResponsePrefix("response-test", 1, b"verified"),
                             payload={**request.payload, "input": history})
            assert list(transport.frames(second))[-1].payload["type"] == "response.completed"
            assert connections == ["Bearer token"]
            assert len(messages) == 3 and messages[1]["previous_response_id"] == "response-test"
            assert messages[1]["input"] == history[1:] and messages[2]["input"] == history
            assert "previous_response_id" not in messages[2]
            list(transport.frames(replace(second, api_key="rotated-token")))
            assert connections == ["Bearer token", "Bearer rotated-token"]
            assert "previous_response_id" not in messages[3] and messages[3]["input"] == history
        finally:
            transport.close(); server.shutdown(); thread.join(2)


@pytest.mark.parametrize("phase", ["stage", "handshake", "receive"])
def test_native_ws_cancellation(live_session, phase):
    from pal.foundation.native_websocket import NativeWebSocketTransport
    from pal.llm.websocket_transport import ResponsesWebSocketTransport
    from pal.llm.transport_contracts import LLMStreamControl, LLMStreamCancelledError
    from tests.test_chatgpt_websocket import _request
    import time

    entered = threading.Event(); release = threading.Event(); seen = []
    def process_request(socket, request):
        seen.append("handshake")
        if phase == "handshake":
            entered.set(); release.wait(3)
        return None
    def handler(socket):
        try:
            socket.recv(timeout=3)
            seen.append("send"); entered.set(); release.wait(3)
        except ConnectionClosed:
            pass
    with serve(handler, "127.0.0.1", 0, process_request=process_request, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        control = LLMStreamControl(); errors = []
        transport = ResponsesWebSocketTransport(native_port=NativeWebSocketTransport(live_session, direct=True))
        request = _request(base_url=f"http://127.0.0.1:{server.socket.getsockname()[1]}/v1", timeout_seconds=20, stream_control=control)
        def consume():
            try:
                list(transport.frames(request))
            except Exception as exc:
                errors.append(exc)
        worker = threading.Thread(target=consume, daemon=True)
        try:
            if phase == "stage":
                control.cancel("before admission")
                worker.start()
            else:
                worker.start(); assert entered.wait(3)
                control.cancel("interrupt")
            started = time.monotonic(); worker.join(2)
            assert not worker.is_alive() and time.monotonic()-started < 2
            assert len(errors) == 1 and isinstance(errors[0], LLMStreamCancelledError)
            assert control.provider_started == (phase == "receive")
            if phase == "stage":
                assert not seen
            elif phase == "handshake":
                assert seen == ["handshake"]
            assert not transport._connections
        finally:
            release.set(); control.cancel(); worker.join(3); transport.close(); server.shutdown(); thread.join(2)


def test_native_ws_upgrade_receipt_and_no_provider_submission(live_session):
    from pal.foundation.native_websocket import NativeWebSocketTransport, WebSocketUpgradeRejected
    from pal.llm.websocket_transport import ResponsesWebSocketTransport
    from pal.llm.transport_contracts import LLMHTTPTransportError, LLMStreamControl
    from tests.test_chatgpt_websocket import _request

    def process_request(socket, request):
        response = socket.respond(429, '{"error":{"code":"offline_test"}}')
        response.headers["x-request-id"] = "test-request"
        return response
    with serve(lambda _: pytest.fail("upgrade was refused"), "127.0.0.1", 0, process_request=process_request, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        control = LLMStreamControl(); submitted = []
        transport = ResponsesWebSocketTransport(native_port=NativeWebSocketTransport(live_session, direct=True))
        try:
            request = _request(base_url=f"http://127.0.0.1:{server.socket.getsockname()[1]}/v1", timeout_seconds=3,
                stream_control=control, on_submitted=lambda: submitted.append(True))
            with pytest.raises(LLMHTTPTransportError) as exc:
                list(transport.frames(request))
            assert exc.value.status == 429 and exc.value.request_id == "test-request"
            assert isinstance(exc.value.__cause__, WebSocketUpgradeRejected)
            rejection = exc.value.__cause__
            if rejection.body_complete:
                assert exc.value.payload["error"]["code"] == "offline_test"
            else:
                assert exc.value.payload["error"]["code"] == "request_failed"
            assert not control.provider_started and not submitted and not transport._connections
        finally:
            transport.close(); server.shutdown(); thread.join(2)


def test_native_ws_staged_cancel_has_no_wire_effect(live_session):
    from pal.foundation.native_websocket import NativeWebSocketTransport, WebSocketConnect, WebSocketError
    seen = []
    def process_request(socket, request):
        seen.append(True)
        return None
    with serve(lambda _: None, "127.0.0.1", 0, process_request=process_request) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        connection = NativeWebSocketTransport(live_session, direct=True).stage(WebSocketConnect(
            f"ws://127.0.0.1:{server.socket.getsockname()[1]}/offline"))
        try:
            connection.cancel()
            with pytest.raises(WebSocketError, match="cancelled"):
                connection.open()
            assert not seen
        finally:
            connection.close(); server.shutdown(); thread.join(2)


def test_native_ws_idle_close_is_observed(live_session):
    from pal.foundation.native_websocket import NativeWebSocketTransport, WebSocketConnect
    import time
    finished = threading.Event()
    def handler(socket):
        socket.close(1000, "idle close")
        finished.set()
    with serve(handler, "127.0.0.1", 0, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        connection = NativeWebSocketTransport(live_session, direct=True).stage(WebSocketConnect(
            f"ws://127.0.0.1:{server.socket.getsockname()[1]}/offline"))
        try:
            connection.open()
            assert finished.wait(2)
            deadline = time.monotonic() + 2
            while connection.is_open() and time.monotonic() < deadline:
                time.sleep(.01)
            assert not connection.is_open()
        finally:
            connection.close(); server.shutdown(); thread.join(2)


@pytest.mark.parametrize("mode", ["normal", "cancel", "pre_cancel", "shutdown", "close_waiter"])
def test_ws_bridge_worker(mode):
    driver = os.environ.get("PAL_NATIVE_WS_BRIDGE_DRIVER")
    if not driver:
        pytest.skip("native WebSocket bridge driver not supplied")
    release = threading.Event(); seen = []
    def handler(socket):
        seen.append(True)
        try:
            assert socket.recv(timeout=3) == "hello"
            if mode in {"cancel", "shutdown", "close_waiter"}:
                release.wait(3)
            else:
                socket.send("hello")
                release.wait(3)
        except ConnectionClosed:
            pass
    with serve(handler, "127.0.0.1", 0, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        try:
            result = subprocess.run([driver, f"ws://127.0.0.1:{server.socket.getsockname()[1]}/test", mode],
                                    capture_output=True, text=True, timeout=8)
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert result.stdout.strip() == "passed"
            if mode == "pre_cancel":
                assert not seen
        finally:
            release.set(); server.shutdown(); thread.join(2)


def test_generated_websocket_phase_contract():
    binary = os.environ.get("PAL_NATIVE_WS_PHASE_DRIVER")
    if not binary:
        pytest.skip("generated WebSocket phase driver not built")
    result = subprocess.run([binary], capture_output=True, text=True, timeout=5)
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert result.stdout.strip() == "95 phase/event/evidence cases passed"


@pytest.mark.parametrize("mode", ["fresh_probe", "pre_cancel", "duplicate_open",
                                  "rejected_terminal", "peer_terminal", "handshake_cancel"])
def test_websocket_phase_admission_and_irreversible_detach(driver, mode):
    seen = []
    release = threading.Event()

    def process_request(socket, request):
        seen.append(request.path)
        if mode == "rejected_terminal":
            return socket.respond(401, "offline refusal")
        if mode == "handshake_cancel":
            release.wait(3)
        return None

    def handler(socket):
        try:
            if mode == "duplicate_open":
                assert socket.recv(timeout=3) == "hello"
                socket.send("still open")
                release.wait(3)
            elif mode == "peer_terminal":
                socket.close(1000, "done")
            elif mode == "handshake_cancel":
                # A delayed handshake must not restore client authority.
                release.wait(3)
            else:
                pytest.fail(f"unexpected admitted handshake in {mode}")
        except ConnectionClosed:
            pass

    with serve(handler, "127.0.0.1", 0, process_request=process_request, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            result = subprocess.run([str(driver), f"ws://127.0.0.1:{server.socket.getsockname()[1]}/phase", mode],
                                    capture_output=True, text=True, timeout=8)
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert result.stdout.strip() == "passed"
            assert seen == ([] if mode in {"fresh_probe", "pre_cancel"} else ["/phase"])
        finally:
            release.set()
            server.shutdown()
            thread.join(2)


def test_websocket_owner_pin_survives_connection_wrapper(driver):
    result = subprocess.run([str(driver), "ws://127.0.0.1:1/test", "owner_pin"],
                            capture_output=True, text=True, timeout=8)
    assert result.returncode == 0, (result.stdout, result.stderr)


def test_websocket_bridge_refuses_invalid_capacity_without_wake():
    driver = os.environ.get("PAL_NATIVE_WS_BRIDGE_DRIVER")
    if not driver:
        pytest.skip("native WebSocket bridge driver not supplied")
    result = subprocess.run([driver, "ws://127.0.0.1:1/test", "bad_bridge"],
                            capture_output=True, text=True, timeout=8)
    assert result.returncode == 0 and result.stdout.strip() == "passed", result.stderr


def test_typed_portal_websocket_values_preserve_binary_and_keep_connection(live_session):
    if not hasattr(live_session, "transport_values_enabled") or not live_session.transport_values_enabled():
        pytest.skip("typed WebSocket value ABI required")

    def echo(socket):
        for data in socket:
            socket.send(data)

    with serve(echo, "127.0.0.1", 0) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        identity = live_session.ws_stage_value((
            f"ws://127.0.0.1:{server.socket.getsockname()[1]}/offline", (), True, None, 3000, 4096,
        ))
        try:
            assert live_session.ws_perform_value(identity, (0, None))[0] == 0
            assert live_session.ws_perform_value(identity, (3, None)) == (3, True)
            with pytest.raises((TypeError, RuntimeError)):
                live_session.ws_perform_value(identity, (1, (False, "not bytes", 3000)))
            for text, value in [(False, b"\0\xff\x80"), (True, "继续".encode())]:
                assert live_session.ws_perform_value(identity, (1, (text, value, 3000))) == (1, None)
                assert live_session.ws_perform_value(identity, (2, 3000)) == (2, (text, value))
        finally:
            assert live_session.ws_close(identity)
            server.shutdown()
            thread.join(2)


@pytest.mark.parametrize("mode", ["chunk_text", "chunk_binary", "chunk_invalid"])
def test_generic_websocket_immutable_chunk_message(driver, mode):
    seen = []
    def handler(socket):
        value = socket.recv(timeout=5)
        seen.append(value)
        socket.send("ok")
    with serve(handler, "127.0.0.1", 0, close_timeout=.5, max_size=4 * 1024 * 1024) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            url = f"ws://127.0.0.1:{server.socket.getsockname()[1]}/test"
            result = subprocess.run([str(driver), url, mode], capture_output=True, text=True, timeout=8)
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert result.stdout.strip() == "passed"
            expected = {"chunk_text": "hello世界" + "x" * (10 * 128 * 1024),
                        "chunk_binary": b"\0\xff\x80" + b"x" * (1024 * 1024) + b"y" * (1024 * 1024),
                        "chunk_invalid": "hello"}
            assert seen == [expected[mode]]
        finally:
            server.shutdown()
            thread.join(2)



def test_generic_websocket_cancel_fragmented_send(driver):
    release = threading.Event()
    def handler(socket):
        release.wait(4)
    with serve(handler, "127.0.0.1", 0, close_timeout=.5, max_queue=1, max_size=64 * 1024 * 1024) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            url = f"ws://127.0.0.1:{server.socket.getsockname()[1]}/test"
            result = subprocess.run([str(driver), url, "chunk_cancel"], capture_output=True, text=True, timeout=8)
            assert result.returncode == 0, (result.stdout, result.stderr)
        finally:
            release.set()
            server.shutdown()
            thread.join(2)
