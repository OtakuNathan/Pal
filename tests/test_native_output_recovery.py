"""Output recovery merges replay and usage in the selected native shape image."""
from __future__ import annotations

from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR, WireShape
from pal.llm.native_model_service import NativeComplete, NativeEndpointConfig, NativeFailure, NativeModelError, NativeModelHost, RecoveryAction
from pal.llm.output_recovery import merge_responses, safe_truncated_response, recovery_policy_input, recovery_settings, has_committed_tool_calls
from pal.llm.serde import response_to_payload
from tests.test_native_live_bridge import native_module  # noqa: F401


def response_for(shape: WireShape, text: str, length: bool, serial: int):
    if shape is WireShape.OPENAI_COMPLETION:
        return {"id":f"r{serial}","model":"vision","choices":[{"message":{"role":"assistant","content":text},
            "finish_reason":"length" if length else "stop"}],
            "usage":{"prompt_tokens":serial+10,"completion_tokens":serial+1}}
    if shape is WireShape.OPENAI_RESPONSE:
        value = {"id":f"r{serial}","model":"vision","status":"incomplete" if length else "completed",
            "output":[{"type":"message","role":"assistant","id":f"m{serial}","status":"incomplete" if length else "completed",
                "content":[{"type":"output_text","text":text}]}],
            "usage":{"input_tokens":serial+10,"output_tokens":serial+1}}
        if length:
            value["incomplete_details"] = {"reason":"max_output_tokens"}
        return value
    if shape is WireShape.ANTHROPIC_MESSAGES:
        return {"id":f"r{serial}","model":"vision","type":"message","role":"assistant",
            "content":[{"type":"text","text":text}],"stop_reason":"max_tokens" if length else "end_turn",
            "usage":{"input_tokens":serial+10,"output_tokens":serial+1}}
    return {"id":f"r{serial}","model":"vision","status":"incomplete" if length else "completed",
        "steps":[{"type":"model_output","content":[{"type":"text","text":text}]}],
        "usage":{"total_input_tokens":serial+10,"total_output_tokens":serial+1}}


@pytest.mark.parametrize("shape", list(WireShape))
def test_native_recovery_transform_preserves_exact_python_replay_and_usage(native_module, shape):
    pending = [response_for(shape, text, length, serial) for serial,(text,length) in enumerate(
        [("discarded",True),("first",True),(" second",False)],1)]
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(self.rfile.read(int(self.headers["Content-Length"])))
            body = json.dumps(pending.pop(0)).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1",0),Handler)
    thread = threading.Thread(target=server.serve_forever,daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    config = NativeEndpointConfig("recover","vision",f"http://127.0.0.1:{server.server_port}/v1",
                                  shape.value,"scope",direct=True)
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER,(TextPartIR("fixture"),)),),(),GenerationPolicyIR(128))
    responses = []
    try:
        host.mount(config)
        for index in range(3):
            opened = host.generate("recover",request,f"attempt-{index}",stream=False,timeout_ms=3000)
            try:
                for _ in range(100):
                    value = host.next(opened.stream_id)
                    if isinstance(value,(NativeComplete,NativeFailure)):
                        break
                assert isinstance(value,NativeComplete),value
                responses.append(replace(value.response,attempt_ids=(f"attempt-{index}",)))
            finally:
                host.close_stream(opened.stream_id)
        discarded, first, final = responses
        assert host.recovery_committed_tools(first) == has_committed_tool_calls(first)
        assert first.finish_reason.value == "length"
        assert final.finish_reason.value == "stop"
        expected_first = safe_truncated_response(first)
        actual_first = host.recover_transform("recover",(first,),sanitize=True)
        assert response_to_payload(actual_first) == response_to_payload(expected_first)
        expected = merge_responses([expected_first,final],discarded=(discarded,))
        actual = host.recover_transform("recover",(actual_first,final),discarded=(discarded,))
        assert response_to_payload(actual) == response_to_payload(expected)
        assert actual.message.native_response_pin is not None
        assert actual.message.has_certified_native_replay
        preferences = (True, False, False, False, 128, 128, 256, 1)
        transaction = host.recovery_transaction("recover", preferences, discarded, allow_discarded_retry=True)
        action, ticket, _, upper = transaction.step()
        assert action == RecoveryAction.PROBE_ESCALATION and upper == 256
        assert transaction.budget(ticket-1, True)[0] == RecoveryAction.INVALID
        assert transaction.step() == (action, ticket, 0, upper)
        submit = transaction.budget(ticket, True)
        assert submit[0] == RecoveryAction.SUBMIT_ESCALATION
        assert transaction.budget(ticket, True)[0] == RecoveryAction.INVALID
        assert transaction.accepted(submit[1], host.recovery_fragment(discarded))[0] == RecoveryAction.INVALID
        sanitize = transaction.accepted(submit[1], host.recovery_fragment(first))
        assert sanitize[0] == RecoveryAction.SANITIZE_FRAGMENT
        command = transaction.transform(sanitize[1])
        assert command is not None
        transformed = host.transform_recovery_step(command)
        with pytest.raises((TypeError, RuntimeError)):
            host.transform_recovery_step(command)
        assert response_to_payload(transformed) == response_to_payload(expected_first)
        assert transaction.sanitized(sanitize[1], host.recovery_fragment(discarded))[0] == RecoveryAction.INVALID
        probe = transaction.sanitized(sanitize[1], host.recovery_fragment(transformed))
        assert (probe[0], probe[2]) == (RecoveryAction.PROBE_CONTINUATION, 1)
        second = transaction.budget(probe[1], True)
        assert (second[0], second[2]) == (RecoveryAction.SUBMIT_CONTINUATION, 1)
        assert transaction.accepted(second[1], host.recovery_fragment(first))[0] == RecoveryAction.INVALID
        merge = transaction.accepted(second[1], host.recovery_fragment(final))
        assert merge[0] == RecoveryAction.MERGE_SUCCESS
        result = host.transform_recovery_step(transaction.transform(merge[1]))
        assert response_to_payload(result) == response_to_payload(expected)
        assert transaction.merged(merge[1], host.recovery_fragment(result))[0] == RecoveryAction.COMPLETE

        denied = host.recovery_transaction("recover", preferences, first, allow_discarded_retry=True)
        sanitize = denied.budget(denied.step()[1], False)
        assert sanitize[0] == RecoveryAction.SANITIZE_FRAGMENT
        transformed = host.transform_recovery_step(denied.transform(sanitize[1]))
        probe = denied.sanitized(sanitize[1], host.recovery_fragment(transformed))
        merge = denied.budget(probe[1], False)
        assert (merge[0], merge[2]) == (RecoveryAction.MERGE_EXHAUSTED, 0)
        result = host.transform_recovery_step(denied.transform(merge[1]))
        assert response_to_payload(result) == response_to_payload(merge_responses([expected_first]))
        assert denied.merged(merge[1], host.recovery_fragment(result))[0] == RecoveryAction.COMPLETE

        abandoned = host.recovery_transaction("recover", preferences, first, allow_discarded_retry=False)
        ticket = abandoned.step()[1]
        assert abandoned.abort(ticket-1)[0] == RecoveryAction.INVALID
        stopped = abandoned.abort(ticket)
        assert stopped[0] == RecoveryAction.ABORTED
        assert abandoned.transform(stopped[1]) is None
        assert abandoned.abort(stopped[1])[0] == RecoveryAction.INVALID
        assert len(seen)==3  # transformations never submit a provider request
        host.mount(replace(config,endpoint_id="other"))
        with pytest.raises(NativeModelError,match="protocol"):
            host.recover_transform("other",(actual_first,final))
        assert host.shutdown()
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("catalogue", [False, True])
@pytest.mark.parametrize("mode", ["disabled", "escalate", "continue", "committed", "empty", "partial_tool", "default", "explicit"])
def test_strict_runtime_length_recovery_uses_native_transform_and_preserves_oracle_behavior(native_module, monkeypatch, tmp_path, mode, catalogue):
    import asyncio
    from pal.llm.contracts import collect_generation
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import Settings, endpoint

    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            value = response_for(WireShape.OPENAI_RESPONSE,"first" if len(seen)==1 else " second",len(seen)==1,len(seen))
            if mode == "committed" and len(seen) == 1:
                value["output"].append({"type":"function_call","id":"item-tool","call_id":"call-tool",
                                        "name":"fixture","arguments":"{}","status":"completed"})
            if mode in ("empty", "partial_tool") and len(seen) == 1:
                value["output"] = [] if mode == "empty" else [{
                    "type": "function_call", "id": "item-partial", "call_id": "call-partial",
                    "name": "fixture", "arguments": '{"partial":', "status": "incomplete",
                }]
            body = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type","application/json")
            self.send_header("Content-Length",str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server=ThreadingHTTPServer(("127.0.0.1",0),Handler)
    thread=threading.Thread(target=server.serve_forever,daemon=True)
    thread.start()
    host=NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    monkeypatch.setenv("PAL_NATIVE_RECOVERY_TEST","synthetic")
    def forbidden(*_,**__):
        pytest.fail("strict native output recovery cannot use a Python replay transform")
    caps={"prompt_cache":{"enabled":False}}
    if mode=="default":
        caps["max_output_recovery"]=True
    elif mode not in ("disabled", "explicit"):
        caps["max_output_recovery"]={"enabled":True,"upper_limit":256 if mode=="escalate" else 128,"max_continuations":1}
    spec=endpoint("recovery","vision",transport="http",base_url=f"http://127.0.0.1:{server.server_port}/v1",
                  credential_ref="PAL_NATIVE_RECOVERY_TEST",supports_streaming=False,max_output_tokens=128,capabilities_blob=caps)
    invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host,native_model_auto=True,native_model_required=True,native_projection_bridge=NativeProjectionBridge(host,direct=True))
    request=LLMRequestIR((LLMMessageIR(MessageRole.USER,(TextPartIR("question"),)),),(),GenerationPolicyIR(128))
    if mode == "explicit":
        request = replace(request, metadata={"max_output_recovery_enabled": True})
    settings = Settings("recovery")
    expected = None
    if catalogue:
        from pal.llm.native_settings import NativeRuntimeSettingsRepository
        from tests.test_native_model_settings import prepare_database
        oracle = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings("recovery"),
            endpoint_invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "synthetic")))
        try:
            expected = oracle._generate_response(request).response if mode == "escalate" else asyncio.run(collect_generation(oracle.generate(request))).response
        finally:
            oracle.close()
        seen.clear()
        settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "settings.sqlite"))
        settings.set_active_llm_endpoint_id("recovery")
    for name in (
        "pal.llm.model_adapter.counting_shape", "pal.llm.model_adapter.supports_native_compaction",
        "pal.llm.runtime.standard_input_limit", "pal.llm.runtime.provider_input_maximum", "pal.llm.runtime.physical_window",
    ):
        monkeypatch.setattr(name, forbidden)
    runtime=LLMRuntime(EndpointResolver(endpoints=(spec,)),settings,endpoint_invoker=invoker)
    try:
        assert runtime.model_adapters[spec.endpoint_id].native_route is not None
        original_budget = runtime._budget_program
        def guarded_budget(endpoint, request, **kwargs):
            assert "max_output_recovery_stage" not in request.metadata, "recovery budget must remain in the native owner"
            return original_budget(endpoint, request, **kwargs)
        monkeypatch.setattr(runtime, "_budget_program", guarded_budget)
        original_generate = host.generate
        def external_generate(*args, **kwargs):
            assert kwargs.get("recovery_permit") is None, "native recovery must not pass Python request data to generation"
            return original_generate(*args, **kwargs)
        monkeypatch.setattr(host, "generate", external_generate)
        monkeypatch.setattr("pal.llm.runtime.recovery_settings",forbidden)
        monkeypatch.setattr("pal.llm.runtime.has_committed_tool_calls",forbidden)
        monkeypatch.setattr("pal.llm.runtime.safe_truncated_response",forbidden)
        monkeypatch.setattr("pal.llm.runtime.merge_responses",forbidden)
        monkeypatch.setattr("pal.llm.output_recovery.safe_truncated_message",forbidden)
        monkeypatch.setattr("pal.llm.replay_acceptance.bind_accepted_replay",forbidden)
        if catalogue:
            monkeypatch.setattr("pal.llm.runtime.recovery_policy_input", forbidden)
            monkeypatch.setattr(runtime, "_default_recovery_attempts", forbidden)
            for name in ("recovery_transaction", "prepare_recovery_budget", "finish_recovery_budget", "transform_recovery_step",
                         "start_recovery_program"):
                monkeypatch.setattr(host, name, forbidden)
            monkeypatch.setattr(runtime, "_recover_length_program", forbidden)
        result = runtime._generate_response(request).response if mode=="escalate" else asyncio.run(collect_generation(runtime.generate(request))).response
        if expected is not None:
            assert (result.finish_reason, result.text, result.usage.input_tokens, result.usage.output_tokens,
                    result.provider_response_count, len(result.attempt_ids)) == (
                    expected.finish_reason, expected.text, expected.usage.input_tokens, expected.usage.output_tokens,
                    expected.provider_response_count, len(expected.attempt_ids))
        assert result.message.native_response_pin is not None
        if mode in ("disabled", "committed"):
            assert result.finish_reason.value=="length" and result.text=="first"
            assert len(seen)==1
            assert host.recovery_committed_tools(result) == (mode == "committed")
            if mode == "committed":
                assert [call.name for call in result.tool_calls] == ["fixture"]
        else:
            assert result.finish_reason.value=="stop"
            assert result.text==(" second" if mode in ("escalate", "empty", "partial_tool") else "first second")
            assert result.usage.input_tokens==23
            assert result.provider_response_count==2
            assert len(result.attempt_ids)==2
            assert len(seen)==2
            if mode=="escalate":
                assert seen[1]["max_output_tokens"]==256
            else:
                assert "Output limit reached" in json.dumps(seen[1])
            if mode in ("empty", "partial_tool"):
                assert not result.tool_calls
                assert not host.recovery_committed_tools(result)
                assert "call-partial" not in json.dumps(seen[1])
                assert "item-partial" not in json.dumps(seen[1])
    finally:
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(2)

@pytest.mark.parametrize("capabilities", [
    {}, {"max_output_recovery": True},
    {"max_output_recovery": {"enabled": True, "upper_limit": 70000, "max_continuations": 0}},
    {"max_output_recovery": {"enabled": True, "upper_limit": 128, "max_continuations": "bad"}},
    {"max_output_recovery": False, "max_output_tokens_upper_limit": 512, "max_output_recovery_attempts": -1},
    {"max_output_recovery": {"enabled": True, "upper_limit": -1, "max_continuations": 4}},
])
def test_native_recovery_policy_exact_portable_oracle(native_module, capabilities):
    from types import SimpleNamespace
    endpoint = SimpleNamespace(capabilities_blob=capabilities, max_output_tokens=256)
    host = NativeModelHost(native_module)
    try:
        for output in (128, 256, 65535):
            for explicit in (None, False, True, "yes", 1, 0, ""):
                request = LLMRequestIR((), (), GenerationPolicyIR(output), metadata={"max_output_recovery_enabled": explicit})
                actual = host.recovery_settings(recovery_policy_input(endpoint, request, default_attempts=3))
                assert actual == recovery_settings(endpoint, request, default_attempts=3)
    finally:
        host.close()

def test_recovery_binding_pins_retired_generation_and_requires_physical_join(native_module):
    seen: list[tuple[str, dict]] = []
    servers = []
    workers = []

    def server_for(label):
        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_POST(self):
                request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                seen.append((label, request))
                length = label == "old" and request["max_output_tokens"] == 128
                body = json.dumps(response_for(WireShape.OPENAI_RESPONSE, label, length, len(seen))).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        servers.append(server)
        workers.append(thread)
        return f"http://127.0.0.1:{server.server_port}/v1"

    old_url, new_url = server_for("old"), server_for("new")
    host = NativeModelHost(native_module)
    old = NativeEndpointConfig("recover", "vision", old_url, WireShape.OPENAI_RESPONSE.value, "scope", direct=True)
    new = replace(old, base_url=new_url)
    request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("fixture"),)),), (), GenerationPolicyIR(128))
    escalated = replace(request, policy=replace(request.policy, max_output_tokens=256))
    preferences = (True, False, False, False, 128, 128, 256, 0)

    def terminal(opened, attempt):
        for _ in range(100):
            value = host.next(opened.stream_id)
            if isinstance(value, NativeComplete):
                return replace(value.response, attempt_ids=(attempt,))
            assert not isinstance(value, NativeFailure), value
        pytest.fail("fixture has no semantic terminal")

    def seed(name):
        opened = host.generate("recover", request, name, stream=False, timeout_ms=3000, retain_recovery_binding=True)
        result = terminal(opened, name)
        assert result.native_recovery_binding is not None
        return opened, result

    try:
        host.mount(old)
        opened, first = seed("unjoined")
        refused = host.recovery_transaction("recover", preferences, first, allow_discarded_retry=True)
        with pytest.raises((TypeError, RuntimeError)):
            host.recovery_transaction("recover", preferences, first, allow_discarded_retry=True)
        submit = refused.budget(refused.step()[1], True)
        permit = refused.permit(submit[1])
        assert permit is not None and refused.permit(submit[1]) is None
        with pytest.raises(NativeModelError):
            host.generate("recover", escalated, "too-early", stream=False, timeout_ms=3000, recovery_permit=permit)
        assert len(seen) == 1
        assert refused.abort(submit[1])[0] == RecoveryAction.ABORTED
        host.close_stream(opened.stream_id)
        del refused, permit, first

        opened, first = seed("abandoned")
        host.close_stream(opened.stream_id)
        abandoned = host.recovery_transaction("recover", preferences, first, allow_discarded_retry=True)
        submit = abandoned.budget(abandoned.step()[1], True)
        unspent = abandoned.permit(submit[1])
        assert abandoned.abort(submit[1])[0] == RecoveryAction.ABORTED
        with pytest.raises((TypeError, RuntimeError)):
            host.generate("recover", escalated, "abandoned-permit", stream=False, timeout_ms=3000, recovery_permit=unspent)
        # The still-live aborted transaction and its stale command cannot pin
        # the generation or be reused by a different owner.
        foreign = NativeModelHost(native_module)
        try:
            foreign.mount(new)
            opened, first = seed("foreign")
            host.close_stream(opened.stream_id)
            foreign_tx = host.recovery_transaction("recover", preferences, first, allow_discarded_retry=True)
            submit = foreign_tx.budget(foreign_tx.step()[1], True)
            foreign_permit = foreign_tx.permit(submit[1])
            with pytest.raises(NativeModelError):
                foreign.generate("recover", escalated, "foreign-permit", stream=False, timeout_ms=3000, recovery_permit=foreign_permit)
            assert foreign_tx.abort(submit[1])[0] == RecoveryAction.ABORTED
        finally:
            foreign.close()

        opened, first = seed("joined")
        host.close_stream(opened.stream_id)
        transaction = host.recovery_transaction("recover", preferences, first, allow_discarded_retry=True)
        host.mount(new)
        submit = transaction.budget(transaction.step()[1], True)
        permit = transaction.permit(submit[1])
        opened = host.generate("recover", escalated, "continuation", stream=False, timeout_ms=3000,
                               config=new, recovery_permit=permit)
        result = terminal(opened, "continuation")
        with pytest.raises((TypeError, RuntimeError)):
            host.generate("recover", escalated, "duplicate", stream=False, timeout_ms=3000, recovery_permit=permit)
        merge = transaction.accepted(submit[1], host.recovery_fragment(result))
        assert merge[0] == RecoveryAction.MERGE_SUCCESS
        with pytest.raises(NativeModelError):
            host.transform_recovery_step(transaction.transform(merge[1]))
        host.close_stream(opened.stream_id)
        combined = host.transform_recovery_step(transaction.transform(merge[1]))
        assert combined.text == "old" and combined.provider_response_count == 2
        assert transaction.merged(merge[1], host.recovery_fragment(combined))[0] == RecoveryAction.COMPLETE
        replacement = host.generate("recover", escalated, "replacement", stream=False, timeout_ms=3000)
        assert terminal(replacement, "replacement").text == "new"
        host.close_stream(replacement.stream_id)
        assert [label for label, _ in seen] == ["old", "old", "old", "old", "old", "new"]
        assert seen[4][1]["max_output_tokens"] == 256
        assert seen[4][1]["input"] == seen[3][1]["input"]
        # Native ownership was explicitly released on completion/abort even
        # though these application-side receipt objects remain alive.
        assert host.shutdown()
    finally:
        host.close()
        for server in servers:
            server.shutdown()
            server.server_close()
        for worker in workers:
            worker.join(2)


@pytest.mark.parametrize("shape,scoped", [(shape, False) for shape in WireShape] + [(WireShape.ANTHROPIC_MESSAGES, True)])
@pytest.mark.parametrize("frozen", [False, True])
def test_native_owned_recovery_request_exact_wire(native_module, shape, scoped, frozen):
    from pal.llm.ir import InstructionScopeIR, PromptRegionIR
    from pal.llm.output_recovery import continuation_request
    from pal.llm.shapes import codec_for_shape
    from pal.llm.shapes.base import ShapeContext
    from pal.shared.json_values import thaw_json

    seen = []
    native_bytes, oracle_bytes = [], []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            raw = self.rfile.read(int(self.headers["Content-Length"]))
            if self.path.startswith("/oracle/"):
                oracle_bytes.append(raw)
                body = json.dumps(response_for(shape, "oracle", False, 100)).encode()
            else:
                native_bytes.append(raw)
                seen.append(json.loads(raw))
                serial = len(seen)
                body = json.dumps(response_for(shape, f"part-{serial}", serial < 3, serial)).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    oracle_host = NativeModelHost(native_module)
    full = LLMRequestIR((
        LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("stable"),), message_id="sys", prompt_region=PromptRegionIR.STABLE_SYSTEM),
        LLMMessageIR(MessageRole.USER, (TextPartIR("earlier"),), message_id="u1", prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("earlier answer"),), message_id="a1", prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.USER, (TextPartIR("current"),), message_id="u2", prompt_region=PromptRegionIR.ACTIVE_INPUT),
        *((LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("transient scoped instruction"),), message_id="d2",
                       instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE, prompt_region=PromptRegionIR.ACTIVE_DYNAMIC),)
           if scoped else ()),
    ), (), GenerationPolicyIR(128), logical_scope_id="recovery-fixture")
    url = f"http://127.0.0.1:{server.server_port}/v1"
    model_id = "claude-opus-5-5" if scoped else "vision"
    config = NativeEndpointConfig("recover", model_id, url, shape.value, "scope", direct=True,
                                  options={"turn_scoped_instructions": True} if scoped else {})
    context = ShapeContext(shape, "recover", model_id, base_url="https://api.anthropic.com" if scoped else url)
    codec = codec_for_shape(shape)

    def expected(request):
        encoded = codec.encode(request, context)
        payload = {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}
        if payload.get("stream") is False:
            payload.pop("stream")
        return payload

    def terminal(opened, identity):
        try:
            for _ in range(100):
                value = host.next(opened.stream_id)
                if isinstance(value, NativeComplete):
                    return replace(value.response, attempt_ids=(identity,))
                assert not isinstance(value, NativeFailure), value
            pytest.fail("native recovery fixture has no terminal")
        finally:
            host.close_stream(opened.stream_id)

    tx = None
    try:
        host.mount(config)
        oracle_host.mount(replace(config, base_url=f"http://127.0.0.1:{server.server_port}/oracle/v1"))
        left = host.prepare_left("recover", full.logical_scope_id, full.messages[:3]) if frozen else None
        source = replace(full, messages=full.messages[3:]) if frozen else full
        first = terminal(host.generate("recover", source, "first", stream=False, timeout_ms=3000,
                                       left=left, retain_recovery_binding=True), "first")
        assert seen[0] == expected(full)
        if scoped:
            assert b"transient scoped instruction" in native_bytes[0] and b"clear_at" in native_bytes[0]
        tx = host.recovery_transaction("recover", (True, False, False, False, 128, 128, 256, 2),
                                       first, allow_discarded_retry=False)
        oracle, current = full, first
        step = tx.step()
        for index in (1, 2):
            assert step[0] == RecoveryAction.SANITIZE_FRAGMENT
            safe = host.transform_recovery_step(tx.transform(step[1]))
            probe = tx.sanitized(step[1], host.recovery_fragment(safe))
            assert (probe[0], probe[2]) == (RecoveryAction.PROBE_CONTINUATION, index)
            submit = tx.budget(probe[1], True)
            permit = tx.permit(submit[1])
            oracle = continuation_request(oracle, current, max_output_tokens=256, attempt=index)
            opened = host.generate_recovery(permit, f"next-{index}", stream=False, timeout_ms=3000)
            facts = opened.recovery_projection
            assert facts is not None and facts.active_generation
            assert facts.left_count == (3 if frozen else 0)
            assert facts.right_count == len(full.messages) + 2 * index - facts.left_count
            assert facts.left == left
            current = terminal(opened, f"next-{index}")
            assert seen[-1] == expected(oracle)
            if scoped:
                # The provider owns the visibility boundary, so the prior
                # clear_at row stays in the exact cacheable wire prefix.
                assert b"transient scoped instruction" in native_bytes[-1] and b"clear_at" in native_bytes[-1]
            legacy = oracle_host.generate("recover", replace(oracle, metadata={}), f"oracle-{index}", stream=False, timeout_ms=3000)
            try:
                for _ in range(100):
                    value = oracle_host.next(legacy.stream_id)
                    if isinstance(value, NativeComplete):
                        break
                    assert not isinstance(value, NativeFailure), value
                assert isinstance(value, NativeComplete)
            finally:
                oracle_host.close_stream(legacy.stream_id)
            assert native_bytes[-1] == oracle_bytes[-1]
            step = tx.accepted(submit[1], host.recovery_fragment(current))
        assert step[0] == RecoveryAction.MERGE_SUCCESS
        result = host.transform_recovery_step(tx.transform(step[1]))
        assert result.text == "part-1part-2part-3"
        assert tx.merged(step[1], host.recovery_fragment(result))[0] == RecoveryAction.COMPLETE
        assert host.shutdown() and oracle_host.shutdown()
    finally:
        if tx is not None and tx.step()[0] not in (RecoveryAction.COMPLETE, RecoveryAction.ORIGINAL, RecoveryAction.ABORTED):
            tx.abort(tx.step()[1])
        host.close()
        oracle_host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("count_mode,catalogue", [
    (mode, catalogue) for mode in ("allowed", "over_budget", "optional_failure") for catalogue in (False, True)
] + [("cancelled", True), ("wrong_receipt", True)])
def test_native_recovery_budget_count_is_pinned_and_physically_joined(native_module, monkeypatch, tmp_path, count_mode, catalogue):
    import asyncio
    from pal.llm.contracts import collect_generation
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.native_model_service import BudgetCode, NativeRecoveryBudgetReceipt, NativeRecoveryFinished, NativeStreamReceipt, RecoveryBudgetSource
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import Settings, endpoint

    requests = []
    counts = []
    generations = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            value = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            requests.append((self.path, value))
            code = 200
            if self.path.endswith("/count_tokens"):
                counts.append(value)
                if len(counts) == 1:
                    result = {"input_tokens": 10}
                elif count_mode == "optional_failure":
                    code, result = 500, {"type":"error", "error":{"type":"overloaded_error","message":"fixture"}}
                else:
                    result = {"input_tokens": 10 if count_mode in ("allowed", "wrong_receipt") else 5000}
            else:
                generations.append(value)
                result = response_for(WireShape.ANTHROPIC_MESSAGES, "first" if len(generations)==1 else " second",
                                      len(generations)==1, len(generations))
            body = json.dumps(result).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    monkeypatch.setenv("PAL_NATIVE_RECOVERY_COUNT", "synthetic")
    def forbidden(*_, **__):
        pytest.fail("native recovery count must not use a Python provider/budget path")
    config_log = []
    real_plan = host.prepare_endpoint_plan
    def local_plan(config):
        local = replace(config, base_url=f"http://127.0.0.1:{server.server_port}/original/v1")
        config_log.append(local)
        return real_plan(local)
    monkeypatch.setattr(host, "prepare_endpoint_plan", local_plan)

    spec = endpoint("recovery", "claude-offline", provider="anthropic", wire_shape="anthropic_messages",
                    transport="http", base_url="https://api.anthropic.com", credential_ref="PAL_NATIVE_RECOVERY_COUNT",
                    context_window=2048, max_output_tokens=128, supports_streaming=False,
                    supports_response_continuation=False, thinking_levels_blob=["off"], default_thinking_level="off",
                    capabilities_blob={"prompt_cache":{"enabled":False},
                        "strategy_options":{"count_input":True},
                        "max_output_recovery":{"enabled":True,"upper_limit":128,"max_continuations":1}})
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host, native_model_auto=True, native_model_required=True,
        native_projection_bridge=NativeProjectionBridge(host,direct=True))
    settings = Settings("recovery")
    if catalogue:
        from pal.llm.native_settings import NativeRuntimeSettingsRepository
        from tests.test_native_model_settings import prepare_database
        settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "settings.sqlite"))
        settings.set_active_llm_endpoint_id("recovery")
    runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)),settings,endpoint_invoker=invoker)
    decisions = []
    try:
        bridge = invoker.native_projection_bridge
        assert bridge is not None
        original_prepare, original_left = bridge.prepare, bridge.measured_left
        def guarded_prepare(endpoint, request):
            assert "max_output_recovery_stage" not in request.metadata, "recovery may not re-materialize the native projection"
            return original_prepare(endpoint, request)
        def guarded_left(endpoint, request):
            assert "max_output_recovery_stage" not in request.metadata, "recovery may not republish L"
            return original_left(endpoint, request)
        monkeypatch.setattr(bridge,"prepare",guarded_prepare)
        monkeypatch.setattr(bridge,"measured_left",guarded_left)
        published = invoker._binding(spec)
        generation_receipts = []
        real_generate = host.generate_recovery
        def observe_generation(*args, **kwargs):
            receipt = real_generate(*args, **kwargs)
            generation_receipts.append(receipt.recovery_projection)
            return receipt
        monkeypatch.setattr(host,"generate_recovery",observe_generation)
        original_budget = runtime._budget_program
        def guarded_budget(endpoint, request, **kwargs):
            assert "max_output_recovery_stage" not in request.metadata
            return original_budget(endpoint, request, **kwargs)
        monkeypatch.setattr(runtime,"_budget_program",guarded_budget)
        real_probe = host.prepare_recovery_budget
        def swap_before_probe(command, **kwargs):
            assert config_log
            # Publish a different generation before the recovery count.
            host.mount(replace(config_log[-1], base_url=f"http://127.0.0.1:{server.server_port}/replacement/v1"))
            opened = real_probe(command, **kwargs)
            assert isinstance(opened, NativeStreamReceipt)
            return opened
        monkeypatch.setattr(host,"prepare_recovery_budget",swap_before_probe)
        real_finish = host.finish_recovery_budget
        def observe_finish(command, **kwargs):
            result = real_finish(command, **kwargs)
            decisions.append(result)
            return result
        monkeypatch.setattr(host,"finish_recovery_budget",observe_finish)
        if catalogue:
            real_advance = host.advance_recovery_program
            identities = []
            from pal.llm.native_model_service import GenerationCallCode, NativeRecoveryProposal
            from pal.llm.native_retry import retry_input
            roots = []
            calls = []
            original_terminal = host.finish_catalogue_generation
            def capture_terminal(first, *args, **kwargs):
                roots.append(first)
                calls.append(kwargs["generation_call"])
                return original_terminal(first, *args, **kwargs)
            monkeypatch.setattr(host, "finish_catalogue_generation", capture_terminal)
            def observe_advance(identity, **kwargs):
                identities.append(identity)
                if not decisions:
                    host.mount(replace(config_log[-1], base_url=f"http://127.0.0.1:{server.server_port}/replacement/v1"))
                if count_mode == "wrong_receipt" and kwargs.get("submitted") is not None:
                    assert len(roots) == 1
                    # A recognized earlier response is not the exact receipt
                    # of the just-joined recovery generation.
                    with pytest.raises(NativeModelError) as refusal:
                        real_advance(identity, **{**kwargs, "submitted": roots[0]})
                    assert "submission receipt refused" in refusal.value.failure.diagnostic
                    raise refusal.value
                result = real_advance(identity, **kwargs)
                if isinstance(result, (NativeStreamReceipt, NativeRecoveryProposal)):
                    assert len(calls) == 1
                    facts = retry_input(RuntimeError("fixture recovery outstanding"), attempt=0, limit=1, accepted=True,
                                        semantic=True, fallback=lambda: "provider_started", entropy=0)
                    assert host.generation_call((1, calls[0], facts, True, None)).code is GenerationCallCode.BUSY
                    assert host.generation_call((3, calls[0])).code is GenerationCallCode.BUSY
                    assert runtime.usage_ledger.snapshot()["request_count"] == 0
                if isinstance(result, NativeStreamReceipt):
                    with pytest.raises(NativeModelError) as early:
                        real_advance(identity, timeout_ms=3000, poll=False)
                    assert "not joined" in early.value.failure.diagnostic
                    with pytest.raises(NativeModelError) as premature_abort:
                        host.abort_recovery_program(identity)
                    assert "unjoined" in premature_abort.value.failure.diagnostic
                decisions.append(result)
                return result
            monkeypatch.setattr(host,"advance_recovery_program",observe_advance)
            monkeypatch.setattr(runtime, "_remember_usage", forbidden)
            monkeypatch.setattr(runtime, "_record_success", forbidden)
            monkeypatch.setattr(runtime.usage_ledger, "record_success", forbidden)
            for name in ("recovery_transaction", "prepare_recovery_budget", "finish_recovery_budget", "transform_recovery_step"):
                monkeypatch.setattr(host,name,forbidden)
        if count_mode == "cancelled":
            from pal.llm import runtime as runtime_module
            original_join = runtime_module.join_native_recovery_count
            def cancel_before_count_join(host, receipt, *, poll, control):
                assert control is not None
                control.cancel("fixture cancellation")
                yield from original_join(host, receipt, poll=poll, control=control)
            monkeypatch.setattr(runtime_module, "join_native_recovery_count", cancel_before_count_join)
        request = LLMRequestIR((LLMMessageIR(MessageRole.USER,(TextPartIR("question"),),message_id="question"),),(),GenerationPolicyIR(128),
                               logical_scope_id="recovery-usage")
        result = asyncio.run(collect_generation(runtime.generate(request))).response
        if catalogue:
            assert len(set(identities)) == 1
            with pytest.raises(NativeModelError):
                real_advance(identities[0], timeout_ms=3000, poll=False)
        if count_mode == "wrong_receipt":
            assert result.finish_reason.value == "error"
            assert len(generations) == 2
            assert runtime.usage_ledger.snapshot()["successful_request_count"] == 0
            return
        if count_mode == "cancelled":
            assert result.finish_reason.value == "error"
            assert len(generations) == 1
            assert len(decisions) == 1 and isinstance(decisions[0], NativeStreamReceipt)
            return
        assert len(counts)==2
        assert invoker.transport.is_current_binding(published)
        if catalogue:
            assert isinstance(decisions[0], NativeStreamReceipt)
            assert len(decisions) == (3 if count_mode == "allowed" else 2)
            settled = decisions[-1]
            assert isinstance(settled, NativeRecoveryFinished)
            assert settled.usage.code is BudgetCode.OK
            # Exactly one physical response can contribute a cache delta.
            assert settled.usage.published is (count_mode != "allowed")
            snapshot = runtime.usage_ledger.snapshot()
            assert snapshot["successful_request_count"] == 1
            assert snapshot["latest_provider_response_count"] == len(generations)
            assert snapshot["latest_input_tokens"] == result.usage.input_tokens
            assert snapshot["latest_output_tokens"] == result.usage.output_tokens
        else:
            assert len(decisions)==1
            decision = decisions[0]
            assert isinstance(decision, NativeRecoveryBudgetReceipt)
        assert all(path.startswith("/original/") for path, _ in requests)
        if count_mode == "allowed":
            if not catalogue:
                assert decision.admitted and decision.source == RecoveryBudgetSource.PROVIDER
            assert len(generation_receipts) == 1 and generation_receipts[0] is not None
            assert not generation_receipts[0].active_generation
            assert result.text=="first second" and result.finish_reason.value=="stop" and len(generations)==2
            assert "Output limit reached" in json.dumps(generations[1])
        else:
            assert result.text=="first" and result.finish_reason.value=="length"
            assert len(generations)==1
            if not catalogue:
                assert not decision.admitted
                if count_mode == "optional_failure":
                    assert decision.source == RecoveryBudgetSource.CONSERVATIVE and decision.count_failure is not None
                else:
                    assert decision.source == RecoveryBudgetSource.PROVIDER and decision.estimate==5000
    finally:
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("mode", ["explicit", "hybrid"])
@pytest.mark.parametrize("catalogue", [False, True])
def test_native_recovery_cache_receipts_use_exact_observer_message_ids(native_module, monkeypatch, tmp_path, mode, catalogue):
    import asyncio
    from pal.llm.contracts import collect_generation
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import PromptRegionIR
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import Settings, endpoint

    wires = []
    model = "gpt-6.2-sol"

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            wire = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if self.path.endswith("/input_tokens"):
                value = {"object":"response.input_tokens","input_tokens":1000}
            else:
                wires.append(wire)
                value = response_for(WireShape.OPENAI_RESPONSE, "first" if len(wires)==1 else " second", len(wires)==1,len(wires))
                value["model"] = model
            body = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type","application/json")
            self.send_header("Content-Length",str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1",0),Handler)
    thread = threading.Thread(target=server.serve_forever,daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    host.configure_secrets(tmp_path)
    monkeypatch.setenv("PAL_NATIVE_MARKER_RECOVERY","synthetic")
    real_plan=host.prepare_endpoint_plan
    monkeypatch.setattr(host,"prepare_endpoint_plan",lambda config: real_plan(replace(config,base_url=f"http://127.0.0.1:{server.server_port}/v1")))
    def forbidden(*_,**__):
        pytest.fail("native marker recovery must not invoke the Python provider transport")
    spec=endpoint("recovery-marker",model,provider="openai",wire_shape="openai_response",transport="http",
                  base_url="https://api.openai.com/v1",credential_ref="PAL_NATIVE_MARKER_RECOVERY",supports_streaming=False,
                  supports_response_continuation=False,thinking_levels_blob=["high"],default_thinking_level="high",max_output_tokens=512,
                  capabilities_blob={"prompt_cache":{"mode":mode},"max_output_recovery":{"enabled":True,"upper_limit":512,"max_continuations":1}})
    bridge=NativeProjectionBridge(host,direct=True)
    invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host,native_model_auto=True,native_model_required=True,native_projection_bridge=bridge)
    settings = Settings("recovery-marker")
    if catalogue:
        from pal.llm.native_settings import NativeRuntimeSettingsRepository
        from tests.test_native_model_settings import prepare_database
        settings = NativeRuntimeSettingsRepository(host, prepare_database(tmp_path / "settings.sqlite"))
        settings.set_active_llm_endpoint_id("recovery-marker")
    runtime=LLMRuntime(EndpointResolver(endpoints=(spec,)),settings,endpoint_invoker=invoker)
    try:
        material=[LLMMessageIR(MessageRole.SYSTEM,(TextPartIR("stable " * 600),),message_id="system",prompt_region=PromptRegionIR.STABLE_SYSTEM)]
        for index in range(8):
            material.extend((
                LLMMessageIR(MessageRole.USER,(TextPartIR(f"question-{index} " * 100),),message_id=f"u{index}",prompt_region=PromptRegionIR.SETTLED_HISTORY),
                LLMMessageIR(MessageRole.ASSISTANT,(TextPartIR(f"answer-{index} " * 100),),message_id=f"a{index}",prompt_region=PromptRegionIR.SETTLED_HISTORY),
            ))
        material.append(LLMMessageIR(MessageRole.USER,(TextPartIR("continue work"),),message_id="current",prompt_region=PromptRegionIR.ACTIVE_INPUT))
        request=LLMRequestIR(tuple(material),(),GenerationPolicyIR(512),logical_scope_id="pal:resident",
                             metadata={"turn_id":"recovery-marker-turn","llm_round_index":1})
        result=asyncio.run(collect_generation(runtime.generate(request))).response
        assert result.finish_reason.value=="stop" and result.text=="first second"
        assert len(wires)==2
        assert "Output limit reached" in json.dumps(wires[1])
        recent=invoker.prompt_cache.snapshot()["recent_attempts"]
        assert any(attempt.get("native_projection_source")=="native_retained_recovery" for attempt in recent)
    finally:
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
