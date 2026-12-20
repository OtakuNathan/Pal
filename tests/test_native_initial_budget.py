"""The actual strict first-count path cannot settle a probe in Python."""
from dataclasses import replace
import asyncio
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import threading

import pytest

from pal.llm.compaction import native_origin
from pal.llm.contracts import LLMPreflightRequest
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole,
                        PromptRegionIR, ReplayEnvelope, TextPartIR, WireShape)
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeModelError, NativeModelHost, FailureKind, SubmissionExtent
from pal.llm.runtime import EndpointResolver, LLMRuntime
from pal.llm.native_settings import NativeRuntimeSettingsRepository
from tests.test_native_model_settings import prepare_database
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_compaction_strategies import OperationTransport
from tests.test_model_switch import endpoint, Settings
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("catalogue", [False, True])
@pytest.mark.parametrize("poll", [False, True])
@pytest.mark.parametrize("kind", ["provider", "optional_failure", "required_failure"])
def test_strict_initial_budget_count_settlement(native_module, monkeypatch, tmp_path, poll, kind, catalogue):
    sent = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            sent.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            failure = kind != "provider"
            payload = {"error": {"message": "fixture count unavailable", "type": "server_error"}} if failure else {"input_tokens": 41}
            body = json.dumps(payload).encode()
            self.send_response(503 if failure else 200)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    monkeypatch.setenv("SHARED_TEST_KEY", "synthetic")
    spec = endpoint("budget", "gpt-6.2-sol", transport="http", context_window=256,
                    max_output_tokens=128, supports_streaming=False,
                    capabilities_blob={"prompt_cache": {"enabled": False}, "strategy_options": {"count_input": True, "max_input": 922000,
                                                              "standard_input": 272000},
                                       "physical_context_window": 1050000})
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("hello first budget"),)),), (), GenerationPolicyIR(128))
    if kind == "required_failure":
        seed = LLMMessageIR(MessageRole.ASSISTANT, (), message_id="window", semantic_kind="conversation_continuity",
                            prompt_region=PromptRegionIR.SETTLED_HISTORY,
                            replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, spec.endpoint_id, spec.model_id,
                                {"_pal_compaction": {"version": 1, "origin": native_origin(spec), "covered_prefix": []},
                                 "output": [{"type": "compaction", "encrypted_content": "fixture"}]}))
        request = replace(request, messages=(seed, *request.messages))
    source = LLMPreflightRequest(request)
    portable = OperationTransport()
    portable.count = 41
    oracle = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings("budget"),
                        endpoint_invoker=ShapeEndpointInvoker(transport=portable))

    def unsupported(*_, **__):
        raise TimeoutError("fixture count unavailable")

    if kind != "provider":
        monkeypatch.setattr(portable, "frames", unsupported)

    def forbidden(*_, **__):
        pytest.fail("strict initial count must not be settled or submitted by Python")

    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
                                   native_model_host=host, native_model_auto=True, native_model_required=True,
                                   native_projection_bridge=NativeProjectionBridge(host, direct=True))
    mount = host.prepare_endpoint_plan
    monkeypatch.setattr(host, "prepare_endpoint_plan", lambda config: mount(
        replace(config, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
    settings = (NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "settings.sqlite"))
                if catalogue else Settings("budget"))
    settings.set_active_llm_endpoint_id("budget")
    runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), settings, endpoint_invoker=invoker)
    try:
        monkeypatch.setattr(host, "settle_budget", forbidden)
        monkeypatch.setattr(runtime, "_count_native_input_legacy", forbidden)

        def preflight():
            return asyncio.run(runtime.preflight(source)) if poll else runtime._preflight_response(source)

        if kind == "required_failure":
            with pytest.raises(TimeoutError):
                oracle._preflight_response(source)
            with pytest.raises(Exception) as failed:
                preflight()
            cause = failed.value if isinstance(failed.value, NativeModelError) else failed.value.__cause__
            assert isinstance(cause, NativeModelError)
            assert cause.failure.kind is FailureKind.PROVIDER and cause.failure.http_status == 503
            assert cause.failure.extent is SubmissionExtent.SUBMITTED
        else:
            expected = oracle._preflight_response(source)
            actual = preflight()
            assert actual.status == expected.status and actual.target_input_budget == expected.target_input_budget
            assert actual.breakdown["estimated_input_tokens"] == expected.breakdown["estimated_input_tokens"]
            assert actual.breakdown["budget_source"] == expected.breakdown["budget_source"]
            if kind == "optional_failure":
                assert actual.breakdown["count_failure_kind"] == "provider"
                assert actual.breakdown["count_failure_extent"] == "submitted"
                assert actual.breakdown["count_http_status"] == 503
                assert "premium_compact" not in actual.breakdown
        assert len(sent) == 1 and sent[0][0].endswith("/input_tokens")
    finally:
        runtime.close()
        oracle.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
