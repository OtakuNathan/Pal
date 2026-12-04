from dataclasses import replace
import json
import os

import pytest
from tests.test_native_live_bridge import native_module  # noqa: F401

from pal.llm.decode_diagnostics import DecodeFailureCapture
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext, ShapeDecodeError, _JSONFrame
from pal.llm.ir import WireShape


def test_capture_reproduces_decoder_failure_and_retains_exception_cause(tmp_path, monkeypatch):
    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))
    frame = _JSONFrame(0, {
        "type": "response.output_item.done", "output_index": 0,
        "item": {"type": "function_call", "call_id": "c", "name": "read", "arguments": '{"x":'},
    })
    capture = DecodeFailureCapture()
    capture.observe(frame)
    assert not list(tmp_path.iterdir())
    context = ShapeContext(WireShape.OPENAI_RESPONSE, "ep", "model")
    codec = codec_for_shape(context.wire_shape)
    with pytest.raises(ShapeDecodeError) as error:
        list(codec.decode([frame], context))
    path = capture.save(error.value, attempt_id="attempt")
    data = json.loads(path.read_text())
    assert "JSONDecodeError" in data["traceback"]
    assert data["complete_capture"]
    with pytest.raises(ShapeDecodeError, match="invalid JSON"):
        list(codec.decode([_JSONFrame(**entry) for entry in data["frames"]], context))
    assert path.parent.stat().st_mode & 0o777 == 0o700


def test_capture_bounds_tail_and_marks_incomplete(tmp_path, monkeypatch):
    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))
    capture = DecodeFailureCapture(max_bytes=4096)
    for sequence in range(100):
        capture.observe(_JSONFrame(sequence, {"delta": "x" * 100}))
    capture.observe(_JSONFrame(100, {"delta": "y" * 20000}))
    assert capture.retained_bytes <= 4096
    data = json.loads(capture.save(ShapeDecodeError("test")).read_text())
    assert data["total_frames"] == 101
    assert data["dropped_frames"] > 0
    assert data["truncated_frames"] == 1
    assert not data["complete_capture"]
    assert data["frames"][-1]["sequence"] == 100
    assert data["frames"][-1]["truncated"]


def test_capture_retention_and_disk_failure(tmp_path, monkeypatch):
    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))
    monkeypatch.setattr("pal.llm.decode_diagnostics.MAX_CAPTURES", 2)
    capture = DecodeFailureCapture()
    replace = os.replace

    def replace_with_tied_mtime(source, target):
        replace(source, target)
        os.utime(target, ns=(1, 1))

    monkeypatch.setattr("pal.llm.decode_diagnostics.os.replace", replace_with_tied_mtime)
    for attempt in range(4):
        assert capture.save(ShapeDecodeError("test"), attempt_id=attempt)
    files = list((tmp_path / "llm-decode-failures").glob("*.json"))
    assert {json.loads(path.read_text())["attempt_id"] for path in files} == {2, 3}
    blocker = tmp_path / "not-a-directory"
    blocker.write_text("blocked")
    monkeypatch.setenv("PAL_LOG_ROOT", str(blocker))
    assert capture.save(ShapeDecodeError("original")) is None


def test_unserializable_diagnostic_does_not_interrupt_response(tmp_path, monkeypatch):
    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))
    capture = DecodeFailureCapture()
    capture.observe(_JSONFrame(0, {"extension": object()}))
    data = json.loads(capture.save(ShapeDecodeError("original")).read_text())
    assert data["capture_errors"] == 1
    assert not data["complete_capture"]


def test_endpoint_logs_full_decode_chain_at_warning(tmp_path, monkeypatch, caplog):
    from pal.llm.endpoint import ShapeEndpointInvoker
    from tests.test_llm_runtime_ir import _endpoint, _request

    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))

    class Transport:
        def frames(self, endpoint, request):
            yield _JSONFrame(0, {"choices": [{
                "message": {"role": "assistant", "tool_calls": [{
                    "id": "call-1", "type": "function",
                    "function": {"name": "read_file", "arguments": '{"range": 1,120}'},
                }]}, "finish_reason": "tool_calls",
            }]})

    with pytest.raises(ShapeDecodeError):
        ShapeEndpointInvoker(transport=Transport()).invoke(_endpoint(), _request())
    record = next(r for r in caplog.records if "LLM decode failed" in r.message)
    assert record.levelname == "WARNING"
    assert "failed_at=" in record.message
    assert "capture=" in record.message
    assert "Traceback (most recent call last)" in record.message
    assert "JSONDecodeError" in record.message
    assert "ShapeDecodeError" in record.message


@pytest.mark.parametrize("failure", ["hook", "transport", "terminal"])
def test_endpoint_captures_entire_observed_round_and_request_r(failure, tmp_path, monkeypatch):
    from dataclasses import replace
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.response_hooks import ProviderResponseHook, ProviderResponseHookRegistry, ProviderResponseHookError
    from tests.test_llm_runtime_ir import _endpoint, _request

    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))
    context = {
        "turn_id": "turn-1", "llm_round_index": 3,
        "history_cut": {"turn_count": 2, "intra_messages": 4, "revision": 9, "cut_id": "cut-9"},
        "right_messages": [{"message_id": "right-1", "role": "user", "parts": [{"kind": "text", "text": "R input"}]}],
    }
    request = replace(_request(), metadata={"failure_context": context})
    payload = {"choices": [{"delta": {"reasoning_content": "Original failing round"}, "finish_reason": None}]}

    class Transport:
        def frames(self, endpoint, request):
            assert "failure_context" not in request.payload
            yield _JSONFrame(0, payload)
            if failure == "transport":
                raise RuntimeError("stream disconnected")
            yield _JSONFrame(1, {"choices": [{"delta": {"content": "last piece"}, "finish_reason": "error" if failure == "terminal" else "stop"}]})

    def reject(_context, updates):
        for update in updates:
            if "last piece" in update.response.text:
                raise ProviderResponseHookError("response rejected")
            yield update

    registry = ProviderResponseHookRegistry({"test": ProviderResponseHook("test", reject)}) if failure == "hook" else ProviderResponseHookRegistry({})
    invoker = ShapeEndpointInvoker(transport=Transport(), response_hooks=registry)
    if failure == "terminal":
        response = list(invoker.invoke_updates(_endpoint(), request))[-1].response
        assert response.finish_reason.value == "error"
    else:
        with pytest.raises(RuntimeError):
            list(invoker.invoke_updates(_endpoint(), request))
    files = list(tmp_path.glob("llm-decode-failures/*.json"))
    assert len(files) == 1
    document = json.loads(files[0].read_text())
    assert document["frames"][0]["payload"] == payload
    assert document["total_frames"] == (1 if failure == "transport" else 2)
    assert document["request_context"]["snapshot"] == context
    assert document["request_context"]["complete_capture"]
    assert document["complete_capture"]
    assert files[0].stat().st_mode & 0o777 == 0o600


def test_context_truncation_is_explicit_and_success_never_writes_capture(tmp_path, monkeypatch):
    from pal.llm.endpoint import ShapeEndpointInvoker
    from tests.test_llm_runtime_ir import _endpoint, _request

    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))
    monkeypatch.setattr("pal.llm.decode_diagnostics.MAX_CONTEXT_BYTES", 1024)
    context = {"turn_id": "T", "history_cut": {"cut_id": "cut-1"},
               "right_messages": ["x" * 10000, "tail evidence"]}
    capture = DecodeFailureCapture()
    document = json.loads(capture.save(RuntimeError("failed"), request_context=context).read_text())
    assert not document["request_context"]["complete_capture"]
    assert "tail evidence" in document["request_context"]["snapshot_tail"]
    assert document["request_context"]["snapshot_identity"] == {
        "turn_id": "T", "history_cut": {"cut_id": "cut-1"},
    }
    before = set(tmp_path.rglob("*.json"))

    class Transport:
        def frames(self, endpoint, request):
            yield _JSONFrame(0, {"choices": [{"message": {"content": "ok"}, "finish_reason": "stop"}]})

    ShapeEndpointInvoker(transport=Transport()).invoke(_endpoint(), _request())
    assert set(tmp_path.rglob("*.json")) == before


@pytest.mark.parametrize("native", [False, True])
def test_executor_freezes_r_before_submission_moves_cut_and_keeps_failure_out_of_l1(tmp_path, monkeypatch, native, request):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory import MemoryService
    from tests.test_v3_n3_vertical_trace import _runtime, _executor, _request_for, _drive

    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))
    if native:
        from pal.memory.native_turn_storage import native_turn_table_factory
        from pal.memory.history_owner import native_history_owner_factory
        from pal.memory.service import InMemoryL1Store
        from pal.memory.turn_ir import L1TurnStore
        module = request.getfixturevalue("native_module")
        if not getattr(module, "HISTORY_DIAGNOSTIC_RIGHT_ENABLED", False):
            pytest.skip("native diagnostic R snapshot required")
        memory = MemoryService(l1_store=InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(module))),
                               history_owner_factory=native_history_owner_factory(module))
    else:
        memory = MemoryService()
    memory.begin_l1_turn("old", user_message=LLMMessageIR(
        MessageRole.USER, (TextPartIR("already submitted"),), message_id="left-1",
    ))
    memory.settle_l1_turn("old")
    memory.history_root.promote()
    memory.begin_l1_turn("T", user_message=LLMMessageIR(
        MessageRole.USER, (TextPartIR("current R input"),), message_id="right-1",
    ))
    cut_before = memory.history_root.cut

    class Transport:
        def frames(self, endpoint, request):
            assert "failure_context" not in request.payload
            yield _JSONFrame(0, {"choices": [{"delta": {"reasoning_content": "failed reasoning"}}]})
            yield _JSONFrame(1, {"choices": [{"message": {"tool_calls": [{
                "id": "broken", "type": "function",
                "function": {"name": "read_file", "arguments": '{"target":'},
            }]}, "finish_reason": "tool_calls"}]})

    executor = _executor(memory, _runtime(Transport()))
    if native:
        def forbid(*_):
            pytest.fail("native diagnostic snapshot decoded R before failure")
        monkeypatch.setattr(memory.history_root, "right_messages", forbid)
    _drive(executor, _request_for(memory, ()))
    document = json.loads(next(tmp_path.glob("llm-decode-failures/*.json")).read_text())
    context = document["request_context"]["snapshot"]
    assert context["turn_id"] == "T"
    assert context["llm_round_index"] == 1
    assert context["history_cut"]["cut_id"] == cut_before.cut_id
    assert context["history_cut"]["revision"] == cut_before.revision
    assert [m["message_id"] for m in context["right_messages"]] == ["right-1"]
    assert memory.history_root.cut.revision > cut_before.revision
    assert "failed reasoning" in json.dumps(document["frames"])
    assert all("failed reasoning" not in m.reasoning_text
               for turn in memory.history.turns for m in turn.messages)


def test_native_failure_context_reader_is_cold_and_preserves_original_error(tmp_path, monkeypatch):
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import NativeFailureContext
    from tests.test_llm_runtime_ir import _endpoint, _request
    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))
    calls = []
    identity = {"turn_id": "T", "history_cut": {"cut_id": "cut"}}
    def read():
        calls.append(True)
        return [{"message_id": "pinned R"}]
    request = replace(_request(), native_failure_context=NativeFailureContext(identity, read), metadata={"failure_context": identity})
    class Success:
        def frames(self, endpoint, request):
            yield _JSONFrame(0, {"choices": [{"message": {"content": "ok"}, "finish_reason": "stop"}]})
    ShapeEndpointInvoker(transport=Success()).invoke(_endpoint(), request)
    assert calls == [] and not list(tmp_path.rglob("*.json"))
    capture = DecodeFailureCapture()
    path = capture.save(RuntimeError("original failure"), request_context=identity,
                        request_context_reader=request.native_failure_context.materialize)
    doc = json.loads(path.read_text())
    assert calls == [True] and doc["request_context"]["snapshot"] == {**identity, "right_messages": [{"message_id": "pinned R"}]}
    def unavailable():
        raise RuntimeError("diagnostic pin unavailable")
    path = capture.save(ValueError("original error"), request_context=identity, request_context_reader=unavailable)
    doc = json.loads(path.read_text())
    assert doc["error_type"] == "ValueError" and doc["error"] == "original error"
    assert doc["request_context"]["complete_capture"] is False
    assert doc["request_context"]["snapshot_identity"] == identity
    assert "diagnostic pin unavailable" in doc["request_context"]["capture_error"]


def test_native_diagnostic_tail_validates_and_reconstructs_portable_frames(tmp_path, monkeypatch):
    from pal.llm.native_diagnostic_values import NativeDiagnosticFrames
    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))
    payload = {"type": "frame", "text": "😀\u0000"}
    raw = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    native = NativeDiagnosticFrames.read((1, 0, 0, ((0, len(raw), False, raw),)))
    assert native is not None
    capture = DecodeFailureCapture()
    capture.observe_native_failure(native)
    data = json.loads(capture.save(ShapeDecodeError("original")).read_text())
    assert data["frames"] == [{"sequence": 0, "payload": payload}]
    assert data["complete_capture"] and data["total_frames"] == 1

    assert NativeDiagnosticFrames.read((2, 0, 0, ((0, len(raw), False, raw),))) is None
    assert NativeDiagnosticFrames.read((1, 0, 1, ((0, len(raw), False, raw),))) is None
    malformed = b'{"not-json":\xff'
    native = NativeDiagnosticFrames.read((4, 1, 1, (
        (1, len(raw), False, raw),
        (2, len(malformed), False, malformed),
        (3, 8_000, True, b"tail"),
    )))
    assert native is not None
    capture = DecodeFailureCapture(max_bytes=1024)
    capture.observe_native_failure(native)
    data = json.loads(capture.save(ShapeDecodeError("original")).read_text())
    assert not data["complete_capture"]
    assert (data["total_frames"], data["dropped_frames"], data["truncated_frames"], data["capture_errors"]) == (4, 1, 1, 1)
    assert data["frames"][1]["invalid_json"]
    assert data["frames"][2]["truncated"]
    assert data["frames"][2]["payload_tail"] == "tail"
    assert capture.retained_bytes <= 1024

    capture = DecodeFailureCapture()
    capture.observe_native_failure(None)
    data = json.loads(capture.save(ShapeDecodeError("original")).read_text())
    assert not data["complete_capture"] and data["capture_errors"] == 1

    ambiguous = [b'{"key":1,"key":2}', '{"key":1}'.encode("utf-16"), b'{"value":NaN}']
    capture = DecodeFailureCapture()
    native = NativeDiagnosticFrames.read((3, 0, 0, tuple(
        (i, len(raw), False, raw) for i, raw in enumerate(ambiguous))))
    capture.observe_native_failure(native)
    data = json.loads(capture.save(ShapeDecodeError("original")).read_text())
    assert not data["complete_capture"] and data["capture_errors"] == 3
    assert all(frame["invalid_json"] for frame in data["frames"])

    from pal.llm.native_model_service import NativeFailure, NativeModelHost, FailureKind, SubmissionExtent
    original = (7, (int(FailureKind.PROTOCOL), int(SubmissionExtent.SUBMITTED), "original", None, "null", None))
    received = NativeModelHost._observation((22, (original, ("invalid",))))
    assert isinstance(received, NativeFailure)
    assert received.kind is FailureKind.PROTOCOL and received.extent is SubmissionExtent.SUBMITTED
    assert received.diagnostic == "original" and received.diagnostic_frames is None


@pytest.mark.parametrize("provider,shape,model", [
    ("openai", "openai_completion", "local"),
    ("openai", "openai_response", "gpt-6-astra"),
    ("anthropic", "anthropic_messages", "claude-offline"),
    ("google", "gemini_interactions", "gemini-offline"),
])
@pytest.mark.parametrize("stream", [True, False], ids=["sse", "json"])
def test_native_invalid_wire_body_is_honest_failure_capture(native_module, tmp_path, monkeypatch, provider, shape, model, stream):
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from threading import Thread
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, PromptRegionIR, TextPartIR, NativeFailureContext
    from pal.llm.serde import message_to_payload
    from pal.memory.history_owner import native_history_owner_factory
    from pal.memory.history_root import HistoryRoot
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnStore
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.transport import DirectEndpointTransport
    from pal.llm.transport_contracts import LLMTransportError
    from tests.test_model_switch import endpoint

    if not getattr(native_module, "MODEL_FAILURE_FRAME_CAPTURE_ENABLED", False):
        pytest.skip("native frame receipt required")
    monkeypatch.setenv("PAL_LOG_ROOT", str(tmp_path))
    invalid = b'{"malformed":'
    body = b"data: " + invalid + b"\n\n" if stream else invalid

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if stream else "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        caps = {"prompt_cache": {"enabled": False}}
        if shape == "gemini_interactions":
            caps["continuation_mode"] = "full"
        ep = endpoint("fixture", model, provider=provider, transport="http", wire_shape=shape,
                      base_url=f"http://127.0.0.1:{server.server_port}/v1",
                      capabilities_blob=caps, supports_response_continuation=False)
        invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
            native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True), native_model_auto=True)
        message = LLMMessageIR(MessageRole.USER, (TextPartIR("hi"),), message_id="u",
                               prompt_region=PromptRegionIR.ACTIVE_INPUT)
        root = HistoryRoot(L1TurnStore(table_factory=native_turn_table_factory(native_module)),
                           owner_factory=native_history_owner_factory(native_module))
        root.begin_right_turn("turn", user_message=message)
        expected = [message_to_payload(m) for m in root.right_messages()]
        pin = root.capture_diagnostic_right()
        assert pin is not None
        identity = {"turn_id": "turn", "llm_round_index": 1}
        submitted = []
        reads = []
        def on_submit(receipt):
            submitted.append(receipt)
            root.store.clear()
        def read_right():
            assert submitted and not root.right_messages()
            reads.append(True)
            return pin.read()
        req = LLMRequestIR((message,), (), GenerationPolicyIR(16), logical_scope_id="pal:resident",
                           metadata={"failure_context": identity},
                           native_failure_context=NativeFailureContext(identity, read_right))
        assert invoker.native_direct_for(ep, req)
        with pytest.raises(LLMTransportError):
            invoker.invoke(ep, req, stream=stream, timeout_seconds=4, submission_sink=on_submit)
        assert len(submitted) == len(reads) == 1
        path, = (tmp_path / "llm-decode-failures").glob("*.json")
        data = json.loads(path.read_text())
        assert data["total_frames"] == 1 and data["capture_errors"] == 1
        assert not data["complete_capture"]
        assert data["request_context"]["complete_capture"]
        assert data["request_context"]["snapshot"] == {**identity, "right_messages": expected}
        assert data["frames"] == [{
            "sequence": 0, "invalid_json": True, "original_bytes": len(invalid), "payload_tail": invalid.decode(),
        }]
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
