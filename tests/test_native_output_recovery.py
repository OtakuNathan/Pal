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


@pytest.mark.parametrize("mode", ["disabled", "escalate", "continue", "committed"])
def test_strict_runtime_length_recovery_uses_native_transform_and_preserves_oracle_behavior(native_module, monkeypatch, tmp_path, mode):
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
    if mode!="disabled":
        caps["max_output_recovery"]={"enabled":True,"upper_limit":256 if mode=="escalate" else 128,"max_continuations":1}
    spec=endpoint("recovery","vision",transport="http",base_url=f"http://127.0.0.1:{server.server_port}/v1",
                  credential_ref="PAL_NATIVE_RECOVERY_TEST",supports_streaming=False,max_output_tokens=128,capabilities_blob=caps)
    invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden),
        native_model_host=host,native_model_auto=True,native_model_required=True,native_projection_bridge=NativeProjectionBridge(host,direct=True))
    runtime=LLMRuntime(EndpointResolver(endpoints=(spec,)),Settings("recovery"),endpoint_invoker=invoker)
    try:
        monkeypatch.setattr("pal.llm.runtime.recovery_settings",forbidden)
        monkeypatch.setattr("pal.llm.runtime.has_committed_tool_calls",forbidden)
        monkeypatch.setattr("pal.llm.runtime.safe_truncated_response",forbidden)
        monkeypatch.setattr("pal.llm.runtime.merge_responses",forbidden)
        monkeypatch.setattr("pal.llm.output_recovery.safe_truncated_message",forbidden)
        monkeypatch.setattr("pal.llm.replay_acceptance.bind_accepted_replay",forbidden)
        request=LLMRequestIR((LLMMessageIR(MessageRole.USER,(TextPartIR("question"),)),),(),GenerationPolicyIR(128))
        result = runtime._generate_response(request).response if mode=="escalate" else asyncio.run(collect_generation(runtime.generate(request))).response
        assert result.message.native_response_pin is not None
        if mode in ("disabled", "committed"):
            assert result.finish_reason.value=="length" and result.text=="first"
            assert len(seen)==1
            assert host.recovery_committed_tools(result) == (mode == "committed")
            if mode == "committed":
                assert [call.name for call in result.tool_calls] == ["fixture"]
        else:
            assert result.finish_reason.value=="stop"
            assert result.text==(" second" if mode=="escalate" else "first second")
            assert result.usage.input_tokens==23
            assert result.provider_response_count==2
            assert len(result.attempt_ids)==2
            assert len(seen)==2
            if mode=="escalate":
                assert seen[1]["max_output_tokens"]==256
            else:
                assert "Output limit reached" in json.dumps(seen[1])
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
