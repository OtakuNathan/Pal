"""Native Responses WebSocket model operation using the same subscription image."""
from dataclasses import replace
import json
import threading

import pytest
from websockets.sync.server import serve
from websockets.exceptions import ConnectionClosed

from pal.llm.ir import PromptRegionIR
from pal.llm.native_model_service import (NativeActivity, NativeCancelled, NativeComplete, NativeEndpointConfig,
    NativeFailure, NativeModelError, NativeModelHost, SubmissionExtent)
from pal.llm.shapes.openai_response import OpenAIResponseCodec
from pal.shared.json_values import thaw_json
from tests.test_chatgpt_subscription import context, request
from tests.test_chatgpt_websocket import _completed
from tests.test_native_subscription_wire import tool_reply
from tests.test_native_live_bridge import native_module  # noqa: F401


def binding(url):
    return NativeEndpointConfig("chatgpt", "account-model", url, "openai_response", "fixture",
        headers=(("Authorization", "Bearer isolated"),), direct=True, model_assembly="chatgpt_assembly",
        options={"generation_transport": "websocket", "send_include": True, "send_store": True, "send_temperature": True})


def authored_request():
    req = request()
    return replace(req, logical_scope_id="scope", messages=(
        replace(req.messages[0], prompt_region=PromptRegionIR.STABLE_SYSTEM),
        replace(req.messages[1], prompt_region=PromptRegionIR.ACTIVE_INPUT),
    ))


def portable(req):
    wire = thaw_json(OpenAIResponseCodec().encode(req, context()).payload)
    for field in ("stream", "background", "previous_response_id"):
        wire.pop(field, None)
    wire["type"] = "response.create"
    return wire


def collect(host, receipt):
    observations = []
    for _ in range(100):
        value = host.next(receipt.stream_id)
        observations.append(value)
        if isinstance(value, (NativeComplete, NativeFailure, NativeCancelled)):
            return value, observations
    pytest.fail("native WebSocket generation did not settle")


@pytest.mark.parametrize("frozen", [False, True])
@pytest.mark.parametrize("reply", ["text", "tool", "wrong_namespace", "incomplete", "disconnect"])
def test_subscription_native_socket_real_wire(native_module, frozen, reply):
    seen = []
    def handler(socket):
        assert socket.request.path == "/v1/responses"
        assert socket.request.headers["Authorization"] == "Bearer isolated"
        raw = socket.recv(timeout=4)
        seen.append((json.loads(raw), len(raw.encode())))
        if reply == "disconnect":
            socket.close(1000, "fixture"); return
        if reply == "text":
            frame = _completed()
        elif reply == "tool":
            frame = tool_reply()
        elif reply == "wrong_namespace":
            frame = tool_reply("foreign")
        else:
            frame = {"type": "response.incomplete", "response": {"status": "incomplete", "output": []}}
        payload = json.dumps(frame)
        socket.send([payload[:20], payload[20:]])
        try:
            socket.recv(timeout=4)
        except ConnectionClosed:
            pass

    with serve(handler, "127.0.0.1", 0, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        host = NativeModelHost(native_module)
        try:
            config = binding(f"http://127.0.0.1:{server.socket.getsockname()[1]}/v1")
            full = authored_request()
            req = full
            left = None
            if frozen:
                host.mount(config)
                left = host.prepare_left("chatgpt", req.logical_scope_id, req.messages[:1])
                req = replace(req, messages=req.messages[1:])
            receipt = host.generate("chatgpt", req, "response", stream=True, timeout_ms=3000, config=config, left=left)
            accepted = False
            try:
                with pytest.raises(NativeModelError):
                    host.accept_stream(receipt.stream_id)
                result, events = collect(host, receipt)
                assert len(seen) == 1 and seen[0][0] == portable(full)
                sends = [event for event in events if isinstance(event, NativeActivity) and event.wire_bytes is not None]
                assert len(sends) == 1 and sends[0].http_status is None
                assert sends[0].wire_bytes == seen[0][1] == receipt.wire_bytes
                assert not sends[0].previous_parent
                if reply in {"text", "tool"}:
                    assert isinstance(result, NativeComplete), result
                    if reply == "text":
                        assert result.response.message.text == "OK"
                    else:
                        assert result.response.message.tool_calls[0].name == "probe"
                        assert thaw_json(result.response.message.replay.payload)["output"][0]["namespace"] == "pal"
                    assert host.accept_stream(receipt.stream_id) is None
                    accepted = True
                else:
                    assert isinstance(result, NativeFailure), result
                    assert result.extent is SubmissionExtent.SUBMITTED
                    with pytest.raises(NativeModelError):
                        host.accept_stream(receipt.stream_id)
            finally:
                if not accepted:
                    host.close_stream(receipt.stream_id)
        finally:
            host.close()
            server.shutdown(); thread.join(2)


def test_subscription_socket_cancel_before_first_pull_does_not_connect(native_module):
    connections = []
    def handler(socket):
        connections.append(socket)
    with serve(handler, "127.0.0.1", 0, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        host = NativeModelHost(native_module)
        try:
            config = binding(f"ws://127.0.0.1:{server.socket.getsockname()[1]}/v1")
            receipt = host.generate("chatgpt", authored_request(), "response", stream=True, timeout_ms=3000, config=config)
            host.cancel(receipt.stream_id)
            result, _ = collect(host, receipt)
            assert isinstance(result, NativeCancelled)
            host.close_stream(receipt.stream_id)
            assert not connections
        finally:
            host.close()
            server.shutdown(); thread.join(2)


def test_subscription_socket_upgrade_rejection_is_not_submitted(native_module):
    seen = []
    def reject(socket, req):
        seen.append(req.path)
        return socket.respond(401, "fixture")
    def handler(socket):
        pytest.fail("upgrade rejection must not open a connection")
    with serve(handler, "127.0.0.1", 0, process_request=reject, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        host = NativeModelHost(native_module)
        try:
            config = binding(f"ws://127.0.0.1:{server.socket.getsockname()[1]}/v1")
            receipt = host.generate("chatgpt", authored_request(), "response", stream=True, timeout_ms=3000, config=config)
            result, events = collect(host, receipt)
            assert isinstance(result, NativeFailure) and result.http_status == 401
            assert result.extent is SubmissionExtent.NOT_SUBMITTED
            assert not any(isinstance(event, NativeActivity) and event.wire_bytes is not None for event in events)
            assert seen == ["/v1/responses"]
            host.close_stream(receipt.stream_id)
        finally:
            host.close()
            server.shutdown(); thread.join(2)


def test_subscription_socket_presentation_receipt_and_pending_cancel(native_module):
    import select
    received, release = threading.Event(), threading.Event()
    def handler(socket):
        socket.recv(timeout=4)
        received.set()
        release.wait(4)
    with serve(handler, "127.0.0.1", 0, close_timeout=.5) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
        host = NativeModelHost(native_module)
        try:
            config = binding(f"ws://127.0.0.1:{server.socket.getsockname()[1]}/v1")
            receipt = host.generate("chatgpt", authored_request(), "response", stream=True, timeout_ms=3000, config=config, poll=True)
            assert receipt.poll_fd is not None
            def take(ticket):
                assert select.select([receipt.poll_fd], [], [], 3)[0]
                value, error = host.take_presentation_poll(receipt.stream_id, ticket, "response")
                assert error is None and value is not None
                return value
            try:
                sent = take(host.begin_poll(receipt.stream_id, presentation=True))
                assert isinstance(sent, NativeActivity) and sent.http_status is None
                assert sent.wire_bytes == receipt.wire_bytes
                assert received.wait(1)
                ticket = host.begin_poll(receipt.stream_id, presentation=True)
                assert not select.select([receipt.poll_fd], [], [], .05)[0]
                host.cancel(receipt.stream_id)
                assert isinstance(take(ticket), NativeCancelled)
            finally:
                host.close_poll(receipt.stream_id)
                host.close_stream(receipt.stream_id)
        finally:
            release.set()
            host.close()
            server.shutdown(); thread.join(2)


class SocketLoopback:
    def __init__(self, *, failure_first=False, close_first=False):
        self.connections = []
        self.seen = []
        self.closed = threading.Event()
        self.failure_first = failure_first
        self.close_first = close_first
        self._lock = threading.Lock()
        def handler(socket):
            with self._lock:
                identity = len(self.connections) + 1
                self.connections.append((identity, socket.request.headers.get("Authorization")))
            try:
                while True:
                    raw = socket.recv(timeout=6)
                    with self._lock:
                        index = len(self.seen) + 1
                        self.seen.append((identity, json.loads(raw)))
                    if failure_first and index == 1:
                        socket.send(json.dumps({"type": "response.incomplete", "response": {"status": "incomplete"}}))
                    else:
                        terminal = _completed()
                        terminal["response"]["id"] = f"p{index}"
                        socket.send(json.dumps(terminal))
                    if close_first and index == 1:
                        socket.close()
                        self.closed.set()
                        return
            except ConnectionClosed:
                pass
        self.server = serve(handler, "127.0.0.1", 0, close_timeout=.5)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    @property
    def url(self):
        return f"ws://127.0.0.1:{self.server.socket.getsockname()[1]}/v1"

    def close(self):
        self.server.shutdown()
        self.thread.join(2)


def run_socket(host, config, index, timeout=3000):
    receipt = host.generate("chatgpt", authored_request(), f"r{index}", stream=True, timeout_ms=timeout, config=config)
    try:
        return collect(host, receipt)[0]
    finally:
        host.close_stream(receipt.stream_id)


@pytest.mark.parametrize("scenario", ["reuse", "failure", "peer_closed", "timeout", "generation"])
def test_subscription_socket_reuse_exact_lifetime(native_module, scenario):
    fixture = SocketLoopback(failure_first=scenario == "failure", close_first=scenario == "peer_closed")
    host = NativeModelHost(native_module)
    try:
        config = binding(fixture.url)
        first = run_socket(host, config, 1)
        assert isinstance(first, NativeFailure if scenario == "failure" else NativeComplete)
        if scenario == "peer_closed":
            assert fixture.closed.wait(2)
        if scenario == "generation":
            config = replace(config, headers=(("Authorization", "Bearer changed"),))
        second = run_socket(host, config, 2, 2000 if scenario == "timeout" else 3000)
        assert isinstance(second, NativeComplete), second
        assert [identity for identity, _ in fixture.seen] == ([1, 1] if scenario == "reuse" else [1, 2])
        if scenario == "generation":
            assert fixture.connections == [(1, "Bearer isolated"), (2, "Bearer changed")]
        assert all(body == portable(authored_request()) for _, body in fixture.seen)
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("same_timeout", [False, True])
def test_subscription_socket_concurrent_owner_and_latest_idle(native_module, same_timeout):
    fixture = SocketLoopback()
    host = NativeModelHost(native_module)
    try:
        config = binding(fixture.url)
        a = host.generate("chatgpt", authored_request(), "a", stream=True, timeout_ms=3000, config=config)
        for _ in range(6):
            event = host.next(a.stream_id)
            if isinstance(event, NativeActivity) and event.wire_bytes is not None:
                break
        else:
            pytest.fail("first socket never submitted")
        b_timeout = 3000 if same_timeout else 2000
        b = host.generate("chatgpt", authored_request(), "b", stream=True, timeout_ms=b_timeout, config=config)
        assert isinstance(collect(host, b)[0], NativeComplete)
        host.close_stream(b.stream_id)
        assert isinstance(collect(host, a)[0], NativeComplete)
        host.close_stream(a.stream_id)
        assert isinstance(run_socket(host, config, 3, b_timeout), NativeComplete)
        assert [identity for identity, _ in fixture.seen] == [1, 2, 1 if same_timeout else 2]
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("scenario", ["selected", "idle", "active", "active_new", "unmounted"])
def test_subscription_endpoint_activation_retires_only_old_carriers(native_module, scenario):
    fixture = SocketLoopback()
    host = NativeModelHost(native_module)
    try:
        config = binding(fixture.url)
        other = replace(config, endpoint_id="other")
        host.mount(config)
        if scenario != "unmounted":
            host.mount(other)
        if scenario in {"active", "active_new"}:
            first = host.generate("chatgpt", authored_request(), "first", stream=True, timeout_ms=3000, config=config)
            for _ in range(6):
                event = host.next(first.stream_id)
                if isinstance(event, NativeActivity) and event.wire_bytes is not None:
                    break
            else:
                pytest.fail("first socket never submitted")
        else:
            assert isinstance(run_socket(host, config, 1), NativeComplete)
        host.activate_endpoint("chatgpt" if scenario == "selected" else "other")
        if scenario in {"active", "active_new"}:
            if scenario == "active_new":
                assert isinstance(run_socket(host, config, 2), NativeComplete)
            assert isinstance(collect(host, first)[0], NativeComplete)
            host.close_stream(first.stream_id)
        host.activate_endpoint("chatgpt")
        assert isinstance(run_socket(host, config, 3), NativeComplete)
        expected = [1, 1] if scenario == "selected" else [1, 2, 2] if scenario == "active_new" else [1, 2]
        assert [identity for identity, _ in fixture.seen] == expected
    finally:
        host.close()
        fixture.close()


class ParentSocketLoopback:
    def __init__(self, mode="normal"):
        self.mode = mode
        self.seen = []
        self.connections = []
        self._lock = threading.Lock()
        def handler(socket):
            with self._lock:
                conn = len(self.connections) + 1
                self.connections.append(conn)
            try:
                while True:
                    raw = socket.recv(timeout=6)
                    body = json.loads(raw)
                    with self._lock:
                        index = len(self.seen) + 1
                        self.seen.append((conn, body, len(raw.encode())))
                    parent = body.get("previous_response_id")
                    if parent and mode in {"stale", "stale_twice", "unrelated", "late"}:
                        if mode == "late":
                            socket.send(json.dumps({"type": "response.created", "response": {"id": "bad", "status": "in_progress"}}))
                        code = "other_error" if mode == "unrelated" else "previous_response_not_found"
                        socket.send(json.dumps({"type": "error", "error": {"code": code}}))
                        continue
                    if mode == "stale_twice" and index == 3:
                        socket.send(json.dumps({"type": "error", "error": {"code": "previous_response_not_found"}}))
                        continue
                    terminal = tool_reply(None) if mode == "null_namespace" and index == 1 else _completed()
                    terminal["response"]["id"] = f"p{index}"
                    if mode == "no_terminal_output" and index == 1:
                        item = terminal["response"].pop("output")[0]
                        opened = {**item, "content": []}
                        for frame in (
                            {"type": "response.created", "response": {"id": "p1", "status": "in_progress"}},
                            {"type": "response.output_item.added", "output_index": 0, "item": opened},
                            {"type": "response.content_part.added", "output_index": 0, "content_index": 0,
                             "part": {"type": "output_text", "text": ""}},
                            {"type": "response.output_text.delta", "output_index": 0, "content_index": 0, "delta": "OK"},
                            {"type": "response.content_part.done", "output_index": 0, "content_index": 0,
                             "part": {"type": "output_text", "text": "OK"}},
                            {"type": "response.output_item.done", "output_index": 0, "item": item},
                        ):
                            socket.send(json.dumps(frame))
                    socket.send(json.dumps(terminal))
            except ConnectionClosed:
                pass
        self.server = serve(handler, "127.0.0.1", 0, close_timeout=.5)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True); self.thread.start()

    @property
    def url(self):
        return f"ws://127.0.0.1:{self.server.socket.getsockname()[1]}/v1"

    def close(self):
        self.server.shutdown(); self.thread.join(2)


def parent_exchange(host, config, req, identity, *, freeze=0, timeout=3000, generation_context=None):
    left = None
    if freeze:
        host.mount(config)
        left = host.prepare_left("chatgpt", req.logical_scope_id, req.messages[:freeze])
        req = replace(req, messages=req.messages[freeze:])
    receipt = host.generate("chatgpt", req, identity, stream=True, timeout_ms=timeout, config=config, left=left,
                            context=generation_context)
    try:
        result, events = collect(host, receipt)
        sent = [(event.wire_bytes, event.previous_parent) for event in events
                if isinstance(event, NativeActivity) and event.wire_bytes is not None]
        return result, sent
    finally:
        host.close_stream(receipt.stream_id)


def following(req, response):
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    return replace(req, messages=(
        req.messages[0],
        *(replace(message, prompt_region=PromptRegionIR.SETTLED_HISTORY) for message in req.messages[1:]),
        replace(response.message, prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.USER, (TextPartIR("settled after parent"),), prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.USER, (TextPartIR("next"),), prompt_region=PromptRegionIR.ACTIVE_INPUT),
    ))


@pytest.mark.parametrize("frozen", [False, True])
@pytest.mark.parametrize("mode", ["normal", "stale", "stale_twice", "unrelated", "late"])
def test_socket_parent_exact_suffix_and_first_frame_retry(native_module, frozen, mode):
    from pal.llm.response_lineage import ResponseLineage
    fixture = ParentSocketLoopback(mode)
    host = NativeModelHost(native_module)
    try:
        config = binding(fixture.url)
        first = authored_request()
        one, sent = parent_exchange(host, config, first, "r1")
        assert isinstance(one, NativeComplete), one
        assert sent == [(fixture.seen[0][2], False)]
        second = following(first, one.response)
        oracle = ResponseLineage()
        oracle.remember("scope", one.response.message.message_id, "p1", portable(first),
                        thaw_json(one.response.message.replay.payload["output"]))
        full = portable(second)
        match = oracle.match("scope", second.messages, full)
        assert match is not None
        expected = {**full, "input": full["input"][match.length:], "previous_response_id": "p1"}
        two, sent = parent_exchange(host, config, second, "r2", freeze=len(second.messages)-1 if frozen else 0)
        assert fixture.seen[1][0] == 1 and fixture.seen[1][1] == expected
        if mode in {"stale", "stale_twice"}:
            assert len(fixture.seen) == 3 and fixture.seen[2][0] == 1 and fixture.seen[2][1] == full
            assert sent == [(fixture.seen[1][2], True), (fixture.seen[2][2], False)]
        else:
            assert len(fixture.seen) == 2 and sent == [(fixture.seen[1][2], True)]
        assert isinstance(two, NativeComplete if mode in {"normal", "stale"} else NativeFailure), two
    finally:
        host.close(); fixture.close()


@pytest.mark.parametrize("changed", ["scope", "root", "tools", "input", "connection", "image", "full_mode", "no_terminal_output"])
def test_socket_parent_requires_exact_proof_and_same_connection(native_module, changed):
    from pal.llm.ir import TextPartIR
    from pal.shared.tool_protocol import ToolDefinitionIR
    fixture = ParentSocketLoopback("no_terminal_output" if changed == "no_terminal_output" else "normal")
    host = NativeModelHost(native_module)
    try:
        config = binding(fixture.url)
        if changed == "full_mode":
            config = replace(config, options={**config.options, "continuation_mode": "full"})
        if changed == "root":
            config = replace(config, options={**config.options, "instructions": True})
        first = authored_request()
        one, _ = parent_exchange(host, config, first, "r1")
        assert isinstance(one, NativeComplete), one
        second = following(first, one.response)
        if changed == "scope":
            second = replace(second, logical_scope_id="other")
        elif changed == "root":
            second = replace(second, request_instructions="new root")
        elif changed == "tools":
            second = replace(second, tools=(ToolDefinitionIR("different", "tool", {"type":"object"}),))
        elif changed == "input":
            second = replace(second, messages=(second.messages[0], replace(second.messages[1], parts=(TextPartIR("different input"),)), *second.messages[2:]))
        elif changed == "image":
            config = replace(config, headers=(("Authorization", "Bearer changed"),))
        two, sent = parent_exchange(host, config, second, "r2", timeout=2000 if changed=="connection" else 3000,
                                    freeze=len(second.messages)-1)
        assert isinstance(two, NativeComplete), two
        assert fixture.seen[1][1] == portable(second)
        assert sent == [(fixture.seen[1][2], False)]
        if changed in {"connection","image"}:
            assert fixture.seen[1][0] == 2
        else:
            assert fixture.seen[1][0] == 1
    finally:
        host.close(); fixture.close()



def test_socket_suffix_instruction_policy_matches_portable_lineage(native_module):
    from pal.llm.response_lineage import ResponseLineage
    fixture=ParentSocketLoopback()
    host=NativeModelHost(native_module)
    try:
        config=binding(fixture.url)
        config=replace(config,options={**config.options,"instructions":True,"instructions_are_suffix":True})
        first=replace(authored_request(),request_instructions="old request-local instruction")
        previous,_=parent_exchange(host,config,first,"r1")
        assert isinstance(previous,NativeComplete)
        second=replace(following(first,previous.response),request_instructions="new request-local instruction")
        oracle=ResponseLineage()
        oracle.remember("scope",previous.response.message.message_id,"p1",portable(first),
                        thaw_json(previous.response.message.replay.payload["output"]),instructions_are_suffix=True)
        full=portable(second)
        matched=oracle.match("scope",second.messages,full,instructions_are_suffix=True)
        assert matched is not None
        result,sent=parent_exchange(host,config,second,"r2",freeze=len(second.messages)-1)
        assert isinstance(result,NativeComplete),result
        assert fixture.seen[1][1]=={**full,"input":full["input"][matched.length:],"previous_response_id":"p1"}
        assert sent==[(fixture.seen[1][2],True)]
    finally:
        host.close(); fixture.close()


def test_socket_model_requires_last_response_on_the_leased_connection(native_module):
    fixture=ParentSocketLoopback()
    host=NativeModelHost(native_module)
    try:
        config=binding(fixture.url)
        first=authored_request()
        one,_=parent_exchange(host,config,first,"r1")
        assert isinstance(one,NativeComplete)
        # A different branch completes on the same physical connection.
        branch=replace(first,logical_scope_id="branch")
        two,_=parent_exchange(host,config,branch,"r2")
        assert isinstance(two,NativeComplete)
        third=following(first,one.response)
        three,sent=parent_exchange(host,config,third,"r3")
        assert isinstance(three,NativeComplete)
        assert [conn for conn,_,_ in fixture.seen]==[1,1,1]
        assert fixture.seen[2][1]==portable(third)
        assert sent==[(fixture.seen[2][2],False)]
    finally:
        host.close(); fixture.close()


def test_socket_semantic_compaction_does_not_publish_parent_on_legacy_scope(native_module):
    from pal.llm.native_model_service import NativeGenerationContext, NativeGenerationPurpose
    fixture=ParentSocketLoopback()
    host=NativeModelHost(native_module)
    try:
        config=binding(fixture.url)
        first=replace(authored_request(),logical_scope_id="")
        normal=NativeGenerationContext(legacy_scope="legacy")
        compact=NativeGenerationContext(NativeGenerationPurpose.SEMANTIC_COMPACTION,"legacy")
        one,_=parent_exchange(host,config,first,"r1",generation_context=normal)
        assert isinstance(one,NativeComplete)
        second=following(first,one.response)
        two,sent=parent_exchange(host,config,second,"r2",generation_context=compact)
        assert isinstance(two,NativeComplete) and sent==[(fixture.seen[1][2],True)]
        third=following(second,two.response)
        three,sent=parent_exchange(host,config,third,"r3",generation_context=normal)
        assert isinstance(three,NativeComplete)
        assert fixture.seen[2][1]==portable(third) and sent==[(fixture.seen[2][2],False)]
    finally:
        host.close(); fixture.close()


def test_socket_parent_rejects_semantic_match_with_changed_effective_wire(native_module):
    from pal.llm.ir import LLMMessageIR, MessageRole
    from pal.shared.tool_protocol import ToolResultIR
    fixture=ParentSocketLoopback("null_namespace")
    host=NativeModelHost(native_module)
    try:
        config=binding(fixture.url)
        first=authored_request()
        one,_=parent_exchange(host,config,first,"r1")
        assert isinstance(one,NativeComplete)
        assert thaw_json(one.response.message.replay.payload)["output"][0]["namespace"] is None
        follow=following(first,one.response)
        second=replace(follow,messages=(*follow.messages[:3],
            LLMMessageIR(MessageRole.TOOL,(ToolResultIR("c1","probe","ok"),),prompt_region=PromptRegionIR.SETTLED_HISTORY),
            *follow.messages[3:]))
        two,sent=parent_exchange(host,config,second,"r2",freeze=len(second.messages)-1)
        assert isinstance(two,NativeComplete)
        assert fixture.seen[1][1]==portable(second) and sent==[(fixture.seen[1][2],False)]
    finally:
        host.close(); fixture.close()
