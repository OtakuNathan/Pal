"""Exact endpoint-generation authority for native Anthropic heartbeat streams."""
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import select
import threading
import time

import pytest

from pal.llm.ir import WireShape, LLMMessageIR, MessageRole, PromptRegionIR, ReplayEnvelope, TextPartIR, ReasoningPartIR
from pal.llm.cache_keepalive import CacheKeepalive, KeepaliveAnchor, KeepaliveProfile
from pal.llm.shapes.base import EncodedRequest
from pal.llm.native_anthropic_evidence import NativeKeepaliveToken
from pal.llm.native_model_service import (
    FailureKind, NativeBudgetLimits, NativeComplete, NativeEndpointConfig, NativeFailure,
    NativeGenerationCacheScope, NativeKeepaliveCompleted, NativeModelError, NativeModelHost,
    SubmissionExtent,
)
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.shapes.anthropic_messages import AnthropicMessagesCodec
from pal.shared.json_values import thaw_json
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_prompt_cache_policy import _active_tool_request, _explicit_context, _request


@pytest.mark.parametrize("gateway", [False, True])
@pytest.mark.parametrize("poll", [False, True])
@pytest.mark.parametrize("source", ["contiguous", "left", "measured"])
def test_native_host_carrier_current_generation_and_first_pull(native_module, gateway, poll, source):
    host = NativeModelHost(native_module)
    if not host.supports_anthropic_keepalive_host:
        host.close()
        pytest.skip("native heartbeat host required")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append(payload)
            ping = payload["max_tokens"] in (0, 1)
            value = {"id": "ping" if ping else "response", "model": "offline", "type": "message", "role": "assistant",
                     "content": [] if ping else [{"type": "text", "text": "hello"}],
                     "usage": {"input_tokens": 12, "output_tokens": 0 if ping else 3,
                               "cache_read_input_tokens": 4000, "cache_creation_input_tokens": 0}}
            if not ping:
                value["stop_reason"] = "end_turn"
            body = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()

    def config(endpoint="endpoint", generation="1"):
        options = {"anthropic_cache_policy": {"gateway": gateway, "minimum": 1024, "threshold": 0,
            "read": .1, "anchor_write": 2., "frontier_write": 1.25},
            "anthropic_cache_binding": generation, "anthropic_keepalive": True}
        if gateway:
            options["cache_affinity"] = {"kind": "session", "profile": ""}
        return NativeEndpointConfig(endpoint, "offline", f"http://127.0.0.1:{server.server_port}/v1",
            "anthropic_messages", "native-heartbeat", direct=True, options=options)

    base = _active_tool_request(_request())
    pending = {}
    left_tokens = {}

    def remember(receipt):
        pending[receipt.stream_id] = receipt
        return receipt

    def next_item(receipt):
        if receipt.poll_fd is None:
            return host.next(receipt.stream_id)
        ticket = host.begin_poll(receipt.stream_id)
        assert select.select([receipt.poll_fd], [], [], 3)[0]
        value, error = host.take_poll(receipt.stream_id, ticket)
        assert error is None
        return value

    def join(receipt, kind):
        for _ in range(100):
            value = next_item(receipt)
            if isinstance(value, kind):
                return value
            assert not isinstance(value, NativeFailure)
        pytest.fail("native stream did not join")

    def close(receipt, *, accept=False):
        if receipt.poll_fd is not None:
            host.close_poll(receipt.stream_id)
            pending[receipt.stream_id] = replace(receipt, poll_fd=None)
        result = host.accept_stream(receipt.stream_id) if accept else host.close_stream(receipt.stream_id)
        pending.pop(receipt.stream_id)
        return result

    def generate(mount, turn, *, logical_scope="pal:resident", accept=True, request=None, claim=None):
        req = replace(base if request is None else request, logical_scope_id=logical_scope)
        options = {}
        if source == "left":
            host.mount(mount)
            key = (mount.endpoint_id, logical_scope)
            if key not in left_tokens:
                left_tokens[key] = host.prepare_left(mount.endpoint_id, logical_scope, req.messages[:2])
            left = left_tokens[key]
            req = replace(req, messages=req.messages[2:])
            options["left"] = left
        elif source == "measured":
            host.mount(mount)
            limits = NativeBudgetLimits(32768, 0, 128, 0, 0, 0, False, False, False)
            measured = host.measure_budget(mount.endpoint_id, "", "", req, limits=limits, retain_generate=True)
            assert measured.generation_input.source() is req
            options["generation_input"] = measured.generation_input
        receipt = remember(host.generate(mount.endpoint_id, req, f"response-{turn}",
            stream=False, timeout_ms=3000, config=mount, poll=poll,
            cache_scope=NativeGenerationCacheScope(turn, turn, True, claim), **options))
        assert receipt.anthropic is not None
        # A stream id alone is not a published capability.
        with pytest.raises(NativeModelError) as refused:
            host.prepare_keepalive(mount.endpoint_id, NativeKeepaliveToken(receipt.stream_id), timeout_ms=1000)
        assert refused.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        join(receipt, NativeComplete)
        return close(receipt, accept=True) if accept else receipt

    def heartbeat(endpoint, token):
        receipt = remember(host.prepare_keepalive(endpoint, token, timeout_ms=3000, poll=poll))
        value = join(receipt, NativeKeepaliveCompleted)
        assert value.evidence.usage.cached_input_tokens == 4000
        assert value.evidence.usage.output_tokens == 0
        assert value.evidence.usage.final
        close(receipt)

    def refuse(endpoint, token):
        before = len(seen)
        with pytest.raises(NativeModelError) as failure:
            host.prepare_keepalive(endpoint, token, timeout_ms=1000, poll=poll)
        assert failure.value.failure.kind is FailureKind.CLOSED
        assert failure.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert len(seen) == before

    def refuse_pull(receipt):
        before = len(seen)
        for _ in range(2):
            value = next_item(receipt)
            assert isinstance(value, NativeFailure) and value.kind is FailureKind.CLOSED
            assert value.extent is SubmissionExtent.NOT_SUBMITTED
        close(receipt)
        assert len(seen) == before

    try:
        old = config()
        first = generate(old, "turn")
        assert first is not None and first.keepalive_available and first.keepalive_token
        token = first.keepalive_token
        assert host.retire_cache_turn("turn") == 1
        refuse("other", token)
        ctx = _explicit_context(WireShape.ANTHROPIC_MESSAGES, "endpoint", "offline",
            provider_id="OpenRouter" if gateway else "Anthropic",
            base_url="https://openrouter.ai/api" if gateway else "https://api.anthropic.com",
            capabilities={"prompt_cache": {"mode": "explicit"}})
        codec, oracle = AnthropicMessagesCodec(), PromptCacheCoordinator(rolling_net_threshold_tokens=0)
        authored = replace(base, metadata={"turn_id": "turn"})
        raw = codec.encode(authored, ctx)
        encoded = oracle.inject(raw, oracle.plan(authored, ctx, raw))
        ping = codec.prepare_keepalive(encoded, ctx)
        assert ping is not None
        expected = {**thaw_json(ping.payload), **thaw_json(ping.extra_body)}
        heartbeat(old.endpoint_id, token)
        assert seen[-1] == expected
        host.mount(old)  # exact mount is idempotent
        heartbeat(old.endpoint_id, token)
        assert seen[-1] == expected and host.retire_cache_turn("turn") == 0

        # A nonresident request is not a new resident capture.
        side = generate(old, "side", logical_scope="pal:btw")
        assert side is not None and not side.keepalive_available
        heartbeat(old.endpoint_id, token)

        if host.supports_anthropic_compact_claim:
            def portable_wire(request, turn):
                authored = replace(request, metadata={"turn_id": turn})
                raw = codec.encode(authored, ctx)
                co = PromptCacheCoordinator(rolling_net_threshold_tokens=0)
                encoded = co.inject(raw, co.plan(authored, ctx, raw))
                return {**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)}

            def portable_proof(old_wire, new_wire):
                policy = CacheKeepalive()
                policy.anchor = KeepaliveAnchor("e", "endpoint", "b", "s", 1, "t",
                    EncodedRequest(old_wire, ()), KeepaliveProfile(.1, 2., 5., 3600, 1, 2.),
                    4000, 0, time.monotonic() + 3600, renewals=1, compact_claimed=True)
                return policy.prove_compact("e", "b", EncodedRequest(new_wire, ()))

            before = len(seen)
            with pytest.raises(NativeModelError) as unrelated_claim:
                generate(old, "side-claim", logical_scope="pal:btw", claim=token)
            assert unrelated_claim.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
            assert len(seen) == before
            compact = replace(base, messages=(*base.messages[:-1], replace(base.messages[-1], parts=(TextPartIR("compact suffix"),))),
                              policy=replace(base.policy, max_output_tokens=256))
            expected_compact = portable_wire(compact, "compact")
            assert portable_proof(portable_wire(base, "turn"), expected_compact)
            prepared = remember(host.prepare_keepalive(old.endpoint_id, token, timeout_ms=3000, poll=poll))
            settled = generate(old, "compact", request=compact, claim=token)
            assert settled is not None and settled.keepalive_token and settled.keepalive_token != token
            assert len(seen) == before + 1 and seen[-1] == expected_compact
            refuse_pull(prepared)
            refuse(old.endpoint_id, token)
            with pytest.raises(NativeModelError) as stale_claim:
                generate(old, "stale-claim", request=compact, claim=token)
            assert stale_claim.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
            token = settled.keepalive_token
            # Content within the marked prefix must refuse before any HTTP.
            changed = replace(compact, messages=(*compact.messages[:2],
                replace(compact.messages[2], parts=(TextPartIR("different " * 900),)), *compact.messages[3:]))
            assert not portable_proof(expected_compact, portable_wire(changed, "changed"))
            before = len(seen)
            prepared = remember(host.prepare_keepalive(old.endpoint_id, token, timeout_ms=3000, poll=poll))
            with pytest.raises(NativeModelError) as changed_claim:
                generate(old, "changed", request=changed, claim=token)
            assert changed_claim.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
            assert len(seen) == before
            refuse_pull(prepared)
            refuse(old.endpoint_id, token)

            # Raw controls in replay can be earlier than the last selected
            # boundary. Their annotation-only change requires the cold proof.
            def replay(annotation, final="1h"):
                return LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("old answer"), ReasoningPartIR("thought")),
                    message_id="replay", prompt_region=PromptRegionIR.ACTIVE_DYNAMIC,
                    replay=ReplayEnvelope(WireShape.ANTHROPIC_MESSAGES, "endpoint", "offline", {"content": [
                        {"type": "text", "text": "old answer", "cache_control": {"type": "ephemeral", "ttl": annotation}},
                        {"type": "thinking", "thinking": "thought", "signature": "sig",
                         "cache_control": {"type": "ephemeral", "ttl": final}}]}))
            original = replace(base, messages=(*base.messages, replay("5m")))
            updated = replace(base, messages=(*base.messages, replay("1h")))
            old_wire = portable_wire(original, "replay")
            new_wire = portable_wire(updated, "replay-compact")
            assert portable_proof(old_wire, new_wire)
            raw = generate(old, "replay", request=original)
            assert raw and raw.keepalive_token and seen[-1] == old_wire
            accepted = generate(old, "replay-compact", request=updated, claim=raw.keepalive_token)
            assert accepted and accepted.keepalive_token and seen[-1] == new_wire
            refuse(old.endpoint_id, raw.keepalive_token)
            token = accepted.keepalive_token
            different_ttl = replace(base, messages=(*base.messages, replay("1h", "5m")))
            assert not portable_proof(new_wire, portable_wire(different_ttl, "replay-ttl"))
            before = len(seen)
            with pytest.raises(NativeModelError) as ttl_claim:
                generate(old, "replay-ttl", request=different_ttl, claim=token)
            assert ttl_claim.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
            assert len(seen) == before
            refuse(old.endpoint_id, token)
            renewed = generate(old, "after-refusal")
            assert renewed and renewed.keepalive_token
            token = renewed.keepalive_token

        prepared = remember(host.prepare_keepalive(old.endpoint_id, token, timeout_ms=3000, poll=poll))
        host.drop_keepalive(token)
        refuse_pull(prepared)
        refuse(old.endpoint_id, token)

        latest = generate(old, "latest")
        assert latest is not None and latest.keepalive_token and latest.keepalive_token != token
        new_token = latest.keepalive_token
        host.drop_keepalive(token)  # stale cleanup cannot touch the new carrier
        heartbeat(old.endpoint_id, new_token)
        prepared = remember(host.prepare_keepalive(old.endpoint_id, new_token, timeout_ms=3000, poll=poll))
        replacement = config(generation="2")
        host.mount(replacement)
        refuse_pull(prepared)
        refuse(old.endpoint_id, new_token)

        # A joined result from the replaced SO may settle its economic
        # ticket, but must not publish a capability for the new image.
        stale = generate(replacement, "stale", accept=False)
        host.mount(config(generation="3"))
        settled = close(stale, accept=True)
        assert settled is not None and not settled.keepalive_available and settled.keepalive_token is None

        # A different endpoint's later capture displaces the resident's
        # earlier carrier, even while both endpoint images are mounted.
        current = generate(config(generation="3"), "current")
        assert current is not None and current.keepalive_token
        delayed = generate(config(generation="3"), "delayed", accept=False)
        refuse(old.endpoint_id, current.keepalive_token)
        other = config("other", "1")
        winner = generate(other, "winner")
        assert winner is not None and winner.keepalive_token
        late = close(delayed, accept=True)
        assert late is not None and late.observation is not None
        assert not late.keepalive_available and late.keepalive_token is None
        heartbeat(other.endpoint_id, winner.keepalive_token)
        cross = generate(config(generation="3"), "cross")
        assert cross is not None and cross.keepalive_token
        refuse(other.endpoint_id, winner.keepalive_token)
        winner2 = generate(other, "winner2")
        assert winner2 is not None and winner2.keepalive_token
        refuse(old.endpoint_id, cross.keepalive_token)

        prepared = remember(host.prepare_keepalive(other.endpoint_id, winner2.keepalive_token, timeout_ms=3000, poll=poll))
        host.retire(other.endpoint_id)
        refuse_pull(prepared)
        refuse(other.endpoint_id, winner2.keepalive_token)
        final = generate(config(generation="3"), "shutdown")
        assert final is not None and final.keepalive_token
        assert host.shutdown()  # live carrier pin is retired by shutdown
    finally:
        for receipt in list(pending.values()):
            close(receipt)
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
