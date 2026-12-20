"""Messages image's scoped instruction and effort wire contract."""
from __future__ import annotations

from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading

import pytest

from pal.llm.cache_capabilities import ANTHROPIC_CLEAR_AT_BETA, ANTHROPIC_EFFORT_UPDATE_BETA
from pal.llm.ir import (
    GenerationPolicyIR, InstructionScopeIR, LLMMessageIR, LLMRequestIR,
    MessageRole, PromptRegionIR, TextPartIR, ThinkingLevel, WireShape,
)
from pal.llm.native_model_invocation import NativeRouteAdmission, NativeRouteReason
from pal.llm.native_model_service import NativeEndpointConfig, NativeFailure, NativeModelError, NativeModelHost, SubmissionExtent
from pal.llm.shapes import codec_for_shape
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


MODEL = "claude-opus-5-5"
ENDPOINT = "anthropic-scope"


def messages():
    return (
        LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("stable root"),), message_id="s", prompt_region=PromptRegionIR.STABLE_SYSTEM),
        LLMMessageIR(MessageRole.USER, (TextPartIR("first question"),), message_id="u1", prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("first instruction"),), message_id="d1", prompt_region=PromptRegionIR.SETTLED_HISTORY,
                     instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE),
        LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("first answer"),), message_id="a1", prompt_region=PromptRegionIR.SETTLED_HISTORY),
        LLMMessageIR(MessageRole.USER, (TextPartIR("second question"),), message_id="u2", prompt_region=PromptRegionIR.SETTLED_HISTORY,
                     metadata={"pal_effort_update": {"endpoint_id": ENDPOINT, "model_id": MODEL,
                                                    "wire_shape": "anthropic_messages", "effort": "high"}}),
        LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("next instruction"),), message_id="d2", prompt_region=PromptRegionIR.SETTLED_HISTORY,
                     instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE),
    )


def request():
    return LLMRequestIR(messages(), (), GenerationPolicyIR(2048, .2, ThinkingLevel.HIGH), logical_scope_id="scope")


def binding():
    return DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(
        endpoint(ENDPOINT, MODEL, provider="test", transport="http", wire_shape="anthropic_messages",
                 base_url="https://api.anthropic.com", capabilities_blob={"prompt_cache": {"enabled": False}},
                 thinking_levels_blob=["low", "high"], default_thinking_level="high",
                 supports_response_continuation=False))


@pytest.mark.parametrize("split", [None, 2, 3, 5])
def test_anthropic_scoped_and_effort_wire_parity(native_module, split):
    if native_module.__dict__.get("MODEL_ANTHROPIC_SCOPE_ENABLED") != 1:
        pytest.skip("native scoped Messages image required")
    expected_binding = binding()
    authored = request()
    assert NativeRouteAdmission.select(expected_binding, authored, shape_policy=True) != NativeRouteReason.DIRECT
    assert NativeRouteAdmission.select(expected_binding, authored, shape_policy=True, anthropic_scope=True) == NativeRouteReason.DIRECT
    expected = codec_for_shape(WireShape.ANTHROPIC_MESSAGES).encode(authored, expected_binding.context).payload
    assert expected["messages"][1]["clear_at"] == "next_user_message"
    assert expected["messages"][3]["output_config"] == {"effort": "high"}
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_): pass

        def do_POST(self):
            seen.append((json.loads(self.rfile.read(int(self.headers["Content-Length"]))), self.headers.get("anthropic-beta")))
            body = b'{"error":{"message":"offline fixture"}}'
            self.send_response(400)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        config = NativeEndpointConfig(ENDPOINT, MODEL, f"http://127.0.0.1:{server.server_port}/v1",
                                      "anthropic_messages", "offline", (("Anthropic-Beta", ANTHROPIC_CLEAR_AT_BETA),) if split else (), options={
                                          "turn_scoped_instructions": True, "effort_updates": True, "always_adaptive": True,
                                          "thinking_levels": ["low", "high"],
                                      })
        host.mount(config)
        left = None
        native_request = authored
        if split:
            # The mutable last user message is still the predecessor of a
            # right-side scoped instruction; the sealed prefix is not decoded.
            left = host.prepare_left(ENDPOINT, "scope", authored.messages[:split])
            native_request = replace(authored, messages=authored.messages[split:])
        receipt = host.generate(ENDPOINT, native_request, "result", stream=False, timeout_ms=3000, left=left)
        try:
            for _ in range(20):
                value = host.next(receipt.stream_id)
                if isinstance(value, NativeFailure):
                    break
            else:
                pytest.fail("offline HTTP request did not join")
            assert seen == [(expected, f"{ANTHROPIC_CLEAR_AT_BETA},{ANTHROPIC_EFFORT_UPDATE_BETA}")]
        finally:
            host.close_stream(receipt.stream_id)
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("case", ["head", "after_assistant", "unsupported_scope", "unsupported_effort"])
def test_anthropic_invalid_scope_refuses_before_submission(native_module, case):
    if native_module.__dict__.get("MODEL_ANTHROPIC_SCOPE_ENABLED") != 1:
        pytest.skip("native scoped Messages image required")
    authored = request()
    config = NativeEndpointConfig(ENDPOINT, MODEL, "http://127.0.0.1:1/v1", "anthropic_messages", "offline", (),
                                  options={"turn_scoped_instructions": case != "unsupported_scope",
                                           "effort_updates": case != "unsupported_effort",
                                           "thinking_levels": ["low", "high"]})
    if case == "head":
        authored = replace(authored, messages=(authored.messages[2],))
    elif case == "after_assistant":
        authored = replace(authored, messages=(authored.messages[1], authored.messages[3], authored.messages[2]))
    host = NativeModelHost(native_module)
    try:
        with pytest.raises(NativeModelError) as error:
            host.generate(ENDPOINT, authored, "refused", stream=False, timeout_ms=1000, config=config)
        assert error.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
    finally:
        host.close()


def test_scoped_history_fact_stays_in_native_projection(native_module):
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
    from pal.llm.ir import NativeHistoryProjection, NativeProjectedMessages

    if native_module.__dict__.get("HISTORY_SCOPED_PROJECTION_ENABLED") != 1:
        pytest.skip("native scoped projection facts required")
    store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
    # No subsequent user message has expired the retained scoped instruction.
    store.append(L1TurnIR("settled", messages()[1:4], L1TurnState.SETTLED))
    ordinary = store.select_native_history("")
    selected = store.select_native_history("", preserve_scoped=True)
    assert ordinary is not None and ordinary.series is not None
    assert not ordinary.series.facts.scoped_instruction
    assert ordinary.batches[0].message_ids == ("u1", "a1")
    assert selected is not None and selected.series is not None
    assert selected.batches[0].message_ids == ("u1", "d1", "a1")
    assert store.select_native_history("") is ordinary
    assert store.select_native_history("", preserve_scoped=True) is selected
    assert selected.projected_left() == messages()[1:4]
    assert selected.series.facts.scoped_instruction
    assert any(batch.facts.scoped_instruction for batch in selected.batches)
    right = (replace(messages()[4], prompt_region=PromptRegionIR.ACTIVE_INPUT),)
    view = NativeProjectedMessages((), selected.batches, right,
                                   lambda: pytest.fail("native scope facts materialized settled history"), selected.series)
    projection = NativeHistoryProjection(0, selected.batches, view)
    req = LLMRequestIR(view, (), GenerationPolicyIR(128, thinking_level=ThinkingLevel.HIGH),
                       logical_scope_id="scope", native_history_projection=projection)
    assert NativeRouteAdmission.select(binding(), req, shape_policy=True, anthropic_scope=True) is NativeRouteReason.DIRECT
    other = DirectEndpointTransport(credential_resolver=lambda _: "offline").bind(
        endpoint("other", "local", provider="test", transport="http", wire_shape="openai_completion",
                 base_url="http://127.0.0.1:1/v1", capabilities_blob={}, thinking_levels_blob=["high"],
                 default_thinking_level="high", supports_response_continuation=False))
    assert NativeRouteAdmission.select(other, req, shape_policy=True, anthropic_scope=True) is NativeRouteReason.HISTORY


def test_scoped_active_mode_and_dynamic_region_are_independently_cached(native_module):
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnIR, L1TurnStore

    if native_module.__dict__.get("HISTORY_SCOPED_PROJECTION_ENABLED") != 1:
        pytest.skip("native scoped projection required")
    store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
    user, prior, reply, next_user, reminder = messages()[1:]
    reminder = replace(reminder, semantic_kind="pal_prompt_context", metadata={
        "pal_authored": True, "scope_turn_id": "active", "context_key": "runtime:round-instruction"})
    turn = L1TurnIR("active", (user, prior, reply, next_user, reminder))
    store.append(turn)
    ordinary = store.native_active_projection(turn)
    scoped = store.native_active_projection(turn, preserve_scoped=True, dynamic_id=reminder.message_id)
    assert ordinary is not None and scoped is not None
    assert ordinary.batch.message_ids == ("u1", "a1", "u2")
    assert scoped.batch.message_ids == ("u1", "d1", "a1", "u2", "d2")
    assert scoped.batch.facts.scoped_instruction and not ordinary.batch.facts.scoped_instruction
    assert scoped.projected_right()[-1].prompt_region is PromptRegionIR.ACTIVE_DYNAMIC
    other = store.native_active_projection(turn, preserve_scoped=True, dynamic_id=prior.message_id)
    assert other is not None and other.batch.record_token == scoped.batch.record_token
    assert other.batch.handle is not scoped.batch.handle
    assert other.projected_right()[1].prompt_region is PromptRegionIR.ACTIVE_DYNAMIC
    assert other.projected_right()[-1].prompt_region is PromptRegionIR.ACTIVE_HISTORY
    assert scoped.projected_right()[-1].prompt_region is PromptRegionIR.ACTIVE_DYNAMIC
    ordinary_again = store.native_active_projection(turn)
    assert ordinary_again is not None and ordinary_again.batch.record_token == ordinary.batch.record_token
    from pal.llm.compaction_engine import _replay_scope_safe
    from pal.llm.ir import NativeRightMessages
    right = NativeRightMessages(scoped.batch, (), scoped.projected_right)
    req = LLMRequestIR(right, (), GenerationPolicyIR(128))
    assert _replay_scope_safe(req, preserve_turn_scoped=True)
    assert not right.materialized
    assert not _replay_scope_safe(req, preserve_turn_scoped=False)


def test_runtime_scoped_prompt_uses_native_left_and_right_without_materialization(native_module, monkeypatch):
    from pal.core.turns import TurnContinuation
    from pal.llm.contracts import LLMMetadata
    from pal.llm.ir import NativeProjectedMessages, NativeRightMessages
    from pal.llm.native_model_invocation import NativeProjectionBridge, NativeProjectionSource, _admit
    from pal.memory.native_selection import NativeActiveTurn, NativeSelectedTurn
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
    from pal.shared import PromptAssemblyContext
    from tests.test_runtime_prompt_facts import build_core, register_memory, scripted_llm

    if native_module.__dict__.get("HISTORY_SCOPED_PROJECTION_ENABLED") != 1:
        pytest.skip("native scoped projection required")
    facts = LLMMetadata(endpoint_id=ENDPOINT, model_id=MODEL, wire_shape=WireShape.ANTHROPIC_MESSAGES.value,
        supports_turn_scoped_instructions=True, capabilities={"_pal_native_direct_projection": True})

    def exercise(native, oracle=None):
        table = native_turn_table_factory(native_module) if native else None
        closed = L1TurnIR("old", messages()[1:4], L1TurnState.SETTLED)
        store = L1TurnStore((closed,), table_factory=table) if native else L1TurnStore((closed,))
        memory = MemoryService(l1_store=InMemoryL1Store(store))
        core = build_core()
        try:
            register_memory(core.context, memory)
            core.context.port_registry["llm:llm"] = scripted_llm(metadata=lambda **_: facts if native else replace(facts, capabilities={}))
            memory.begin_l1_turn("turn", user_text="second question")
            continuation = TurnContinuation("turn", iter(()), "second question")
            continuation.finalization_only = True
            continuation.finalization_reason = "retain the runtime instruction"
            def forbid(*_args, **_kwargs):
                pytest.fail("scoped prompt materialized native history")
            with monkeypatch.context() as hot:
                if native:
                    hot.setattr(NativeSelectedTurn, "materialize", forbid)
                    hot.setattr(NativeActiveTurn, "materialize", forbid)
                    hot.setattr(NativeProjectedMessages, "_settled", forbid)
                req = core.turn_executor.build_turn_prompt(continuation, PromptAssemblyContext(),
                    max_output_tokens=128, commit_scoped_instruction=True)
                if native:
                    assert isinstance(req.messages, NativeProjectedMessages)
                    assert isinstance(req.messages.right, NativeRightMessages)
                    assert not req.messages.materialized
                    assert req.native_history_projection is not None
                    assert NativeRouteAdmission.select(binding(), req, shape_policy=True, anthropic_scope=True) is NativeRouteReason.DIRECT
                    assert "d1" in req.message_ids()
                    assert req.messages.right.batch.facts.scoped_instruction
                    # The actual host receives two immutable owner pins. A
                    # separately authored portable request supplies the wire
                    # oracle; native staging cannot call the Python reader.
                    assert oracle is not None
                    expected = codec_for_shape(WireShape.ANTHROPIC_MESSAGES).encode(oracle, binding().context).payload
                    host = NativeModelHost(native_module)
                    try:
                        host.mount(NativeEndpointConfig(ENDPOINT, MODEL, "http://127.0.0.1:1/v1", "anthropic_messages", "offline",
                            options={"turn_scoped_instructions": True, "effort_updates": True, "always_adaptive": True, "thinking_levels": ["low", "high"]}, direct=True))
                        bridge = NativeProjectionBridge(host, direct=True)
                        prepared = _admit(binding(), req, None, stream=False, chain=False, split=True,
                                          shape_policy=True, anthropic_scope=True)[1]
                        right, left = bridge.prepare(ENDPOINT, prepared)
                        assert left is not None and bridge.source_kind(left) is NativeProjectionSource.TABLE
                        assert bridge.prepare(ENDPOINT, prepared)[1] == left
                        assert isinstance(right.messages, NativeRightMessages)
                        wire = host.generate(ENDPOINT, right, "scoped-runtime", stream=False, timeout_ms=1000,
                                             left=left, expected_wire=expected)
                        host.close_stream(wire.stream_id)
                    finally:
                        host.close()
            return req
        finally:
            core.close()

    oracle = exercise(False)
    actual = exercise(True, oracle)
    def visible(req):
        return [(msg.role, msg.text, msg.instruction_scope, msg.prompt_region) for msg in req.messages]
    assert visible(actual) == visible(oracle)
