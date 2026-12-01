"""The actual FF model host owns dynamically published shape generations."""
from __future__ import annotations

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import threading

import pytest
from pal.llm.serde import request_to_payload
from tests.isolated_demo.developer.test_native_model_service import request


def test_model_host_replacement_and_abandoned_stream_join():
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model host build not supplied")
    root = Path(root).resolve()
    driver = root / "native_model_host_driver"
    if not driver.exists():
        pytest.skip("native model host driver not built")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            assert self.headers["X-Arbitrary"] == "one"
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            prefix = self.path.split("/")[1]
            payload = {"id": prefix, "model": "offline", "choices": [{"index": 0,
                "message": {"role": "assistant", "content": f"native {prefix}"}, "finish_reason": "stop"}],
                "usage": {"prompt_tokens": 10, "completion_tokens": 3}}
            data = json.dumps(payload).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            try:
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass

        def log_message(self, format, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        result = subprocess.run([str(driver), str(root / "pal_model_openai_completion.so"),
                                 str(root / "pal_model_anthropic_messages.so"),
                                 f"http://127.0.0.1:{server.server_port}"],
                                input=json.dumps(request_to_payload(request()), ensure_ascii=False),
                                capture_output=True, text=True, timeout=15)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert "unjoined" not in result.stderr and "unresolved" not in result.stderr
        rows = json.loads(result.stdout)
        assert [row["message"]["parts"][0]["text"] for row in rows] == ["native old", "native new"]
        assert [row["message"]["message_id"] for row in rows] == ["old", "new"]
        paths = [path for path, _ in seen]
        assert "/old/v1/chat/completions" in paths and "/new/v1/chat/completions" in paths
        assert not any("wrong" in path for path in paths)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


from tests.test_native_live_bridge import native_module  # noqa: E402,F401


def test_portal_native_model_host_owns_generation_and_submission(native_module):
    from dataclasses import replace
    from pal.llm.native_model_service import (
        NativeActivity, NativeCancelled, NativeComplete, NativeEndpointConfig, NativeModelError,
        NativeModelHost, NativeModelMountError, FailureKind, RegistryCode,
    )

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, data, self.headers["X-Arbitrary"]))
            prefix = self.path.split("/")[1]
            payload = {"id": prefix, "model": "offline", "choices": [{"index": 0,
                "message": {"role": "assistant", "content": f"native {prefix}"}, "finish_reason": "stop"}],
                "usage": {"prompt_tokens": 10, "completion_tokens": 3}}
            encoded = json.dumps(payload).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(encoded)))
            self.send_header("X-Receipt", prefix)
            self.end_headers()
            self.wfile.write(encoded)

        def log_message(self, format, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module, capacity=8)
    try:
        base = f"http://127.0.0.1:{server.server_port}"
        config = NativeEndpointConfig("endpoint", "offline", base + "/old/v1",
                                      "openai_completion", "scope", (("X-Arbitrary", "one"),), direct=True)
        host.mount(config)
        with pytest.raises(NativeModelError) as unsupported:
            host.generate("endpoint", replace(request(), metadata={"unknown_native_feature": True}),
                          "refused", stream=False, timeout_ms=3000)
        assert unsupported.value.failure.kind is FailureKind.UNSUPPORTED
        assert not seen
        with pytest.raises(NativeModelError) as mismatch:
            host.generate("endpoint", request(), "mismatch", stream=False, timeout_ms=3000,
                          expected_wire={"different": True})
        assert mismatch.value.failure.kind is FailureKind.UNSUPPORTED
        prepared = host.generate("endpoint", request(), "prepared", stream=False, timeout_ms=3000)
        host.cancel(prepared.stream_id)
        assert isinstance(host.next(prepared.stream_id), NativeCancelled)
        host.close_stream(prepared.stream_id)
        assert not seen
        old_receipt = host.generate("endpoint", request(), "old", stream=False, timeout_ms=3000)
        old = old_receipt.stream_id
        assert old_receipt.wire_bytes > 0
        host.mount(replace(config, base_url=base + "/new/v1"))
        new = host.generate("endpoint", request(), "new", stream=False, timeout_ms=3000).stream_id
        assert old != new
        # Concurrent credential/config refreshes select and pin exactly the
        # submitted generation. No Python-side mount-then-bind race.
        from concurrent.futures import ThreadPoolExecutor
        atomic_a = replace(config, base_url=base + "/atomic-a/v1", headers=(("X-Arbitrary", "a"),))
        atomic_b = replace(config, base_url=base + "/atomic-b/v1", headers=(("X-Arbitrary", "b"),))
        with ThreadPoolExecutor(max_workers=2) as workers:
            a = workers.submit(host.generate, "endpoint", request(), "atomic-a", stream=False,
                               timeout_ms=3000, config=atomic_a)
            b = workers.submit(host.generate, "endpoint", request(), "atomic-b", stream=False,
                               timeout_ms=3000, config=atomic_b)
            atomic_streams = [a.result().stream_id, b.result().stream_id]
        assert not seen
        assert not host.shutdown()  # close new admissions, retain existing handles
        with pytest.raises(NativeModelError) as closed:
            host.generate("endpoint", request(), "late", stream=False, timeout_ms=3000)
        assert closed.value.failure.kind is FailureKind.CLOSED

        def finish(stream):
            receipts = []
            for _ in range(100):
                item = host.next(stream)
                if isinstance(item, NativeActivity) and item.http_status is not None:
                    receipts.append(item)
                elif isinstance(item, NativeComplete):
                    assert len(receipts) == 1 and receipts[0].http_status == 200
                    assert any(name.lower() == b"x-receipt" for name, _ in receipts[0].headers)
                    host.close_stream(stream)
                    return item.response
            raise AssertionError("native stream did not join")

        assert [finish(old).text, finish(new).text] == ["native old", "native new"]
        assert [finish(number).text for number in atomic_streams] == ["native atomic-a", "native atomic-b"]
        assert [(path.split("/")[1], header) for path, _, header in seen] == [
            ("old", "one"), ("new", "one"), ("atomic-a", "a"), ("atomic-b", "b"),
        ]
        assert host.shutdown()
        with pytest.raises(NativeModelMountError) as retired:
            host.mount(config)
        assert retired.value.code is RegistryCode.CLOSED
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
