"""Native retry policy uses typed extent and actual admission, not text guessing."""
import asyncio
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.chatgpt import PROFILE, QUOTA_CODE
from pal.llm.native_model_invocation import _failure
from pal.llm.native_model_service import (AccessPauseReceipt, FailureKind, NativeAccessEvidence, NativeFailure,
                                         NativeModelError, SubmissionExtent)
from pal.llm.native_retry import decide_retry
from pal.llm.runtime import _classify_retry_error
from tests.test_native_live_bridge import native_module  # noqa: F401


def decide(native_module, failure, **kwargs):
    compiler = native_module.compile_model_retry_policy
    error = _failure(failure)
    assert isinstance(error, Exception)
    value = decide_retry(compiler, error, attempt=kwargs.pop("attempt", 0), limit=kwargs.pop("limit", 3),
        accepted=kwargs.pop("accepted", False), semantic=kwargs.pop("semantic", False), entropy=kwargs.pop("entropy", 0),
        fallback=lambda: pytest.fail("native failure cannot use Python text classifier"), **kwargs)
    return error, value


@pytest.mark.parametrize("status,kind,retry", [(400,"bad_request",False),(401,"credential",False),(403,"credential",False),
    (429,"rate_limit",True),(500,"server",True),(502,"server",True),(503,"server",True),(504,"server",True),(529,"server",True)])
def test_native_rejected_http_matches_portable(native_module, status, kind, retry):
    error, result = decide(native_module, NativeFailure(FailureKind.PROVIDER, SubmissionExtent.SUBMITTED, "", http_status=status))
    assert result.reason == kind == _classify_retry_error(error)
    assert result.retry is retry and not result.provider_started
    assert result.delay_ms == (500 if retry else 0)
    _, accepted = decide(native_module, NativeFailure(FailureKind.PROVIDER, SubmissionExtent.SUBMITTED, "", http_status=status), accepted=True)
    assert accepted.provider_started and not accepted.retry


def test_native_retry_refuses_ambiguous_submission_and_item_conflict(native_module):
    for extent in (SubmissionExtent.UNKNOWN, SubmissionExtent.SUBMITTED):
        _, result = decide(native_module, NativeFailure(FailureKind.TRANSPORT, extent, "unknown"))
        assert result.provider_started and not result.retry
    _, result = decide(native_module, NativeFailure(FailureKind.PROVIDER, SubmissionExtent.SUBMITTED, "",
        http_status=409, provider_detail={"error":{"code":"item_conflict"}}))
    assert result.reason == "item_conflict" and not result.retry
    _, result = decide(native_module, NativeFailure(FailureKind.TRANSPORT, SubmissionExtent.NOT_SUBMITTED, ""), semantic=True)
    assert result.provider_started and not result.retry


@pytest.mark.parametrize("code,retryable,extent,reason,retry", [
    (QUOTA_CODE,False,SubmissionExtent.NOT_SUBMITTED,"subscription_usage_limit",False),
    ("reauthorization_required",False,SubmissionExtent.NOT_SUBMITTED,"subscription_auth",False),
    ("network_error",True,SubmissionExtent.NOT_SUBMITTED,"server",True),
    ("network_error",True,SubmissionExtent.UNKNOWN,"server",False),
    ("request_failed",False,SubmissionExtent.NOT_SUBMITTED,"subscription_request",False),
])
def test_native_access_receipt_preserves_retry_authority(native_module, code, retryable, extent, reason, retry):
    evidence = NativeAccessEvidence(PROFILE, code, "", "", None, retryable, AccessPauseReceipt.NOT_REQUIRED)
    _, result = decide(native_module, NativeFailure(FailureKind.PROVIDER, extent, "", access=evidence))
    assert result.reason == reason and result.retry is retry


def test_native_backoff_cap_and_limit(native_module):
    failure = NativeFailure(FailureKind.TRANSPORT, SubmissionExtent.NOT_SUBMITTED, "")
    for attempt in (0, 1, 2, 6, 60):
        base = min(500 * 2 ** attempt, 32000)
        _, first = decide(native_module, failure, attempt=attempt, limit=100, entropy=0)
        _, last = decide(native_module, failure, attempt=attempt, limit=100, entropy=1_000_000)
        assert first.delay_ms == base and last.delay_ms == base * 5 // 4
    _, result = decide(native_module, failure, limit=1)
    assert not result.retry and result.delay_ms == 0


@pytest.mark.parametrize("cancel_retry", [False, True])
def test_native_runtime_retries_one_explicit_rejection_without_python_policy(native_module, monkeypatch, tmp_path, cancel_retry):
    from pal.llm.contracts import collect_generation
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import Settings, endpoint

    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            if len(seen) == 1:
                status, value = 429, {"error": {"code": "fixture_rate_limit"}}
            else:
                status, value = 200, {"id": "accepted", "model": "vision", "status": "completed", "output": [
                    {"type": "message", "role": "assistant", "content": [{"type": "output_text", "text": "ok"}]}],
                    "usage": {"input_tokens": 3, "output_tokens": 1}}
            body = json.dumps(value).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    monkeypatch.setenv("PAL_NATIVE_RETRY_FIXTURE", "synthetic")

    def forbidden(*_, **__):
        pytest.fail("native retry cannot use portable provider or retry policy")

    host.configure_secrets(tmp_path)
    spec = endpoint("native-retry", "vision", transport="http", base_url=f"http://127.0.0.1:{server.server_port}/v1",
                    credential_ref="PAL_NATIVE_RETRY_FIXTURE", supports_streaming=False)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings("native-retry"), endpoint_invoker=invoker)
    try:
        monkeypatch.setattr("pal.llm.native_model_invocation.asyncio.sleep", forbidden)
        monkeypatch.setattr("pal.llm.runtime._retry_delay", forbidden)
        monkeypatch.setattr("pal.llm.runtime._classify_retry_error", forbidden)
        request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("fixture"),)),), (), GenerationPolicyIR(128))
        if cancel_retry:
            async def run():
                admitted = asyncio.Event()
                begin = host.begin_delay
                def begin_delay(ms):
                    ticket = begin(ms)
                    admitted.set()
                    return ticket
                monkeypatch.setattr(host, "begin_delay", begin_delay)
                task = asyncio.create_task(collect_generation(runtime.generate(request)))
                await asyncio.wait_for(admitted.wait(), 2)
                task.cancel()
                with pytest.raises(asyncio.CancelledError):
                    await asyncio.wait_for(task, 2)
            asyncio.run(run())
            assert len(seen) == 1
        else:
            response = asyncio.run(collect_generation(runtime.generate(request))).response
            assert response.text == "ok"
            assert len(seen) == 2 and seen[0] == seen[1]
        assert runtime.usage_ledger.snapshot()["failed_attempt_count"] == 1
    finally:
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_native_delay_exact_ticket_capacity_and_shutdown(native_module):
    import select
    from pal.llm.native_model_service import (NativeModelHost, NativeDelayOutcome, NativePollError,
                                              PollCode, RegistryCode, NativeModelMountError)
    host = NativeModelHost(native_module, capacity=2)
    try:
        first = host.begin_delay(40000)
        second = host.begin_delay(1)
        assert second.number > first.number
        with pytest.raises(NativePollError) as busy:
            host.take_delay(first)
        assert busy.value.code is PollCode.BUSY
        with pytest.raises(NativePollError) as overflow:
            host.begin_delay(1)
        assert overflow.value.code is PollCode.OVERFLOW
        with pytest.raises(NativeModelMountError) as bound:
            host.shutdown()
        assert bound.value.code is RegistryCode.BOUND_WITH_WORK
        assert select.select([second.fd], [], [], 2)[0] == [second.fd]
        assert host.take_delay(second) is NativeDelayOutcome.ELAPSED
        with pytest.raises(NativePollError) as stale:
            host.take_delay(second)
        assert stale.value.code is PollCode.MISSING
        host.cancel_delay(first)
        assert select.select([first.fd], [], [], 2)[0] == [first.fd]
        assert host.take_delay(first) is NativeDelayOutcome.CANCELLED
        assert host.shutdown()
    finally:
        host.close()


def test_native_delay_async_cancellation_joins_before_return(native_module):
    from pal.llm.native_model_invocation import NativeDelay
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.transport_contracts import LLMStreamCancelledError, LLMStreamControl
    host = NativeModelHost(native_module, capacity=2)

    async def run():
        for _ in range(15):
            task = asyncio.create_task(NativeDelay(40, host).execute())
            await asyncio.sleep(0)
            task.cancel()
            asyncio.get_running_loop().call_soon(task.cancel)
            with pytest.raises(asyncio.CancelledError):
                await asyncio.wait_for(task, 2)
        control = LLMStreamControl()
        task = asyncio.create_task(NativeDelay(40, host, control).execute())
        await asyncio.sleep(0)
        control.cancel("test cancellation")
        with pytest.raises(LLMStreamCancelledError):
            await asyncio.wait_for(task, 2)
        # Pre-cancelled control must also join its timer after binding.
        with pytest.raises(LLMStreamCancelledError):
            await asyncio.wait_for(NativeDelay(40, host, control).execute(), 2)
        await asyncio.wait_for(NativeDelay(0.001, host).execute(), 2)
    try:
        asyncio.run(run())
        assert host.shutdown()
    finally:
        host.close()
