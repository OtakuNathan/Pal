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


from tests.test_native_frozen_span import native_root  # noqa: E402,F401
from tests.test_native_live_bridge import native_module  # noqa: E402,F401



@pytest.mark.parametrize("mode", ["--typed-catalogue", "--typed-async", "--typed-async-stream"])
def test_standalone_typed_catalogue_generation_uses_actual_model_port(mode):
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
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            response = {"id": "provider", "model": "offline", "choices": [{"index": 0,
                "message": {"role": "assistant", "content": "native typed answer"}, "finish_reason": "stop"}],
                "usage": {"prompt_tokens": 9, "completion_tokens": 4}}
            if mode == "--typed-async-stream":
                frames = [
                    {"id": "provider", "model": "offline", "choices": [{"index": 0, "delta": {"role": "assistant", "content": None}}]},
                    {"choices": [{"index": 0, "delta": {"content": "native "}}]},
                    {"choices": [{"index": 0, "delta": {"content": "typed answer"}}]},
                    {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
                    {"choices": [], "usage": {"prompt_tokens": 9, "completion_tokens": 4}},
                ]
                data = b"".join(f"data: {json.dumps(frame)}\n\n".encode() for frame in frames) + b"data: [DONE]\n\n"
            else:
                data = json.dumps(response).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if mode == "--typed-async-stream" else "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, format, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        # No request JSON or Python model runtime is supplied to the
        # executable; only the offline shape and fixture address.
        result = subprocess.run([str(driver), mode, str(root / "pal_model_openai_completion.so"),
                                 f"http://127.0.0.1:{server.server_port}/v1"], stdin=subprocess.DEVNULL,
                                capture_output=True, text=True, timeout=15,
                                env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python"})
        assert result.returncode == 0, (result.stdout, result.stderr)
        response = json.loads(result.stdout)
        assert response["message"]["parts"][0]["text"] == "native typed answer"
        assert response["message"]["message_id"] == "typed-response"
        assert len(seen) == 1  # stale catalogue admission never reached the provider
        path, wire = seen[0]
        assert path == "/v1/chat/completions" and wire["model"] == "offline"
        assert wire["messages"] == [{"role": "user", "content": [{"type": "text", "text": "typed native user"}]}]
        assert wire["max_tokens"] == 64
        assert bool(wire.get("stream")) == (mode == "--typed-async-stream")
        assert not wire.get("tools")
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_portal_native_model_host_owns_generation_and_submission(native_module):
    from dataclasses import replace
    from pal.llm.native_model_service import (
        NativeActivity, NativeCancelled, NativeComplete, NativeEndpointConfig, NativeFailure, NativeModelError,
        NativeModelHost, NativeModelMountError, NativePollError, PollCode, FailureKind, RegistryCode,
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
        if host.retains_mount_plan:
            pin = host.prepare_endpoint_plan(config)
            host.mount(pin)
            # A different pin with identical configuration is also idempotent.
            host.mount(host.prepare_endpoint_plan(config))
            with pytest.raises(NativeModelError) as wrong_binding:
                host.generate("another", request(), "wrong", stream=False, timeout_ms=3000, config=pin)
            assert wrong_binding.value.failure.kind is FailureKind.INVALID_REQUEST
            assert not seen
            with pytest.raises(NativeModelMountError):
                host.mount(host.prepare_endpoint_plan(replace(config, connection_scope="")))
        else:
            host.mount(config)
        # Local request annotations are no longer model feature admission.
        # A later actual send must match the otherwise identical plain request.
        owner_annotated = replace(request(), metadata={"unknown_native_feature": True})
        with pytest.raises(NativeModelError) as mismatch:
            host.generate("endpoint", request(), "mismatch", stream=False, timeout_ms=3000,
                          expected_wire={"different": True})
        assert mismatch.value.failure.kind is FailureKind.UNSUPPORTED
        prepared = host.generate("endpoint", request(), "prepared", stream=False, timeout_ms=3000)
        host.cancel(prepared.stream_id)
        assert isinstance(host.next(prepared.stream_id), NativeCancelled)
        host.close_stream(prepared.stream_id)
        assert not seen
        old_receipt = host.generate("endpoint", owner_annotated, "old", stream=False, timeout_ms=3000)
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
        if host.retains_mount_plan:
            atomic_a = host.prepare_endpoint_plan(atomic_a)
            atomic_b = host.prepare_endpoint_plan(atomic_b)
        with ThreadPoolExecutor(max_workers=2) as workers:
            a = workers.submit(host.generate, "endpoint", request(), "atomic-a", stream=False,
                               timeout_ms=3000, config=atomic_a)
            b = workers.submit(host.generate, "endpoint", request(), "atomic-b", stream=False,
                               timeout_ms=3000, config=atomic_b)
            atomic_streams = [a.result().stream_id, b.result().stream_id]
        assert not seen
        polled = host.generate("endpoint", request(), "poll", stream=False, timeout_ms=3000,
                               config=replace(config, base_url=base + "/poll/v1"), poll=True)
        assert polled.poll_fd is not None
        assert isinstance(host.next(polled.stream_id), NativeFailure)
        with ThreadPoolExecutor(max_workers=1) as workers:
            with pytest.raises(NativePollError) as wrong_owner:
                workers.submit(host.begin_poll, polled.stream_id).result()
        assert wrong_owner.value.code is PollCode.WRONG_OWNER
        import select
        for _ in range(100):
            ticket = host.begin_poll(polled.stream_id)
            with pytest.raises(NativePollError) as busy:
                host.begin_poll(polled.stream_id)
            assert busy.value.code is PollCode.BUSY
            with pytest.raises(NativePollError):
                host.close_poll(polled.stream_id)
            assert host.take_poll(polled.stream_id, ticket + 1)[1].code is PollCode.STALE
            assert select.select([polled.poll_fd], [], [], 3)[0]
            if host.presents_native_updates:
                observed, error = host.take_presentation_poll(polled.stream_id, ticket, "poll")
                assert host.take_poll(polled.stream_id, ticket)[1].code is PollCode.STALE
                assert host.take_presentation_poll(polled.stream_id, ticket, "poll")[1].code is PollCode.STALE
            else:
                observed, error = host.take_poll(polled.stream_id, ticket)
                assert host.take_poll(polled.stream_id, ticket)[1].code is PollCode.STALE
            assert error is None and observed is not None
            if isinstance(observed, NativeComplete):
                assert observed.response.text == "native poll"
                break
        else:
            raise AssertionError("polled native stream did not complete")
        host.close_poll(polled.stream_id)
        host.close_stream(polled.stream_id)
        with pytest.raises(NativePollError) as missing:
            host.begin_poll(polled.stream_id)
        assert missing.value.code is PollCode.MISSING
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
            ("poll", "one"), ("old", "one"), ("new", "one"), ("atomic-a", "a"), ("atomic-b", "b"),
        ]
        assert seen[1][1] == seen[2][1]  # owner metadata never entered the provider document
        assert "unknown_native_feature" not in json.dumps(seen[1][1])
        assert host.shutdown()
        with pytest.raises(NativeModelMountError) as retired:
            host.mount(config)
        assert retired.value.code is RegistryCode.CLOSED
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_native_runtime_mount_plan_reuses_config_and_observes_credentials(native_module, tmp_path, monkeypatch):
    import asyncio
    from types import SimpleNamespace
    from pal.llm import EndpointResolver, LLMRuntime
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_llm_runtime_ir import _Settings, _endpoint, _request

    if not getattr(native_module, "MODEL_MOUNT_PIN_ENABLED", False):
        pytest.skip("immutable native mount pins required")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, self.headers["Authorization"], request["model"]))
            body = json.dumps({
                "id": "local", "model": request["model"],
                "choices": [{"index": 0, "message": {"role": "assistant", "content": "native"},
                             "finish_reason": "stop"}],
                "usage": {"prompt_tokens": 10, "completion_tokens": 3},
            }).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    class Credential:
        key = "first"
        resolves = 0

        def resolve(self, _):
            self.resolves += 1
            return self.key

        def refresh(self):
            self.key = "refreshed"

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    endpoint = _endpoint()
    endpoint.context_window = 200000
    endpoint.base_url = f"http://127.0.0.1:{server.server_port}/v1"
    endpoint.default_thinking_level = "off"
    endpoint.supports_streaming = False
    credential = Credential()
    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=credential.resolve),
        native_model_host=host,
    )
    runtime = LLMRuntime(endpoint_resolver=EndpointResolver(endpoints=(endpoint,)),
                         settings_repository=_Settings(), endpoint_invoker=invoker,
                         config=SimpleNamespace(runtime_root=tmp_path, llm_endpoint_retry_attempts=1,
                                                llm_request_timeout_seconds=20))
    encodes = []
    original_encode = host._encode_mount_config

    def encode(config):
        encodes.append(config.endpoint_id)
        return original_encode(config)

    monkeypatch.setattr(host, "_encode_mount_config", encode)

    async def generate():
        updates = [update async for update in runtime.generate(_request())]
        assert updates[-1].response.text == "native"

    async def run():
        await generate()
        assert len(encodes) == 1
        initial = credential.resolves
        await generate()
        assert len(encodes) == 1 and credential.resolves > initial
        credential.key = "second"
        await generate()
        assert len(encodes) == 2
        assert invoker.refresh_credentials()
        await generate()
        assert len(encodes) == 3
        assert seen == [
            ("/v1/chat/completions", f"Bearer {key}", endpoint.model_id)
            for key in ("first", "first", "second", "refreshed")
        ]
        # Cache lookup must not trust user-defined equality to bypass
        # the compiler's replay-binding validation.
        cached = host._endpoint_plans[endpoint.endpoint_id]

        class EqualAnything:
            def __eq__(self, _):
                return True

        assert host.cached_endpoint_plan(endpoint.endpoint_id, cached.generation, credential.key,
                                         ((EqualAnything(), "ep", "model"),)) is None
        assert host.cached_endpoint_plan(endpoint.endpoint_id, object(), credential.key, cached.bindings) is None
        host.retain_endpoints(())
        assert not host._endpoint_plans

    try:
        asyncio.run(run())
    finally:
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_native_preview_commit_prefix_and_linked_tool_parity(native_module, monkeypatch):
    from dataclasses import replace
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import LLMResponseDeltaKind, NativePreviewMetadata, NativePreviewParts, WireShape
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.shapes import codec_for_shape
    from pal.llm.shapes.base import ShapeContext, _JSONFrame
    from pal.llm.transport import DirectEndpointTransport
    from pal.shared.json_values import thaw_json
    from tests.test_llm_runtime_ir import _endpoint

    if not getattr(native_module, "MODEL_PREVIEW_COMMITS_ENABLED", False):
        pytest.skip("native preview commitment receipts required")
    frames = [
        {"type": "message_start", "message": {"id": "streamed", "model": "offline", "role": "assistant",
         "content": [], "usage": {"input_tokens": 10, "output_tokens": 0}}},
        {"type": "content_block_start", "index": 0, "content_block": {"type": "text", "text": ""}},
        {"type": "content_block_delta", "index": 0, "delta": {"type": "text_delta", "text": "first"}},
        {"type": "content_block_stop", "index": 0},
        {"type": "content_block_start", "index": 1, "content_block": {"type": "tool_use", "id": "call-1", "name": "read", "input": {}}},
        {"type": "content_block_delta", "index": 1, "delta": {"type": "input_json_delta", "partial_json": '{"path":"a"}'}},
        {"type": "content_block_stop", "index": 1},
        {"type": "content_block_start", "index": 2, "content_block": {"type": "text", "text": ""}},
        {"type": "content_block_delta", "index": 2, "delta": {"type": "text_delta", "text": "second"}},
        {"type": "content_block_stop", "index": 2},
        {"type": "message_delta", "delta": {"stop_reason": "tool_use"}, "usage": {"output_tokens": 3}},
        {"type": "message_stop"},
    ]

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            body = "".join("event: " + row["type"] + "\ndata: " + json.dumps(row) + "\n\n" for row in frames).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    endpoint = _endpoint(model_id="offline")
    endpoint.wire_shape = "anthropic_messages"
    endpoint.base_url = f"http://127.0.0.1:{server.server_port}/v1"
    endpoint.default_thinking_level = "off"
    endpoint.thinking_levels_blob = ["off"]
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
                                   native_model_host=host)
    reads = []
    original = native_module.read_preview_commits

    def read(pin):
        reads.append(pin)
        return original(pin)

    monkeypatch.setattr(native_module, "read_preview_commits", read)
    try:
        updates = list(invoker.invoke_updates(endpoint, request(), timeout_seconds=5))
        previews = [u for u in updates if u.delta_kind != LLMResponseDeltaKind.STATE]
        assert previews and not reads
        assert all(type(u.response.message.parts) is NativePreviewParts for u in previews)
        assert all(type(u.response.message.metadata) is NativePreviewMetadata for u in previews)
        assert all(not u.response.message.metadata.materialized for u in previews)
        assert [u.native_delta.sequence for u in previews] == list(range(1, len(previews) + 1))
        assert all(u.response.message.parts.receipt is u.response.message.metadata.receipt for u in previews)
    finally:
        invoker.close()
        server.shutdown()
        server.server_close()
        thread.join(2)

    # The native owner is gone. A compatibility reader still sees each
    # original committed prefix in insertion order, never the final stream.
    portable = list(codec_for_shape(WireShape.ANTHROPIC_MESSAGES).decode(
        [_JSONFrame(i, row) for i, row in enumerate(frames)],
        ShapeContext(WireShape.ANTHROPIC_MESSAGES, endpoint.endpoint_id, endpoint.model_id),
    ))

    def semantic(update):
        message = update.response.message
        def relative(item_id):
            return item_id.removeprefix(message.message_id + ":")
        items = thaw_json(message.metadata)["committed_items"]
        return (update.delta_kind, update.text_delta, relative(update.item_id), update.item_kind, update.tool_call,
                tuple(message.parts), update.response.finish_reason,
                [(relative(item["item_id"]), item["item_kind"]) for item in items])

    assert [semantic(u) for u in updates] == [semantic(u) for u in portable]
    assert reads
    before = len(reads)
    assert [semantic(u) for u in updates] == [semantic(u) for u in portable]
    assert len(reads) == before
    committed = [u for u in previews if u.delta_kind == LLMResponseDeltaKind.ITEM_COMMITTED]
    assert [u.response.message.metadata.receipt.committed_count for u in committed] == [1, 2, 3]
    assert committed[1].tool_call == next(u.tool_call for u in previews if u.delta_kind == LLMResponseDeltaKind.TOOL_CALL)
    if getattr(native_module, "HISTORY_RESPONSE_PIN_ENABLED", False):
        # The public stream still carries the original delta publication
        # proof, independently of the private resident presentation path.
        from pal.foundation.fd_lease import FdLeaseInvariantError, _require_detached_value
        from pal.foundation.native_ir_pin import NativeIRPin, NativeIRPinKind
        from pal.llm.serde import message_to_payload
        from pal.memory.native_turn_storage import native_turn_table_factory
        from pal.memory.turn_ir import L1TurnStore
        direct = L1TurnStore(table_factory=native_turn_table_factory(native_module))
        portable_table = L1TurnStore()
        portable_table.append(direct.begin("parity", user_text="fixed"))
        for update in previews:
            delta = update.native_delta
            assert delta is not None
            _require_detached_value(delta.pin)
            with pytest.raises(FdLeaseInvariantError):
                _require_detached_value(delta.pin.handle)
            with pytest.raises(ValueError, match="invalid detached"):
                NativeIRPin(NativeIRPinKind.RESPONSE, delta.pin.handle)
            assert direct.stream_native_delta("parity", delta, "stamp")
            msg = replace(update.response.message, parts=tuple(update.response.message.parts),
                          semantic_kind="assistant_tool_call" if update.response.tool_calls else "assistant_reply", metadata={
                              **update.response.message.metadata, "conversation_timestamp": "stamp"})
            portable_table.stream_assistant("parity", msg)
            one, two = direct.get("parity"), portable_table.get("parity")
            assert one.revision == two.revision
            assert [message_to_payload(m) for m in one.messages] == [message_to_payload(m) for m in two.messages]
            assert replace(update, response=replace(update.response, message=msg)).native_delta is None
    original_message = committed[1].response.message
    assert replace(original_message).metadata is original_message.metadata
    authored = replace(original_message, parts=tuple(original_message.parts))
    assert type(authored.metadata) is not NativePreviewMetadata
    assert thaw_json(authored.metadata) == thaw_json(original_message.metadata)
    with pytest.raises(TypeError):
        authored.metadata["committed_items"][0]["item_id"] = "changed"



@pytest.mark.parametrize("mode", ["success", "protocol", "wall_timeout"])
def test_native_resident_presentation_matches_public_stream(native_module, tmp_path, monkeypatch, mode):
    import asyncio
    from types import SimpleNamespace
    from pal.llm import EndpointResolver, LLMRuntime
    from pal.llm import runtime as llm_runtime
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import LLMFinishReason, LLMResponseDeltaKind, LLMResponseUpdate, NativePresentationUpdate
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.transport import DirectEndpointTransport
    from pal.shared.json_values import thaw_json
    from tests.test_llm_runtime_ir import _Settings, _endpoint, _request

    if not getattr(native_module, "MODEL_PRESENTATION_POLL_ENABLED", False):
        pytest.skip("native presentation poll required")
    release = threading.Event()
    requests = []
    prefix = [
        {"type": "message_start", "message": {"id": "streamed", "model": "offline", "role": "assistant",
         "content": [], "usage": {"input_tokens": 10, "output_tokens": 0}}},
        {"type": "content_block_start", "index": 0, "content_block": {"type": "text", "text": ""}},
        {"type": "content_block_delta", "index": 0, "delta": {"type": "text_delta", "text": "first"}},
        {"type": "content_block_stop", "index": 0},
        {"type": "content_block_start", "index": 1, "content_block": {"type": "tool_use", "id": "call-1", "name": "read", "input": {}}},
        {"type": "content_block_delta", "index": 1, "delta": {"type": "input_json_delta", "partial_json": '{"path":"a"}'}},
        {"type": "content_block_stop", "index": 1},
    ]
    tail = [{"type": "message_delta", "delta": {"stop_reason": "tool_use"}, "usage": {"output_tokens": 3}},
            {"type": "message_stop"}]

    def encode(frames):
        return "".join("event: " + row["type"] + "\ndata: " + json.dumps(row) + "\n\n" for row in frames).encode()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            body = encode(prefix + tail) if mode == "success" else encode(prefix)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body) + (1 if mode == "wall_timeout" else 0)))
            self.end_headers()
            try:
                self.wfile.write(body)
                self.wfile.flush()
                if mode == "wall_timeout":
                    release.wait(5)
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    endpoint = _endpoint(model_id="offline")
    endpoint.wire_shape = "anthropic_messages"
    endpoint.base_url = f"http://127.0.0.1:{server.server_port}/v1"
    endpoint.context_window = 200000
    endpoint.default_thinking_level = "off"
    endpoint.thinking_levels_blob = ["off"]
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
                                   native_model_host=host)
    runtime = LLMRuntime(endpoint_resolver=EndpointResolver(endpoints=(endpoint,)),
                         settings_repository=_Settings(), endpoint_invoker=invoker,
                         config=SimpleNamespace(runtime_root=tmp_path, llm_endpoint_retry_attempts=1,
                            llm_stream_wall_timeout_seconds=1 if mode == "wall_timeout" else 10,
                            llm_request_timeout_seconds=20))
    materializations = []
    original = llm_runtime.materialize_presentation

    def materialize(update):
        materializations.append(update)
        return original(update)

    monkeypatch.setattr(llm_runtime, "materialize_presentation", materialize)

    async def run():
        public = [update async for update in runtime.generate(_request())]
        assert all(type(update) is LLMResponseUpdate for update in public)
        lean = [update async for update in runtime.generate_presentation(_request())]
        assert all(type(update) is NativePresentationUpdate for update in lean[:-1])
        assert type(lean[-1]) is LLMResponseUpdate
        assert [(u.delta_kind, u.text_delta) for u in lean] == [(u.delta_kind, u.text_delta) for u in public]
        assert [u.preview.sequence for u in lean[:-1]] == list(range(1, len(lean)))
        assert [u.has_semantics for u in lean[:-1]] == [bool(u.response.message.parts) for u in public[:-1]]
        assert any(u.delta_kind == LLMResponseDeltaKind.TOOL_CALL for u in lean[:-1])
        expected = LLMFinishReason.TOOL_CALLS if mode == "success" else LLMFinishReason.ERROR
        assert lean[-1].response.finish_reason is public[-1].response.finish_reason is expected
        assert lean[-1].response.text == public[-1].response.text
        assert lean[-1].response.tool_calls == public[-1].response.tool_calls
        assert len(requests) == 2 and requests[0] == requests[1]
        assert host.shutdown()
        if mode == "success":
            assert not materializations
            assert lean[-1].completion is not None
        else:
            assert len(materializations) == 1 and materializations[0] is lean[-2]
            assert lean[-1].response.message.metadata["partial_output_chars"] == 5
            assert lean[-1].response.message.metadata["failure_kind"] == public[-1].response.message.metadata["failure_kind"]

        # Explicit cold read from detached preview after the host is joined.
        for narrow, full in zip(lean[:-1], public[:-1]):
            snapshot = original(narrow)
            assert tuple(snapshot.message.parts) == tuple(full.response.message.parts)
            assert snapshot.finish_reason == full.response.finish_reason
            one = thaw_json(snapshot.message.metadata)["committed_items"]
            two = thaw_json(full.response.message.metadata)["committed_items"]
            assert [(x["item_id"].removeprefix(snapshot.message.message_id + ":"), x["item_kind"]) for x in one] == [
                (x["item_id"].removeprefix(full.response.message.message_id + ":"), x["item_kind"]) for x in two]

    try:
        asyncio.run(run())
    finally:
        release.set()
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("mode", ["cancel", "wall_timeout"])
@pytest.mark.parametrize("presentation", [False, True])
def test_native_runtime_poll_cancellation_joins_receipt(native_module, tmp_path, monkeypatch, mode, presentation):
    import asyncio
    from dataclasses import replace
    from types import SimpleNamespace

    from pal.llm import EndpointResolver, LLMRuntime
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import LLMFinishReason
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_llm_runtime_ir import _Settings, _endpoint, _request

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    if presentation and not getattr(native_module, "MODEL_PRESENTATION_POLL_ENABLED", False):
        pytest.skip("native presentation poll required")
    entered = threading.Event()
    release = threading.Event()
    requests: list[dict] = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            entered.set()
            release.wait(5)
            # Delayed head forces the first native pull to own a live receipt.
            self.send_response(200)
            self.send_header("Content-Length", "0")
            self.end_headers()

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    endpoint = _endpoint()
    endpoint.context_window = 200000
    endpoint.base_url = f"http://127.0.0.1:{server.server_port}/v1"
    endpoint.default_thinking_level = "off"
    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=lambda _: "local-test"),
        native_model_host=host,
    )
    runtime = LLMRuntime(endpoint_resolver=EndpointResolver(endpoints=(endpoint,)),
                         settings_repository=_Settings(), endpoint_invoker=invoker,
                         config=SimpleNamespace(runtime_root=tmp_path, llm_endpoint_retry_attempts=1,
                                                llm_stream_wall_timeout_seconds=1 if mode == "wall_timeout" else 10,
                                                llm_request_timeout_seconds=20))

    def forbid_sync(*args, **kwargs):
        pytest.fail("native owner loop used a synchronous model pull")

    monkeypatch.setattr(NativeModelHost, "next", forbid_sync)

    async def run():
        updates = []

        async def consume():
            async for update in (runtime.generate_presentation if presentation else runtime.generate)(_request()):
                updates.append(update)

        task = asyncio.create_task(consume())
        async with asyncio.timeout(4):
            while not entered.is_set():
                if task.done():
                    task.result()
                    pytest.fail(f"native request did not reach local provider: {updates!r}")
                await asyncio.sleep(.01)
            if mode == "cancel":
                task.cancel()
                await asyncio.sleep(0)
                task.cancel()
                with pytest.raises(asyncio.CancelledError):
                    await task
            else:
                await task
                assert updates[-1].response.finish_reason == LLMFinishReason.ERROR
                assert "wall-clock" in updates[-1].response.text
        assert not runtime._detached_stream_tasks
        assert host.shutdown(), "native stream or generation escaped cancellation settlement"
        assert len(requests) == 1

    try:
        asyncio.run(run())
    finally:
        release.set()
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_abandoned_native_poll_joins_before_image_retirement(native_module, capfd):
    import gc
    from pal.llm.native_model_service import NativeEndpointConfig, NativeModelHost

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    entered = threading.Event()
    release = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            entered.set()
            release.wait(5)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        host = NativeModelHost(native_module)
        config = NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                      "openai_completion", "abandon", direct=True)
        opened = host.generate("endpoint", request(), "abandon", stream=False, timeout_ms=10000,
                               config=config, poll=True)
        assert opened.poll_fd is not None
        host.begin_poll(opened.stream_id)
        assert entered.wait(2)
        assert not host.shutdown()
        # Lost consumer can only destroy its poll credit after the FF
        # producer and exact lower callback have joined.
        del host
        gc.collect()
        with pytest.raises(OSError):
            os.fstat(opened.poll_fd)
        diagnostic = capfd.readouterr().err
        assert "abandoned poll receipt after producer join" in diagnostic
        assert "quarantined" not in diagnostic and "missing abandoned" not in diagnostic
    finally:
        release.set()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_native_poll_http_refusal_retries_without_false_submission(native_module, tmp_path, monkeypatch):
    import asyncio
    from types import SimpleNamespace
    from pal.llm import EndpointResolver, LLMRuntime
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_llm_runtime_ir import _Settings, _endpoint, _request

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    requests = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            if len(requests) == 1:
                status, payload = 503, {"error": {"message": "temporarily unavailable", "type": "server_error"}}
            else:
                status, payload = 200, {"id": "ok", "model": "test-model", "choices": [{
                    "index": 0, "message": {"role": "assistant", "content": "recovered"}, "finish_reason": "stop"}]}
            body = json.dumps(payload).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    endpoint = _endpoint()
    endpoint.context_window = 200000
    endpoint.base_url = f"http://127.0.0.1:{server.server_port}/v1"
    endpoint.default_thinking_level = "off"
    endpoint.supports_streaming = False
    invoker = ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=lambda _: "local-test"), native_model_host=host)
    runtime = LLMRuntime(endpoint_resolver=EndpointResolver(endpoints=(endpoint,)),
                         settings_repository=_Settings(), endpoint_invoker=invoker,
                         config=SimpleNamespace(runtime_root=tmp_path, llm_endpoint_retry_attempts=2,
                                                llm_stream_wall_timeout_seconds=10))

    def forbid_sync(*args, **kwargs):
        pytest.fail("native owner loop used a synchronous model pull")

    monkeypatch.setattr(NativeModelHost, "next", forbid_sync)

    async def run():
        submissions = []
        updates = [update async for update in runtime.generate(_request(), on_submitted=submissions.append)]
        assert updates[-1].response.text == "recovered"
        assert len(requests) == 2
        assert len(submissions) == 1
        assert not runtime._detached_stream_tasks
        assert host.shutdown()

    try:
        asyncio.run(run())
    finally:
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.fixture
def shape_exchange(shape):
    from pal.llm.ir import WireShape
    from tests.isolated_demo.developer.test_native_lr_projection import response

    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(self.rfile.read(int(self.headers["Content-Length"])))
            payload = json.dumps(response(WireShape(shape))).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield server, seen
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("shape", ["openai_completion", "openai_response", "anthropic_messages", "gemini_interactions"])
def test_live_model_host_owns_exact_frozen_left_tokens(native_module, shape, shape_exchange):
    from dataclasses import replace
    from pal.llm.ir import PromptRegionIR, TextPartIR, WireShape
    from pal.llm.native_model_service import (
        FailureKind, LeftCode, NativeComplete, NativeEndpointConfig, NativeLeftError,
        NativeModelError, NativeModelHost,
    )
    from tests.isolated_demo.developer.test_native_lr_projection import expected

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    shape = WireShape(shape)
    server, seen = shape_exchange
    host = NativeModelHost(native_module)
    try:
        config = NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                      shape.value, "left", direct=True)
        host.mount(config)
        base = request()
        messages = tuple(replace(message, prompt_region=PromptRegionIR.STABLE_SYSTEM if i < 2
                                 else PromptRegionIR.SETTLED_HISTORY if i < 4 else PromptRegionIR.ACTIVE_INPUT)
                         for i, message in enumerate(base.messages))
        whole = replace(base, messages=messages, logical_scope_id="pal:resident")
        token = host.prepare_left("endpoint", whole.logical_scope_id, messages[:2])
        assert token.count == 2

        def open_stream(left, right, complete):
            request_id = f"r{len(seen)}-{left.token}"
            return host.generate("endpoint", replace(whole, messages=right), request_id, stream=False,
                                 timeout_ms=3000, left=left, expected_wire=expected(shape, complete)).stream_id

        def finish(number):
            for _ in range(100):
                item = host.next(number)
                if isinstance(item, NativeComplete):
                    assert item.response.text == "ok"
                    host.close_stream(number)
                    return
            raise AssertionError("native left stream did not complete")

        first = open_stream(token, messages[2:], whole)
        promoted = host.prepare_left("endpoint", whole.logical_scope_id, messages[2:4], base=token, append=True)
        assert promoted.count == 4 and promoted.token != token.token
        with pytest.raises(NativeLeftError) as stale:
            host.prepare_left("endpoint", whole.logical_scope_id, messages[2:4], base=token, append=True)
        assert stale.value.code is LeftCode.STALE
        with pytest.raises(NativeLeftError) as duplicate:
            host.prepare_left("endpoint", whole.logical_scope_id, messages[2:3], base=promoted, append=True)
        assert duplicate.value.code is LeftCode.SCHEMA
        with pytest.raises(NativeModelError) as stale_stream:
            open_stream(token, messages[2:], whole)
        assert stale_stream.value.failure.kind is FailureKind.UNAVAILABLE
        with pytest.raises(NativeModelError) as duplicate_right:
            open_stream(promoted, messages[3:], whole)
        assert duplicate_right.value.failure.kind is FailureKind.INVALID_REQUEST
        second = open_stream(promoted, messages[4:], whole)
        # Replacement occurs before either staged request transmits. Existing
        # requests own their old chunk manifests and cannot follow the new L.
        changed = (replace(messages[0], parts=(TextPartIR("replacement rules"),)), *messages[1:4])
        replacement = host.prepare_left("endpoint", whole.logical_scope_id, changed, base=promoted)
        third = open_stream(replacement, messages[4:], replace(whole, messages=(*changed, messages[4])))
        host.forget_left(replacement)
        assert not seen
        for number in (first, second, third):
            finish(number)
        assert seen[0] == seen[1]
        assert json.loads(seen[0]) == expected(shape, whole)
        assert json.loads(seen[2]) == expected(shape, replace(whole, messages=(*changed, messages[4])))
        assert host.shutdown()
    finally:
        host.close()


@pytest.mark.parametrize("shape", ["openai_completion", "openai_response", "anthropic_messages", "gemini_interactions"])
def test_detached_compact_ranges_match_python_wire(native_module, native_root, shape, shape_exchange, monkeypatch):
    from dataclasses import replace
    from pal.llm.native_model_service import NativeBudgetLimits, NativeInputLayout, NativeModelError
    from pal.llm.ir import WireShape
    from pal.llm.native_model_service import NativeActivity, NativeComplete, NativeEndpointConfig, NativeModelHost
    from tests.isolated_demo.developer.test_native_lr_projection import expected

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False) or not getattr(native_module, "HISTORY_FROZEN_COMPACT_INPUT_ENABLED", False):
        pytest.skip("native frozen compact input and model service required")
    shape = WireShape(shape)
    server, seen = shape_exchange
    host = NativeModelHost(native_module)
    try:
        # The detached compact input owns the preamble and two distinct history
        # batches. Exercise a suffix after owner reset through every shape.
        from pal.memory.turn_ir import L1TurnIR, L1TurnState
        config = NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                       shape.value, "cut", direct=True)
        host.mount(config)
        whole = request()
        messages = whole.messages
        history = native_root()
        logical = (
            replace(messages[2], metadata={"conversation_timestamp": "before cut", "interjection_sources": ["source"]}),
            replace(messages[3], metadata={"result_snapshots": ["local receipt"], "committed_items": []}),
        )
        for message in logical:
            history.store.append(L1TurnIR(message.message_id, (message,), L1TurnState.SETTLED))
        history.promote()
        captured = history.begin_compact("cut", reason="test").native_source
        pinned = captured.project_compact_input(messages[:2], True)
        detached = replace(whole, messages=pinned).with_message_suffix(messages[4:])
        history.reset()
        options = {}
        if host.retains_generate_input:
            limits = NativeBudgetLimits(32768, 0, 128, 0, 0, 0, False, False, False)
            measured = host.measure_budget("endpoint", "", "", detached, limits=limits, retain_generate=True)
            assert measured.generation_input.source() is detached and measured.usage_prefix is None
            options.update(config=config, generation_input=measured.generation_input,
                           layout=NativeInputLayout(active=detached.messages.batch.handle))
            monkeypatch.setattr(host, "_request", lambda *_: pytest.fail("Generate re-encoded measured R"))
            for endpoint, changed in (("endpoint", replace(detached)), ("other", detached)):
                with pytest.raises(NativeModelError, match="invalid_request; extent=not_submitted") as invalid:
                    host.generate(endpoint, changed, "mismatch", stream=False, timeout_ms=3000, **options)
                assert invalid.value.failure.diagnostic == "retained generation request binding changed"
            assert not seen
        streams = set()
        for _ in range(2):
            staged = host.generate("endpoint", detached, f"compact-{len(seen)}", stream=False, timeout_ms=3000, **options)
            assert staged.stream_id not in streams
            streams.add(staged.stream_id)
            try:
                item = host.next(staged.stream_id)
                while isinstance(item, NativeActivity):
                    item = host.next(staged.stream_id)
                assert isinstance(item, NativeComplete) and item.response.text == "ok"
            finally:
                host.close_stream(staged.stream_id)
            assert json.loads(seen[-1]) == expected(shape, whole)
        assert not detached.messages.materialized
        assert tuple(pinned)[2:4] == logical
    finally:
        host.close()


def test_compat_projection_bridge_reuses_only_exact_left_and_sends_delta(native_module, monkeypatch):
    import gc
    import weakref
    from dataclasses import replace
    from pal.llm.ir import LLMMessageIR, MessageRole, PromptRegionIR, TextPartIR
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.native_model_service import NativeModelHost

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    host = NativeModelHost(native_module)
    bridge = NativeProjectionBridge(host)
    publications = []
    original = host.prepare_left

    def observed(endpoint, scope, segment, **kwargs):
        publications.append((tuple(m.message_id for m in segment), kwargs.get("append", False)))
        return original(endpoint, scope, segment, **kwargs)

    monkeypatch.setattr(host, "prepare_left", observed)
    try:
        stable = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("stable"),), message_id="stable",
                             prompt_region=PromptRegionIR.STABLE_SYSTEM)
        source = weakref.ref(stable)
        right = LLMMessageIR(MessageRole.USER, (TextPartIR("R"),), message_id="r",
                            prompt_region=PromptRegionIR.ACTIVE_INPUT)
        base = replace(request(), messages=(stable, right), logical_scope_id="scope")
        projected, token = bridge.prepare("endpoint", base)
        assert projected.messages == (right,) and token.count == 1
        _, reused = bridge.prepare("endpoint", replace(base, messages=(stable, replace(right, parts=(TextPartIR("new R"),)))))
        assert reused == token and publications == [(("stable",), False)]
        same = replace(stable)
        _, recreated = bridge.prepare("endpoint", replace(base, messages=(same, right)))
        assert recreated == token
        settled = LLMMessageIR(MessageRole.USER, (TextPartIR("settled"),), message_id="settled",
                               prompt_region=PromptRegionIR.SETTLED_HISTORY)
        _, promoted = bridge.prepare("endpoint", replace(base, messages=(same, settled, right)))
        assert promoted.count == 2 and publications[-1] == (("settled",), True)
        changed = replace(same, parts=(TextPartIR("changed"),))
        _, replacement = bridge.prepare("endpoint", replace(base, messages=(changed, settled, right)))
        assert replacement.token != promoted.token and publications[-1] == (("stable", "settled"), False)
        _, no_left = bridge.prepare("endpoint", replace(base, messages=(right,)))
        assert no_left is None
        del base, stable
        gc.collect()
        assert source() is None
        assert host.shutdown()
    finally:
        host.close()


@pytest.mark.parametrize("shape", ["openai_completion", "openai_response", "anthropic_messages", "gemini_interactions"])
def test_native_converter_accepts_only_bound_replay_aliases(native_module, shape):
    from dataclasses import replace
    from pal.llm.ir import PromptRegionIR, TextPartIR, WireShape
    from pal.llm.native_model_service import (
        FailureKind, NativeComplete, NativeEndpointConfig, NativeModelError, NativeModelHost,
        NativeModelMountError,
    )
    from pal.llm.replay_compatibility import REPLAY_BINDINGS_KEY
    from pal.llm.shapes import codec_for_shape
    from pal.llm.shapes.base import ShapeContext
    from tests.isolated_demo.developer.test_native_lr_projection import response

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    shape = WireShape(shape)
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            data = json.dumps(response(shape)).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        binding = [shape.value, "old-id", "offline"]
        config = NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                      shape.value, "alias", options={"replay_bindings": [binding],
                                      "replay_aliases": ["old-id"]}, direct=True)
        with pytest.raises(NativeModelMountError):
            host.mount(replace(config, options={"replay_bindings": [["unrelated", "old-id", "offline"]]}))
        host.mount(config)
        original = request()
        base = replace(original, messages=tuple(
            replace(message, prompt_region=(PromptRegionIR.STABLE_SYSTEM if i < 2 else
                PromptRegionIR.SETTLED_HISTORY if i < len(original.messages)-1 else PromptRegionIR.ACTIVE_INPUT))
            for i, message in enumerate(original.messages)))

        def finish(number):
            for _ in range(100):
                item = host.next(number)
                if isinstance(item, NativeComplete):
                    host.close_stream(number)
                    return item.response.message
            raise AssertionError("native alias stream did not complete")

        accepted = finish(host.generate("endpoint", base, "initial", stream=False,
                                        timeout_ms=3000).stream_id)
        assert accepted.replay is not None
        replay = replace(accepted.replay, endpoint_id="old-id", source_payload={"raw_only": ["ignored"]})
        accepted = replace(accepted, replay=replay, prompt_region=PromptRegionIR.SETTLED_HISTORY)
        if shape is WireShape.OPENAI_COMPLETION:
            # A merged accepted replay is an ordered set of assistant messages,
            # not a synthetic flattening of the historical wire layout.
            replay = replace(replay, payload={"messages": [
                {"role": "assistant", "content": "part one"},
                {"role": "assistant", "content": " and two"},
            ]})
            accepted = replace(accepted, replay=replay, parts=(TextPartIR("part one and two"),))
        whole = replace(base, messages=(*base.messages[:-1], accepted, base.messages[-1]), logical_scope_id="alias")
        context = ShapeContext(shape, "endpoint", "offline", capabilities={REPLAY_BINDINGS_KEY: [binding]})
        expected = codec_for_shape(shape).encode(whole, context).payload
        finish(host.generate("endpoint", whole, "contiguous", stream=False, timeout_ms=3000,
                             expected_wire=expected).stream_id)
        token = host.prepare_left("endpoint", whole.logical_scope_id, whole.messages[:-1])
        finish(host.generate("endpoint", replace(whole, messages=whole.messages[-1:]), "split", stream=False,
                             timeout_ms=3000, expected_wire=expected, left=token).stream_id)
        assert seen[1] == seen[2] == expected
        assert "raw_only" not in json.dumps(seen)
        forged = replace(accepted, replay=replace(replay, endpoint_id="unknown"))
        with pytest.raises(NativeModelError) as mismatch:
            host.generate("endpoint", replace(whole, messages=(*base.messages[:-1], forged)), "forged",
                          stream=False, timeout_ms=3000)
        assert mismatch.value.failure.kind is FailureKind.UNSUPPORTED
        malformed = replace(accepted, parts=(TextPartIR("not the replay semantics"),))
        with pytest.raises(NativeModelError) as mismatch:
            host.generate("endpoint", replace(whole, messages=(*base.messages[:-1], malformed)), "malformed",
                          stream=False, timeout_ms=3000)
        assert mismatch.value.failure.kind is FailureKind.UNSUPPORTED
        # Config replacement revokes old alias admission; an old frozen
        # semantic token cannot grant the removed route authority.
        host.mount(replace(config, options={}))
        with pytest.raises(NativeModelError):
            host.generate("endpoint", replace(whole, messages=whole.messages[-1:]), "revoked",
                          stream=False, timeout_ms=3000, left=token)
        assert len(seen) == 3
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("stalled", [False, True])
def test_native_model_stream_uses_inactivity_not_total_timeout(native_module, stalled):
    from pal.llm.ir import WireShape
    from pal.llm.native_model_service import NativeModelHost, NativeEndpointConfig, NativeFailure, NativeComplete
    from tests.isolated_demo.developer.test_native_model_service import stream_frames

    if native_module.__dict__.get("HTTP_IDLE_TIMEOUT_ENABLED") != 1:
        pytest.skip("native network inactivity contract required")
    release = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            frames = [b": keepalive\n\n"] * 10 + stream_frames(False)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(sum(map(len, frames))))
            self.end_headers()
            try:
                for frame in frames:
                    self.wfile.write(frame)
                    self.wfile.flush()
                    if frame.startswith(b":"):
                        release.wait(2 if stalled else .12)
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        config = NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                      WireShape.OPENAI_COMPLETION.value, "offline", ())
        receipt = host.generate("endpoint", request(), "idle", stream=True, timeout_ms=500, config=config)
        try:
            for _ in range(100):
                terminal = host.next(receipt.stream_id)
                if isinstance(terminal, (NativeFailure, NativeComplete)):
                    break
            else:
                pytest.fail("native stream did not produce a joined terminal")
            if stalled:
                assert isinstance(terminal, NativeFailure)
                assert terminal.extent.name == "SUBMITTED"
            else:
                assert isinstance(terminal, NativeComplete)
                assert terminal.response.message.text == "native 继续"
        finally:
            host.close_stream(receipt.stream_id)
    finally:
        host.close()
        release.set()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("cancelled", [False, True])
def test_filtered_presentation_retains_one_ticket_over_network_activity(native_module, cancelled):
    import select
    import time
    from pal.llm.native_model_service import (
        NativeModelHost, NativeEndpointConfig, NativeActivity, NativeComplete,
        NativeCancelled, NativePollError, PollCode,
    )
    from tests.isolated_demo.developer.test_native_model_service import stream_frames

    if native_module.__dict__.get("MODEL_FILTERED_PRESENTATION_POLL_ENABLED") != 1:
        pytest.skip("filtered presentation poll required")
    release = threading.Event()
    first_heartbeat = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            frames = [b": heartbeat\n\n"] * 10 + stream_frames(False)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(sum(map(len, frames))))
            self.end_headers()
            try:
                for frame in frames:
                    self.wfile.write(frame)
                    self.wfile.flush()
                    if frame.startswith(b":"):
                        first_heartbeat.set()
                        if release.wait(.12):
                            return
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        config = NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                      "openai_completion", "offline", ())
        receipt = host.generate("endpoint", request(), "filtered", stream=True, timeout_ms=500, config=config, poll=True)
        assert receipt.poll_fd is not None
        number = receipt.stream_id

        def take(ticket):
            until = time.monotonic() + 5
            while time.monotonic() < until:
                assert select.select([receipt.poll_fd], [], [], 3)[0]
                value, error = host.take_presentation_poll(number, ticket, "filtered")
                assert error is None
                if value is not None:
                    return value
            pytest.fail("filtered poll did not join")

        try:
            ticket = host.begin_poll(number, presentation=True)
            head = take(ticket)
            assert isinstance(head, NativeActivity) and head.http_status == 200
            assert host.take_presentation_poll(number, ticket, "filtered")[1].code is PollCode.STALE
            ticket = host.begin_poll(number, presentation=True)
            assert first_heartbeat.wait(1)
            # The first comment has reached the network, but there is no
            # semantic result; the same ticket remains outstanding.
            assert not select.select([receipt.poll_fd], [], [], .22)[0]
            with pytest.raises(NativePollError) as busy:
                host.begin_poll(number, presentation=True)
            assert busy.value.code is PollCode.BUSY
            if cancelled:
                host.cancel(number)
                assert isinstance(take(ticket), NativeCancelled)
            else:
                received_provider_identity = False
                for _ in range(20):
                    value = take(ticket)
                    if isinstance(value, NativeActivity):
                        # Network-only activity must still be suppressed.
                        # The new shape-owned typed provider evidence is a
                        # semantic receipt, not a spurious network wakeup.
                        assert value.http_status is None and value.evidence is not None
                        received_provider_identity |= value.evidence.provider_generation_id == "streamed"
                    if isinstance(value, NativeComplete):
                        assert value.response.message.text == "native 继续"
                        break
                    ticket = host.begin_poll(number, presentation=True)
                else:
                    pytest.fail("filtered semantic stream did not complete")
                if getattr(native_module, "MODEL_COMPLETION_PROVIDER_EVIDENCE_ENABLED", False):
                    assert received_provider_identity
            assert host.take_presentation_poll(number, ticket, "filtered")[1].code is PollCode.STALE
        finally:
            host.close_poll(number)
            host.close_stream(number)
    finally:
        host.close()
        release.set()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("mode", ["success", "cancel", "accepted-failure"])
def test_standalone_logical_retry_pins_original_model_and_joins_carriers(mode):
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model host build not supplied")
    root = Path(root).resolve()
    driver = root / "native_model_host_driver"
    if not driver.is_file():
        pytest.skip("native model host driver not built")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            data = self.rfile.read(int(self.headers["Content-Length"]))
            seen.append((self.path, data))
            if mode == "accepted-failure":
                status, body = 200, b"{invalid"
            elif len(seen) == 1:
                status, body = 429, b'{"error":{"code":"synthetic_rejection"}}'
            else:
                status = 200
                body = json.dumps({"id":"reply","model":"offline","choices":[{"index":0,
                    "message":{"role":"assistant","content":"success"},"finish_reason":"stop"}],
                    "usage":{"prompt_tokens":10,"completion_tokens":3}}).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        command = [str(driver), "--retry", str(root / "pal_model_openai_completion.so"),
                   f"http://127.0.0.1:{server.server_port}", mode]
        if log := os.environ.get("PAL_NATIVE_LOGICAL_RETRY_VALGRIND"):
            command = ["valgrind", "--leak-check=full", "--show-leak-kinds=all",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--error-exitcode=99",
                       f"--log-file={log}.{mode}", *command]
        run = subprocess.run(command, input=json.dumps(request_to_payload(request()), ensure_ascii=False),
                             text=True, capture_output=True, timeout=60)
        assert run.returncode == 0, (run.stdout, run.stderr)
        assert len(seen) == (2 if mode == "success" else 1)
        assert all(path.startswith("/original/v1") for path, _ in seen)
        if mode == "success":
            assert seen[0] == seen[1]
    finally:
        server.shutdown()
        server.server_close()
        worker.join(2)


@pytest.mark.parametrize("mode,paths", [
    ("success", ["input_tokens", "compact", "input_tokens"]),
    ("changed", ["input_tokens", "compact", "input_tokens"]),
    ("source", ["input_tokens"]),
    ("submit", ["input_tokens", "compact"]),
    ("output", ["input_tokens", "compact"]),
    ("successor", ["input_tokens", "compact", "input_tokens"]),
])
def test_standalone_bound_opaque_compact_program(mode, paths, tmp_path):
    import sqlite3
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model host build not supplied")
    root = Path(root).resolve()
    driver = root / "native_model_host_driver"
    if not driver.exists():
        pytest.skip("native model host driver not built")
    db = tmp_path / "settings.sqlite"
    with sqlite3.connect(db) as connection:
        connection.executescript("""
            CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);
            INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','endpoint','initial');
            INSERT INTO pal_runtime_settings VALUES('think_level:endpoint','low','initial');
        """)
    seen = []
    output = [
        {"type": "message", "role": "user", "content": [{"type": "input_text", "text": "ordinary fixture question"}]},
        {"type": "compaction", "id": "cmp_fixture", "encrypted_content": "SYNTHETIC_OPAQUE_" * 10},
    ]

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            compact = self.path.endswith("/compact")
            status = 429 if compact and mode == "submit" else 200
            if status == 429:
                payload = {"error": {"code": "fixture_limit", "message": "fixture refusal"}}
            elif compact:
                candidate = output + ([{"type": "function_call", "name": "fixture_noop", "call_id": "inert", "arguments": "{}"}] if mode == "output" else [])
                payload = {"output": candidate, "usage": {"input_tokens": 80, "output_tokens": 41}}
            else:
                refuse = mode == "source" or (mode == "successor" and any(p.endswith("/compact") for p, _ in seen))
                payload = {"object": "response.input_tokens", "input_tokens": 100_000 if refuse else 41}
            data = json.dumps(payload).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *_):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        command = [str(driver), "--bound-opaque", str(root / "pal_model_openai_response.so"),
                   f"http://127.0.0.1:{server.server_port}/v1", mode, str(db)]
        memcheck = os.environ.get("PAL_NATIVE_OPAQUE_MEMCHECK") == "1"
        if memcheck:
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
        result = subprocess.run(command, capture_output=True, text=True, timeout=60, stdin=subprocess.DEVNULL,
                                env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python"})
        assert result.returncode == 0, (result.stdout, result.stderr, seen)
        if memcheck:
            print(result.stderr)
        assert [p for p, _ in seen] == ["/v1/responses/" + path for path in paths]
        if mode == "output":
            assert '"event":"compact_proposal_refused","reason":"window"' in result.stderr
            assert "SYNTHETIC_OPAQUE_" not in result.stderr
        assert all(body["model"] == "offline" and not body.get("tools") for _, body in seen)
        assert "ordinary fixture question" in json.dumps(seen[0][1]) and "ordinary fixture answer" in json.dumps(seen[0][1])
        if mode in ("success", "changed"):
            receipt = json.loads(result.stdout)
            assert receipt["output"] == output
            assert receipt["marker"]["input_token_upper_bound"] == 41
            assert "fixed native preamble" in json.dumps(receipt["prefix"])
            assert "SYNTHETIC_OPAQUE_" in json.dumps(seen[2][1])
            assert "ordinary fixture answer" not in json.dumps(seen[2][1])
            assert "fixed native preamble" not in json.dumps(seen[2][1])
            assert ("new native preamble" in json.dumps(seen[2][1])) == (mode == "changed")
        else:
            assert json.loads(result.stdout)["failed"]
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_standalone_native_compact_unicode_decimal_table():
    import unicodedata
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model host build not supplied")
    driver = Path(root) / "native_model_host_driver"
    if not driver.exists():
        pytest.skip("native model host driver not built")
    # The native data is explicitly pinned to Unicode 15.1. For other
    # interpreter versions compare the stable assigned set only.
    result = subprocess.run([str(driver), "--compact-decimals"], capture_output=True, text=True,
                            timeout=10, check=True, env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python"})
    native = {cp for lo, hi in json.loads(result.stdout) for cp in range(lo, hi + 1)}
    expected = {cp for cp in range(0x110000) if chr(cp).isdecimal()}
    if unicodedata.unidata_version == "15.1.0":
        assert native == expected
    else:
        assert {cp for cp in native if unicodedata.category(chr(cp)) != "Cn"} <= expected
        assert {cp for cp in range(128) if chr(cp).isdecimal()} <= native
    assert len(native) == 680


def test_native_ordinary_join_owns_cache_reminder_observation(tmp_path):
    """The actual bound Human generation uses the native observation book."""
    import sqlite3

    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model host build not supplied")
    root = Path(root).resolve()
    driver = root / "native_model_host_driver"
    if not driver.is_file():
        pytest.skip("native model host driver not built")
    db = tmp_path / "settings.sqlite"
    with sqlite3.connect(db) as connection:
        connection.execute("CREATE TABLE pal_runtime_settings (setting_key TEXT PRIMARY KEY, setting_value TEXT NOT NULL, updated_at TEXT NOT NULL)")
        connection.execute("INSERT INTO pal_runtime_settings VALUES ('active_llm_endpoint_id','endpoint','fixture-time')")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            assert self.path.endswith("/chat/completions") and not body.get("tools")
            if len(seen) == 4:
                status, response = 500, {"error": {"message": "private fixture failure"}}
            else:
                status, response = 200, {"id": f"fixture-{len(seen)}", "model": "offline", "choices": [{
                    "index": 0, "message": {"role": "assistant", "content": "fixture answer"}, "finish_reason": "stop"}]}
                if len(seen) != 3:
                    response["usage"] = {"prompt_tokens": 50000, "completion_tokens": 3}
            data = json.dumps(response).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        images = tmp_path / "images"
        images.mkdir()
        for name in ("openai_completion", "default_assembly", "common_strategies"):
            artifact = root / f"pal_model_{name}.so"
            assert artifact.is_file()
            (images / artifact.name).symlink_to(artifact)
        command = [str(driver), "--human-reminder-generation", str(images / "pal_model_openai_completion.so"),
                   f"http://127.0.0.1:{server.server_port}/v1", str(db)]
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--errors-for-leak-kinds=definite,indirect,possible",
                       "--show-leak-kinds=all", *command]
        result = subprocess.run(command, capture_output=True, text=True, timeout=60,
                                env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python"})
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            print(result.stderr)
        assert result.returncode == 0 and "native joined cache reminder passed" in result.stdout, (result.stdout, result.stderr)
        assert len(seen) == 4
        assert [body["messages"][-1]["content"] for body in seen] == [
            [{"type": "text", "text": value}] for value in ("ordinary", "side", "unreported", "failed")]
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("shape,paid", [("openai_response", True), ("anthropic_messages", True), ("anthropic_messages", False)])
def test_native_ordinary_paid_cache_capture_uses_only_joined_usage(tmp_path, shape, paid):
    """Retain a real carrier and fence only the explicitly retired turn."""
    import sqlite3

    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model host build not supplied")
    root = Path(root).resolve()
    driver = root / "native_model_host_driver"
    db = tmp_path / "settings.sqlite"
    with sqlite3.connect(db) as connection:
        connection.execute("CREATE TABLE pal_runtime_settings (setting_key TEXT PRIMARY KEY, setting_value TEXT NOT NULL, updated_at TEXT NOT NULL)")
        connection.execute("INSERT INTO pal_runtime_settings VALUES ('active_llm_endpoint_id','endpoint','fixture-time')")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            assert self.path.endswith("/messages" if shape == "anthropic_messages" else "/responses") and not body.get("tools")
            n = len(seen)
            if n == 6:
                status, response = 500, {"error": {"message": "private fixture failure"}}
            elif shape == "anthropic_messages":
                status, response = 200, {"id": f"msg_{n}", "type": "message", "model": "offline", "role": "assistant",
                                         "content": [{"type": "text", "text": "fixture answer"}], "stop_reason": "end_turn",
                                         "stop_sequence": None}
                if n != 4:
                    response["usage"] = {"input_tokens": 1000, "output_tokens": 3, "cache_read_input_tokens": 40000,
                                         "cache_creation_input_tokens": 9000}
            else:
                status, response = 200, {"id": f"resp_{n}", "object": "response", "model": "offline", "status": "completed",
                             "output": [{"type": "message", "id": f"msg_{n}", "role": "assistant", "status": "completed",
                                         "content": [{"type": "output_text", "text": "fixture answer", "annotations": []}]}]}
                if n != 4:
                    response["usage"] = {"input_tokens": 50000, "output_tokens": 3,
                                         "input_tokens_details": {"cached_tokens": 40000, "cache_write_tokens": 9000}}
            data = json.dumps(response).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        images = tmp_path / "images"
        images.mkdir()
        for name in (shape, "fixture_cache_assembly", "common_strategies"):
            artifact = root / f"pal_model_{name}.so"
            assert artifact.is_file()
            (images / artifact.name).symlink_to(artifact)
        mode = "--human-paid-generation" if shape == "openai_response" else "--human-paid-anthropic" if paid else "--human-unpriced-anthropic"
        command = [str(driver), mode, str(images / f"pal_model_{shape}.so"),
                   f"http://127.0.0.1:{server.server_port}/v1", str(db)]
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--show-leak-kinds=all", *command]
        result = subprocess.run(command, capture_output=True, text=True, timeout=60)
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            print(result.stderr)
        assert result.returncode == 0 and "native joined paid cache passed" in result.stdout, (result.stdout, result.stderr)
        assert len(seen) == 9  # six original requests and three scoped rounds, no post-retirement wire sends
        assert "PING" not in json.dumps(seen)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("shape,outcome", [
    ("openai_response", "success"), ("anthropic_messages", "success"), ("openai_response", "hot_preflight"),
    ("openai_response", "hot_submit"), ("openai_response", "hot_mismatch"),
    ("openai_response", "hot_expire"), ("openai_response", "hot_disable"),
    ("openai_response", "hot_cancel"), ("openai_response", "hot_close"), ("openai_response", "hot_drain"),
    ("anthropic_messages", "hot_submit"), ("anthropic_messages", "hot_mismatch"),
    ("openai_response", "missing_usage"), ("anthropic_messages", "provider_failure"),
    ("openai_response", "cancel"), ("anthropic_messages", "drain"),
])
def test_native_paid_heartbeat_transaction(tmp_path, shape, outcome):
    """A due, exact paid account admits at most one fixed loopback request."""
    import sqlite3
    import time

    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model host build not supplied")
    root = Path(root).resolve()
    driver = root / "native_model_host_driver"
    db = tmp_path / "settings.sqlite"
    with sqlite3.connect(db) as connection:
        connection.execute("CREATE TABLE pal_runtime_settings (setting_key TEXT PRIMARY KEY, setting_value TEXT NOT NULL, updated_at TEXT NOT NULL)")
        connection.execute("INSERT INTO pal_runtime_settings VALUES ('active_llm_endpoint_id','endpoint','fixture-time')")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(body)
            heartbeat = len(seen) == 2
            compact = len(seen) == 3
            assert not body.get("tools")
            if compact:
                assert outcome == "hot_submit" and "Produce a bounded continuity checkpoint" in json.dumps(body)
            if heartbeat and outcome in {"cancel", "drain"}:
                time.sleep(.3)
            if shape == "anthropic_messages":
                assert self.path.endswith("/messages")
                assert body["max_tokens"] == (0 if heartbeat else 64)
                response = {"id": f"msg_{len(seen)}", "type": "message", "model": "offline", "role": "assistant",
                            "content": [] if heartbeat else [{"type": "text", "text": "fixture answer"}],
                            "stop_reason": "end_turn", "stop_sequence": None,
                            "usage": {"input_tokens": 1000, "output_tokens": 0 if heartbeat else 3,
                                      "cache_read_input_tokens": 49000 if heartbeat else 40000,
                                      "cache_creation_input_tokens": 0 if heartbeat else 9000}}
            else:
                assert self.path.endswith("/responses")
                assert body["max_output_tokens"] == (16 if heartbeat else 64)
                response = {"id": f"resp_{len(seen)}", "object": "response", "model": "offline", "status": "completed",
                            "output": [{"type": "message", "id": f"msg_{len(seen)}", "role": "assistant", "status": "completed",
                                        "content": [{"type": "output_text", "text": "PING" if heartbeat else "fixture answer", "annotations": []}]}],
                            "usage": {"input_tokens": 50000, "output_tokens": 1 if heartbeat else 3,
                                      "input_tokens_details": {"cached_tokens": 49000 if heartbeat else 40000,
                                                               "cache_write_tokens": 0 if heartbeat else 9000}}}
            status = 200
            if heartbeat and outcome == "missing_usage":
                response.pop("usage")
            if heartbeat and outcome == "provider_failure":
                status, response = 503, {"type": "error", "error": {"type": "overloaded_error", "message": "private fixture"}}
            data = json.dumps(response).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            try:
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        images = tmp_path / "images"
        images.mkdir()
        for name in (shape, "fixture_cache_assembly", "common_strategies"):
            artifact = root / f"pal_model_{name}.so"
            assert artifact.is_file()
            (images / artifact.name).symlink_to(artifact)
        mode = "--human-paid-heartbeat-anthropic" if shape == "anthropic_messages" else "--human-paid-heartbeat"
        command = [str(driver), mode, str(images / f"pal_model_{shape}.so"),
                   f"http://127.0.0.1:{server.server_port}/v1", str(db), outcome]
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--show-leak-kinds=all", *command]
        result = subprocess.run(command, capture_output=True, text=True, timeout=40)
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            print(result.stderr)
        assert result.returncode == 0 and "native paid heartbeat transaction passed" in result.stdout, (result.stdout, result.stderr)
        assert len(seen) in ({1, 2} if outcome in {"cancel", "drain"} else {3} if outcome == "hot_submit" else {2})
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)
