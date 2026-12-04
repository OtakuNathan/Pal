"""Production endpoint acceptance owns the native Anthropic economic commit."""
import asyncio
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import LLMUsageIR, NativeHistoryProjection, NativeProjectedMessages
from pal.llm.native_model_invocation import NativeProjectionBridge, NativePull
from pal.llm.native_model_service import NativeModelHost
from pal.llm.prompt_cache import PromptCacheCoordinator
from pal.llm.shapes.anthropic_messages import AnthropicMessagesCodec
from pal.llm.transport import DirectEndpointTransport, LLMTransportError
from pal.shared.json_values import thaw_json
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_prompt_cache_policy import _request, _active_tool_request, _extend_active_tool_request


@pytest.mark.parametrize("threshold", [0, 4096])
@pytest.mark.parametrize("poll", [False, True])
@pytest.mark.parametrize("retained", [False, True])
@pytest.mark.parametrize("gateway", [False, True])
def test_native_economic_route_accepted_attempts(native_module, monkeypatch, gateway, retained, poll, threshold):
    host = NativeModelHost(native_module)
    if not (host.supports_anthropic_acceptance and host.supports_anthropic_wire_diagnostics):
        host.close()
        pytest.skip("native economic acceptance image required")
    seen, attempts = [], []
    action = "success"
    model = "anthropic/claude-offline" if gateway else "claude-offline"

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            value = {"id": "reply", "model": model, "type": "message", "role": "assistant",
                     "content": [{"type": "text", "text": "ok"}], "stop_reason": "end_turn",
                     "usage": {"input_tokens": 30, "output_tokens": 3}}
            if action == "failed":
                value = {"type": "error", "error": {"type": "overloaded_error", "message": "fixture"}}
            if self.path.endswith("/count_tokens"):
                value = {"input_tokens": 41}
            body = json.dumps(value).encode()
            self.send_response(400 if action == "failed" else 200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()

    def sink(attempt):
        attempts.append(attempt)
        if action == "sink_error":
            raise ValueError("receipt rejected by observer")
        return action != "reject"

    try:
        ep = endpoint("fixture", model, provider="openrouter" if gateway else "anthropic",
                      transport="http", wire_shape="anthropic_messages",
                      base_url="https://openrouter.ai/api/v1" if gateway else "https://api.anthropic.com/v1",
                      capabilities_blob={"prompt_cache": {"mode": "explicit", "minimum_tokens": 1024}},
                      supports_response_continuation=False, supports_streaming=False)
        coordinator = PromptCacheCoordinator(rolling_net_threshold_tokens=threshold)
        invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
            native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True),
            native_model_auto=False, attempt_sink=sink, prompt_cache=coordinator)
        ctx = invoker._binding(ep).context
        prepare = host.prepare_endpoint_plan
        monkeypatch.setattr(host, "prepare_endpoint_plan", lambda config: prepare(
            replace(config, base_url=f"http://127.0.0.1:{server.server_port}/v1")))
        base = replace(_request(), metadata={"turn_id": "turn"})
        active = _active_tool_request(base)
        extended = _extend_active_tool_request(active, suffix="two")
        sequence = [("reject", base), ("failed", base), ("sink_error", base), ("abandoned", base),
                    ("success", base), ("success", base), ("reject", active),
                    ("success", extended), ("success", extended)]
        if host.supports_anthropic_scope_retirement:
            # Same economics, new profile generation. Only the cold mount
            # binding changes; the new Book starts without prior credit.
            sequence.append(("success", replace(extended, metadata={**extended.metadata,
                "cache_policy_selection": {"mode": "explicit", "minimum_tokens": 1024, "generation": "2"}})))
        oracle, codec = PromptCacheCoordinator(rolling_net_threshold_tokens=threshold), AnthropicMessagesCodec()
        expected, diagnostics, plans, snapshots, credit_sequences = [], [], [], [], []
        last_credit = {}
        for index, (outcome, req) in enumerate(sequence):
            from pal.llm.cache_policy import request_cache_context
            selected_context = request_cache_context(ctx, req.metadata)
            raw = codec.encode(req, selected_context)
            request_id = f"oracle-{index}"
            plan, encoded, diag = oracle.prepare_attempt(req, selected_context, raw, request_id)
            oracle.submit_attempt(plan, request_id=request_id, diagnostics=diag)
            expected.append({**thaw_json(encoded.payload), **thaw_json(encoded.extra_body)})
            diagnostics.append(diag)
            plans.append(plan)
            if outcome == "success":
                oracle.record_success(plan, LLMUsageIR(reported=True),
                    applied_cache_breakpoint_message_ids=encoded.applied_cache_breakpoint_message_ids)
                last_credit[plan.scope_key] = plan.plan_sequence
            snapshots.append(oracle.snapshot())
            credit_sequences.append(last_credit.get(plan.scope_key, 0))

        def forbidden(*args, **kwargs):
            pytest.fail("native economics may not replan or encode the prompt in Python")

        selected = None
        if retained:
            from pal.memory.native_turn_storage import native_turn_table_factory
            from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
            store = L1TurnStore((L1TurnIR("settled", base.messages[1:2], L1TurnState.SETTLED),),
                                table_factory=native_turn_table_factory(native_module))
            selected = store.select_native_history("")
            assert selected is not None
            def project(req):
                view = NativeProjectedMessages(req.messages[:1], selected.batches, req.messages[2:], forbidden)
                return replace(req, messages=view, native_history_projection=NativeHistoryProjection(1, selected.batches, view))
            sequence = [(outcome, project(req)) for outcome, req in sequence]

        monkeypatch.setattr(AnthropicMessagesCodec, "encode", forbidden)
        monkeypatch.setattr("pal.llm.prompt_cache._record_track_success", forbidden)
        for name in ("plan", "inject"):
            monkeypatch.setattr(coordinator, name, forbidden)

        async def consume(req, abandon):
            iterator = invoker._iterate(ep, req, stream=False, timeout_seconds=4, poll_native=poll)
            terminal = None
            try:
                for update in iterator:
                    if isinstance(update, NativePull):
                        await update.execute()
                        continue
                    terminal = update.response
                    if abandon and terminal.message.text == "ok":
                        break
            finally:
                iterator.close()
            assert terminal is not None
            return terminal

        def invoke(req):
            if not poll and action != "abandoned":
                return invoker.invoke(ep, req, stream=False, timeout_seconds=4)[0]
            return asyncio.run(consume(req, action == "abandoned"))

        for index, ((action, req), want) in enumerate(zip(sequence, expected, strict=True)):
            if action == "failed":
                with pytest.raises(LLMTransportError):
                    invoke(req)
            elif action == "sink_error":
                with pytest.raises(ValueError, match="receipt rejected"):
                    invoke(req)
            else:
                assert invoke(req).message.text == "ok"
            assert seen[-1] == want
            snapshot = coordinator.snapshot()
            facts = snapshot["recent_attempts"][-1]
            if host.supports_anthropic_ledger_observation:
                expected_snapshot = snapshots[index]
                for key in ("submitted_checkpoint", "submitted_prefix_tokens", "candidate_checkpoint",
                            "candidate_delta_tokens", "accumulated_reprocessed_tokens", "projected_reprocessed_tokens", "estimated_net_tokens"):
                    assert snapshot[key] == expected_snapshot[key], (index, key)
                for track in ("anchor", "frontier"):
                    actual_track, expected_track = snapshot[track], expected_snapshot[track]
                    assert {k:v for k,v in actual_track.items() if k != "submitted_at"} == {
                        k:v for k,v in expected_track.items() if k != "submitted_at"}
                    assert bool(actual_track["submitted_at"]) == bool(expected_track["submitted_at"])
                ledger = snapshot["native_economic_observation"]
                assert ledger["state"] == ("credited" if action == "success" else "prepared")
                assert ledger["last_success"] == credit_sequences[index]
                assert not ledger["turn_closed"]
                stats = coordinator._stats[plans[index].scope_key]
                assert not stats.anchor.submitted_message_id and not stats.frontier.submitted_message_id
                assert not stats.anchor.accumulated_reprocessed_tokens and not stats.frontier.accumulated_reprocessed_tokens
            assert facts["plan_decision"] == plans[index].decision
            assert facts["estimated_prefix_tokens"] == plans[index].estimated_prefix_tokens
            for key in ("components", "parameters_hash", "change_reason", "prefix_preserved",
                        "first_different_item", "first_different_component", "dynamic_unchanged",
                        "applied_marker_paths", "session_key_hash"):
                assert facts.get(key) == diagnostics[index].get(key), key
            if retained:
                assert not req.messages.materialized and not selected.records[0].materialized
            if index == 4 and not gateway:
                from pal.llm.native_model_service import NativeAuxKind, NativeCounted
                from pal.llm.native_model_invocation import _native_config
                policy = coordinator.anthropic_policy(ctx)
                mount = _native_config(host, invoker._binding(ep), req, anthropic_policy=policy)
                program = invoker.native_auxiliary_program(ep, req, kind=NativeAuxKind.COUNT, poll_native=False)
                with pytest.raises(StopIteration) as counted:
                    next(program)
                assert isinstance(counted.value.value, NativeCounted) and counted.value.value.input_tokens == 41
                assert _native_config(host, invoker._binding(ep), req, anthropic_policy=policy) is mount
                assert "cache_control" not in json.dumps(seen[-1])
        assert len(attempts) == len(sequence)
        if host.supports_anthropic_ledger_observation:
            if threshold:
                assert any(item["accumulated_reprocessed_tokens"] > 0 for item in snapshots)
            # Leave an accepted physical response at the endpoint yield,
            # then complete a newer attempt in the very same book. Resuming
            # the old generator may close it but must not overwrite the
            # winner's immutable observation.
            from pal.llm.ir import MessageState
            latest = sequence[-1][1]
            older = invoker._iterate(ep, latest, stream=False, timeout_seconds=4)
            try:
                for update in older:
                    if update.response.message.state is MessageState.COMPLETE:
                        older_id = update.response.attempt_ids[0]
                        break
                else:
                    pytest.fail("missing physical join")
                assert invoker.invoke(ep, latest, stream=False, timeout_seconds=4)[0].message.text == "ok"
                winner = coordinator.snapshot()
                assert winner["native_economic_observation"]["state"] == "credited"
                list(older)
                after = coordinator.snapshot()
                old_attempt = next(item for item in after["recent_attempts"] if item["attempt_id"] == older_id)
                assert old_attempt["native_economic_settlement"] == "stale"
                for key in ("native_economic_observation", "anchor", "frontier",
                            "submitted_prefix_tokens", "accumulated_reprocessed_tokens"):
                    assert after[key] == winner[key]
            finally:
                older.close()
            assert len(attempts) == len(sequence) + 2
        if host.supports_anthropic_scope_retirement:
            from pal.llm.runtime import EndpointResolver, LLMRuntime
            from tests.test_model_switch import Settings
            runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("fixture"), endpoint_invoker=invoker)
            runtime.end_prompt_cache_turn("turn")
            if host.supports_anthropic_ledger_observation:
                assert coordinator.snapshot()["native_economic_observation"]["turn_closed"]
            assert host.retire_cache_turn("turn") == 0
            before = len(seen)
            with pytest.raises(LLMTransportError):
                invoker.invoke(ep, base, stream=False, timeout_seconds=4)
            assert len(seen) == before
        assert host.shutdown()
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


def test_retire_turn_fences_replaced_images_and_preserves_other_scopes(native_module):
    from pal.llm.native_model_service import (
        FailureKind, NativeComplete, NativeEndpointConfig, NativeFailure, NativeGenerationCacheScope,
        NativeModelError, SubmissionExtent,
    )

    host = NativeModelHost(native_module)
    if not host.supports_anthropic_scope_retirement:
        host.close()
        pytest.skip("native cache scope retirement image required")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            seen.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            body = json.dumps({"id": "reply", "model": "claude-offline", "type": "message", "role": "assistant",
                "content": [{"type": "text", "text": "ok"}], "stop_reason": "end_turn",
                "usage": {"input_tokens": 30, "output_tokens": 3}}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()

    def config(endpoint_id, generation):
        return NativeEndpointConfig(endpoint_id, "claude-offline", f"http://127.0.0.1:{server.server_port}/v1",
            "anthropic_messages", "retirement-fixture", direct=True, options={
                "anthropic_cache_policy": {"gateway": False, "minimum": 1024, "threshold": 0,
                    "read": .1, "anchor_write": 2., "frontier_write": 1.25},
                "anthropic_cache_binding": generation,
            })

    base = _active_tool_request(_request())
    pending = set()

    def generate(mount, turn, logical_scope="one", *, accept=True):
        result = host.generate(mount.endpoint_id, replace(base, logical_scope_id=logical_scope), "result",
            stream=False, timeout_ms=3000, config=mount, cache_scope=NativeGenerationCacheScope(turn, turn))
        pending.add(result.stream_id)
        for _ in range(100):
            update = host.next(result.stream_id)
            assert not isinstance(update, NativeFailure)
            if isinstance(update, NativeComplete):
                break
        else:
            pytest.fail("native cache generation did not join")
        if accept:
            settlement = host.accept_stream(result.stream_id)
            if host.supports_anthropic_ledger_observation:
                assert settlement is not None and settlement.matches(result.anthropic)
                assert settlement.kind.name == "CREDITED" and settlement.observation is not None
                assert settlement.observation.last_success == result.anthropic.sequence
            pending.remove(result.stream_id)
        assert result.anthropic is not None
        return result

    try:
        old, new, other = config("a", "1"), config("a", "2"), config("b", "1")
        if host.supports_anthropic_ledger_observation:
            superseded = generate(old, "superseded", accept=False)
            winner = generate(old, "superseded")
            assert winner.anthropic.sequence == superseded.anthropic.sequence + 1
            settlement = host.accept_stream(superseded.stream_id)
            assert settlement is not None and settlement.matches(superseded.anthropic)
            assert settlement.kind.name == "STALE" and settlement.observation is None
            pending.remove(superseded.stream_id)
            assert host.retire_cache_turn("superseded") == 1
        first = generate(old, "closing", accept=False)
        other_old_scope = generate(old, "closing", "two")
        assert other_old_scope.anthropic.sequence == 1
        assert generate(old, "closing", "two").anthropic.sequence == 2
        # Changing only the policy generation must create a new economic
        # owner, even though all configured prices and upload bytes agree.
        fresh = generate(new, "closing", "two")
        assert fresh.anthropic.sequence == 1
        assert fresh.anthropic.anchor.submitted is None
        assert fresh.anthropic.frontier.submitted is None
        generate(other, "closing")
        surviving = generate(new, "stays")
        assert surviving.anthropic.sequence == 1
        assert host.retire_cache_turn("closing") == 4
        assert host.retire_cache_turn("closing") == 0
        # The original service was replaced but its joined stream is still
        # pinned. Acceptance is explicitly refused; normal close still joins.
        with pytest.raises(NativeModelError) as refused:
            host.accept_stream(first.stream_id)
        assert refused.value.failure.kind is FailureKind.CLOSED
        host.close_stream(first.stream_id)
        pending.remove(first.stream_id)
        before = len(seen)
        for mount in (old, new, other, config("not-mounted", "3")):
            with pytest.raises(NativeModelError) as failure:
                host.generate(mount.endpoint_id, base, "refused", stream=False, timeout_ms=3000, config=mount,
                              cache_scope=NativeGenerationCacheScope("closing", "closing"))
            assert failure.value.failure.kind is FailureKind.CLOSED
            assert failure.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert len(seen) == before
        later = generate(new, "stays")
        assert later.anthropic.sequence == 2
        assert later.anthropic.incarnation == surviving.anthropic.incarnation
        assert host.retire_cache_turn("stays") == 1
        assert host.shutdown()
    finally:
        for stream in pending:
            host.close_stream(stream)
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)
